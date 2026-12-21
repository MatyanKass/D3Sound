/*
 * Пример: две комнаты через проём, источник ходит вокруг слушателя и уходит
 * за стену; результат — WAV для наушников.
 *
 *   d3s_render_wav out.wav [секунд]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3sound/d3sound.h"

#define FS 48000
#define FPS 60

static d3s_vec3 v3(float x, float y, float z) { d3s_vec3 v = {x, y, z}; return v; }

/* Ящик из 12 треугольников; у стен есть толщина, как в настоящем уровне. */
typedef struct { float pos[64 * 36 * 3]; int mat[64 * 12]; uint32_t tris; } level;

static void add_box(level *l, d3s_vec3 a, d3s_vec3 b, int mat) {
  static const unsigned char face[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}};
  static const unsigned char order[6] = {0, 1, 2, 0, 2, 3};
  int f, k;
  for (f = 0; f < 6; f++) {
    for (k = 0; k < 6; k++) {
      int c = face[f][order[k]];
      float *p = l->pos + (l->tris * 3 + (uint32_t)(k % 3)) * 3;
      p[0] = c & 1 ? b.x : a.x;
      p[1] = c & 2 ? b.y : a.y;
      p[2] = c & 4 ? b.z : a.z;
      if (k % 3 == 2) l->mat[l->tris++] = mat;
    }
  }
}

static d3s_scene *build_scene(void) {
  static level l;
  const float w = 0.1f, h = 2.8f;
  d3s_scene *s = d3s_scene_create();
  d3s_mesh_desc m;
  d3s_portal door;
  d3s_object sofa;
  if (!s) return NULL;
  add_box(&l, v3(-4, -w, -9), v3(4, 0, 4), D3S_MAT_PARQUET);
  add_box(&l, v3(-4, h, -9), v3(4, h + w, 4), D3S_MAT_PLASTER);
  add_box(&l, v3(-4 - w, 0, -9), v3(-4, h, 4), D3S_MAT_BRICK);
  add_box(&l, v3(4, 0, -9), v3(4 + w, h, 4), D3S_MAT_BRICK);
  add_box(&l, v3(-4, 0, -9 - w), v3(4, h, -9), D3S_MAT_BRICK);
  add_box(&l, v3(-4, 0, 4), v3(4, h, 4 + w), D3S_MAT_BRICK);
  /* перегородка на z = -4 с проёмом 1 x 2.1 м */
  add_box(&l, v3(-4, 0, -4 - w), v3(1, h, -4), D3S_MAT_DRYWALL);
  add_box(&l, v3(2, 0, -4 - w), v3(4, h, -4), D3S_MAT_DRYWALL);
  add_box(&l, v3(1, 2.1f, -4 - w), v3(2, h, -4), D3S_MAT_DRYWALL);

  memset(&m, 0, sizeof m);
  m.positions = l.pos;
  m.vertex_count = l.tris * 3;
  m.triangle_count = l.tris;
  m.materials = l.mat;
  door.center = v3(1.5f, 1.05f, -4 - w / 2);
  door.half_width = v3(0.5f, 0, 0);
  door.half_height = v3(0, 1.05f, 0);
  memset(&sofa, 0, sizeof sofa);
  sofa.shape = D3S_SHAPE_BOX;
  sofa.position = v3(-2.5f, 0.4f, 3);
  sofa.size = v3(2, 0.8f, 0.9f);
  sofa.material = D3S_MAT_UPHOLSTERY;
  if (d3s_scene_set_mesh(s, &m) != D3S_OK || d3s_scene_add_portal(s, &door) != D3S_OK || d3s_scene_add_object(s, &sofa) < 0) {
    d3s_scene_destroy(s);
    return NULL;
  }
  return s;
}

/* Щипок струны: резкая атака и гармоники — хорошо слышно и место, и хвост. */
static d3s_sound *build_sound(void) {
  static const float note[8] = {220, 277.18f, 329.63f, 440, 329.63f, 277.18f, 246.94f, 329.63f};
  const int step = FS / 4, n = step * 8;
  float *x = (float *)calloc((size_t)n, sizeof(float));
  d3s_sound *s;
  int k, i, h;
  if (!x) return NULL;
  for (k = 0; k < 8; k++) for (i = 0; i < step; i++) for (h = 1; h <= 10; h++) {
    double t = (double)i / FS;
    x[k * step + i] += (float)(0.4 / h * exp(-t * (6 + 3 * h)) * sin(6.283185307 * note[k] * h * t));
  }
  s = d3s_sound_create(x, (uint32_t)n, 1, FS);
  free(x);
  return s;
}

static void put(FILE *f, uint32_t v, int bytes) { while (bytes--) { fputc((int)(v & 255), f); v >>= 8; } }

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "d3sound.wav";
  const int seconds = argc > 2 ? atoi(argv[2]) : 20;
  const uint32_t frames = (uint32_t)(seconds > 0 ? seconds : 20) * FPS;
  float out[FS / FPS * 2];
  d3s_config cfg = d3s_config_default();
  d3s_voice_params p = d3s_voice_params_default();
  d3s_engine *e = NULL;
  d3s_scene *scene = build_scene();
  d3s_sound *sound = build_sound();
  d3s_voice voice;
  d3s_voice_info info;
  FILE *f;
  uint32_t i, k;

  /* запись идёт быстрее реального времени, поэтому поле считается на месте */
  cfg.worker_threads = 0;
  if (!scene || !sound || d3s_engine_create(&cfg, &e) != D3S_OK || !(f = fopen(path, "wb"))) {
    fprintf(stderr, "не удалось запустить движок или открыть %s\n", path);
    return 1;
  }
  fwrite("RIFF", 1, 4, f); put(f, 36 + frames * FS / FPS * 4, 4);
  fwrite("WAVEfmt ", 1, 8, f); put(f, 16, 4); put(f, 1, 2); put(f, 2, 2);
  put(f, FS, 4); put(f, FS * 4, 4); put(f, 4, 2); put(f, 16, 2);
  fwrite("data", 1, 4, f); put(f, frames * FS / FPS * 4, 4);

  d3s_engine_set_scene(e, scene);
  d3s_engine_set_listener(e, v3(-1, 1.65f, 0), v3(0, 0, -1), v3(0, 1, 0));
  p.sound = sound;
  p.loop = 1;
  p.position = v3(-1, 1.5f, -2);
  voice = d3s_voice_play(e, &p);

  for (i = 0; i < frames; i++) {
    /* первая половина — круг вокруг головы, вторая — уход в соседнюю комнату */
    double t = (double)i / frames;
    if (t < 0.5) {
      double a = t * 2 * 6.283185307;
      d3s_voice_set_position(e, voice, v3((float)(-1 + 2 * sin(a)), 1.5f, (float)(-2 * cos(a))));
    } else {
      double q = (t - 0.5) * 2, x = q < 0.5 ? -1 + 5 * q : 1.5 - 7 * (q - 0.5), z = -2 - 5 * q;
      d3s_voice_set_position(e, voice, v3((float)x, 1.5f, (float)z));
    }
    d3s_engine_update(e, 1.0f / FPS);
    d3s_engine_render(e, out, FS / FPS);
    for (k = 0; k < FS / FPS * 2; k++) put(f, (uint32_t)(int32_t)lrintf(out[k] * 32767), 2);
    if (i % (FPS * 2) == 0 && d3s_voice_get_info(e, voice, &info) == D3S_OK) {
      printf("%5.1f с: %4.1f м, преграды %4.1f дБ, слот поля %d\n", (double)i / FPS, info.distance, info.occlusion_db, info.field_slot);
    }
  }
  fclose(f);
  d3s_sound_destroy(sound);
  d3s_scene_destroy(scene);
  d3s_engine_destroy(e);
  printf("готово: %s\n", path);
  return 0;
}

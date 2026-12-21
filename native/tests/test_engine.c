/* Движок целиком через публичный API. */
#include "check.h"
#include <string.h>
#include "d3sound/d3sound.h"
#include "platform.h"

#define FS 48000

static d3s_vec3 v3(float x, float y, float z) { d3s_vec3 v = {x, y, z}; return v; }
static const d3s_vec3 UP = {0, 1, 0};

/* Детерминированный движок: поле считается прямо в update, полным числом лучей. */
static d3s_engine *make(void (*tune)(d3s_config *)) {
  d3s_config c = d3s_config_default();
  d3s_engine *e = NULL;
  c.worker_threads = 0;
  c.sim_budget_ms = 0;
  c.sim_rays = 256;
  c.sim_seconds = 1;
  c.max_voices = 16;
  c.field_slots = 3;
  if (tune) tune(&c);
  CHECK(d3s_engine_create(&c, &e) == D3S_OK && e, "движок не создан");
  return e;
}

static d3s_scene *make_room(float w, float d, float h, int mat) {
  d3s_scene *s = d3s_scene_create();
  d3s_room r = {w, d, h, 0, 0, 0};
  r.walls = r.floor = r.ceiling = mat;
  CHECK(d3s_scene_set_room(s, &r) == D3S_OK, "комната");
  return s;
}

static d3s_sound *make_click(void) {
  float x[64] = {1};
  return d3s_sound_create(x, 64, 1, FS);
}

static d3s_sound *make_noise(int frames) {
  float *x = (float *)malloc((size_t)frames * sizeof(float));
  uint32_t a = 1;
  d3s_sound *s;
  int i;
  for (i = 0; i < frames; i++) { a = a * 1664525u + 1013904223u; x[i] = (float)((int32_t)a / 2147483648.0 * 0.25); }
  s = d3s_sound_create(x, (uint32_t)frames, 1, FS);
  free(x);
  return s;
}

static d3s_voice play(d3s_engine *e, d3s_sound *s, d3s_vec3 at, int loop) {
  d3s_voice_params p = d3s_voice_params_default();
  d3s_voice v;
  p.sound = s;
  p.position = at;
  p.loop = loop;
  v = d3s_voice_play(e, &p);
  CHECK(v != 0, "голос не создан");
  return v;
}

/* Крутит кадры игры по 1/60 с; возвращает энергию по ушам. */
static void run(d3s_engine *e, double seconds, double energy[2]) {
  static float buf[800 * 2];
  int i;
  if (energy) energy[0] = energy[1] = 0;
  for (; seconds > 1e-9; seconds -= 1.0 / 60) {
    d3s_engine_update(e, 1.0f / 60);
    d3s_engine_render(e, buf, 800);
    for (i = 0; i < 1600; i++) {
      if (!isfinite(buf[i])) { CHECK(0, "NaN на выходе"); return; }
      if (energy) energy[i & 1] += (double)buf[i] * buf[i];
    }
  }
}

static double db(double a, double b) { return 10 * log10((a + 1e-30) / (b + 1e-30)); }

static void test_arguments(void) {
  d3s_config c = d3s_config_default();
  d3s_engine *e = (d3s_engine *)1;
  d3s_voice_params p = d3s_voice_params_default();
  d3s_scene *s = d3s_scene_create();
  d3s_room r = {0, 1, 1, 0, 0, 0};
  d3s_object o;
  d3s_material m;
  float x = 0;
  c.block_size = 100;
  CHECK(d3s_engine_create(&c, &e) == D3S_ERR_ARGUMENT && !e, "кривой размер блока принят");
  c = d3s_config_default();
  c.sim_seconds = NAN;
  CHECK(d3s_engine_create(&c, &e) == D3S_ERR_ARGUMENT, "NaN в настройках принят");
  CHECK(d3s_engine_create(NULL, NULL) == D3S_ERR_ARGUMENT, "NULL принят");
  CHECK(d3s_scene_set_room(s, &r) == D3S_ERR_ARGUMENT, "нулевая комната принята");
  memset(&o, 0, sizeof o);
  CHECK(d3s_scene_add_object(s, &o) == D3S_ERR_ARGUMENT, "нулевой предмет принят");
  memset(&m, 0, sizeof m);
  CHECK(d3s_scene_add_material(s, &m) == D3S_MAT_BUILTIN_COUNT, "свой материал");
  m.absorption[3] = 2;
  CHECK(d3s_scene_add_material(s, &m) == D3S_ERR_ARGUMENT, "α = 2 принят");
  CHECK(d3s_material_find("brick") == D3S_MAT_BRICK && d3s_material_find("нет") == -1, "поиск материала");
  CHECK(!d3s_sound_create(&x, 0, 1, FS) && !d3s_sound_create(&x, 1, 3, FS), "пустой звук принят");
  e = make(NULL);
  CHECK(!d3s_voice_play(e, &p), "голос без звука принят");
  CHECK(!d3s_voice_is_playing(e, 0) && !d3s_voice_is_playing(e, 12345), "чужой голос играет");
  d3s_engine_destroy(e);
  d3s_scene_destroy(s);
  d3s_engine_destroy(NULL);
}

/* Звук приходит вовремя: 1 / c на метр плюс радиус головы и просмотр лимитера. */
static void test_arrival(void) {
  const float dist[3] = {4, 36, 100};
  int k;
  for (k = 0; k < 3; k++) {
    d3s_engine *e = make(NULL);
    d3s_sound *s = make_click();
    d3s_stats st;
    static float buf[FS * 2];
    int i, at = -1;
    double want;
    d3s_engine_set_reverb(e, D3S_REVERB_OFF);
    d3s_engine_set_listener(e, v3(0, 1.6f, 0), v3(0, 0, -1), UP);
    play(e, s, v3(0, 1.6f, -dist[k]), 0);
    d3s_engine_update(e, 0.01f);
    d3s_engine_render(e, buf, FS);
    for (i = 0; i < FS && at < 0; i++) if (fabsf(buf[i * 2]) > 0.02f / dist[k]) at = i;
    d3s_engine_get_stats(e, &st);
    want = (dist[k] + 0.0875) / st.speed_of_sound * FS + 63;
    CHECK(fabs(at - want) < 3, "%g м: пришёл на %d, ждали %.1f", dist[k], at, want);
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
}

static void test_direction(void) {
  d3s_engine *e = make(NULL);
  d3s_sound *s = make_noise(FS);
  double a[2], b[2], front[2], back[2];
  d3s_engine_set_reverb(e, D3S_REVERB_OFF);
  d3s_engine_set_listener(e, v3(0, 0, 0), v3(0, 0, -1), UP);
  play(e, s, v3(3, 0, 0), 1);
  run(e, 0.2, NULL); run(e, 0.3, a);
  CHECK(db(a[1], a[0]) > 6, "источник справа: правое громче на %.1f дБ", db(a[1], a[0]));
  d3s_engine_set_listener(e, v3(0, 0, 0), v3(0, 0, 1), UP);
  run(e, 0.2, NULL); run(e, 0.3, b);
  CHECK(db(b[0], b[1]) > 6, "развернулись: левое громче на %.1f дБ", db(b[0], b[1]));
  d3s_engine_set_listener(e, v3(0, 0, 0), v3(1, 0, 0), UP);
  run(e, 0.2, NULL); run(e, 0.3, front);
  d3s_engine_set_listener(e, v3(0, 0, 0), v3(-1, 0, 0), UP);
  run(e, 0.2, NULL); run(e, 0.3, back);
  CHECK(fabs(db(front[0], front[1])) < 0.2 && fabs(db(back[0], back[1])) < 0.2, "спереди и сзади уши должны быть равны");
  CHECK(front[0] > back[0], "сзади должно быть глуше");
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

static void test_field(void) {
  /* щелчок в гулкой комнате: хвост есть, без поля — нет, на улице — нет */
  double tail[4][2];
  int k;
  for (k = 0; k < 4; k++) {
    d3s_engine *e = make(NULL);
    d3s_scene *room = make_room(6, 8, 3, D3S_MAT_PLASTER);
    d3s_sound *s = make_click();
    d3s_voice v;
    d3s_voice_info info;
    if (k != 3) CHECK(d3s_engine_set_scene(e, room) == D3S_OK, "сцена");
    d3s_engine_set_reverb(e, k == 1 ? D3S_REVERB_OFF : k == 2 ? D3S_REVERB_FDN : D3S_REVERB_CONVOLUTION);
    d3s_engine_set_listener(e, v3(0, 1.6f, 0), v3(0, 0, -1), UP);
    v = play(e, s, v3(0, 1.6f, -2), 0);
    run(e, 0.01, NULL);
    CHECK(d3s_voice_get_info(e, v, &info) == D3S_OK && info.paths == (k == 3 ? 1 : 25), "путей %d", info.paths);
    CHECK((info.field_slot >= 0) == (k == 0 || k == 3), "слот %d", info.field_slot);
    run(e, 0.1, NULL);
    run(e, 0.5, tail[k]);
    d3s_sound_destroy(s);
    d3s_scene_destroy(room);        /* сцена больше не нужна: у движка снимок */
    d3s_engine_destroy(e);
  }
  CHECK(tail[0][0] > 1e-4 && tail[2][0] > 1e-5, "хвоста нет: %g, %g", tail[0][0], tail[2][0]);
  CHECK(tail[1][0] < tail[0][0] * 1e-4, "хвост при выключенном поле: %g", tail[1][0]);
  CHECK(tail[3][0] < 1e-9, "эхо в открытом пространстве: %g", tail[3][0]);
  CHECK(fabs(db(tail[2][0], tail[0][0])) < 12, "FDN против свёртки: %.1f дБ", db(tail[2][0], tail[0][0]));
  printf("  хвост: свёртка %.2g, FDN %.2g (%+.1f дБ)\n", tail[0][0], tail[2][0], db(tail[2][0], tail[0][0]));
}

/* Щелчок на кадре at внутри звука. */
static d3s_sound *make_late_click(int at) {
  float *x = (float *)calloc((size_t)at + 64, sizeof(float));
  d3s_sound *s;
  x[at] = 1;
  s = d3s_sound_create(x, (uint32_t)at + 64, 1, FS);
  free(x);
  return s;
}

static void two_slots(d3s_config *c) { c->field_slots = 2; }

/* Энергия одного только поля от щелчка. busy — единственный свободный слот
   занят тихим шумом в другом углу, и щелчок должен его отобрать. */
static double click_field(int mat, int at, int busy) {
  d3s_engine *e = make(busy ? two_slots : NULL);
  d3s_scene *room = make_room(6, 8, 3, mat);
  d3s_sound *s = make_late_click(at), *hiss = make_noise(FS);
  double all[2];
  d3s_engine_set_scene(e, room);
  d3s_engine_set_mix(e, 0, 0, 1);
  d3s_engine_set_listener(e, v3(0, 1.6f, 0), v3(0, 0, -1), UP);
  d3s_engine_update(e, 0.01f);            /* поле у слушателя */
  if (busy) {
    d3s_voice h = play(e, hiss, v3(-2.5f, 1.6f, 3.5f), 1);
    d3s_voice_set_gain(e, h, 1e-4f);
    run(e, 0.5, NULL);
  }
  play(e, s, v3(0, 1.6f, -2), 0);
  run(e, 1.6, all);
  d3s_sound_destroy(s);
  d3s_sound_destroy(hiss);
  d3s_scene_destroy(room);
  d3s_engine_destroy(e);
  return (all[0] + all[1]) / 2;
}

/* Полная энергия поля на выходе движка против классической формулы 16π/A. */
static void test_level(void) {
  static const int mats[] = {D3S_MAT_CARPET, D3S_MAT_WOOD_PANEL, D3S_MAT_ACOUSTIC};
  const float bw[D3S_BANDS] = {177, 177, 354, 707, 1414, 2828, 18343};    /* ширина полос до 24 кГц */
  const float shadow[D3S_BANDS] = {1.5f, 3, 6, 9, 13, 17, 19};             /* модель головы: рассеянный звук теряет половину */
  const float air[D3S_BANDS] = {0.0005f, 0.0014f, 0.0027f, 0.0046f, 0.0104f, 0.0326f, 0.1163f};   /* дБ/м */
  int k, b;
  for (k = 0; k < 3; k++) {
    double theory = 0, got = click_field(mats[k], 0, 0), late, stolen;
    for (b = 0; b < D3S_BANDS; b++) {
      double alpha = d3s_material_builtin(mats[k])->absorption[b];
      /* S = 180 м², V = 144 м³; отражения до 2-го порядка идут точными путями,
         поле начинается с третьего: (1-α)³ */
      theory += 16 * 3.14159265 / (180 * alpha + 4 * 144 * air[b] / 4.343) * pow(1 - alpha, 3)
              * bw[b] / 24000 * pow(10, -shadow[b] / 20);
    }
    printf("  уровень поля на выходе: %+.1f дБ от оценки\n", db(got, theory));
    CHECK(fabs(db(got, theory)) < 2.5, "уровень поля %.1f дБ от оценки", db(got, theory));
    /* поле обязано звучать с первого отсчёта звука, а не нарастать */
    late = click_field(mats[k], 24000, 0);
    CHECK(fabs(db(got, late)) < 0.3, "щелчок в начале звука: %.1f дБ к щелчку через 0.5 с", db(got, late));
    stolen = click_field(mats[k], 0, 1);
    CHECK(fabs(db(stolen, got)) < 1.5, "щелчок в отобранном слоте: %.1f дБ", db(stolen, got));
  }
}

static void test_wall(void) {
  d3s_engine *e = make(NULL);
  d3s_scene *room = make_room(10, 10, 4, D3S_MAT_ACOUSTIC);
  d3s_sound *s = make_noise(FS);
  d3s_object wall;
  d3s_voice v;
  d3s_voice_info info;
  double open[2], closed[2];
  int id;
  memset(&wall, 0, sizeof wall);
  wall.position = v3(0, 2, 0);
  wall.size = v3(8, 4, 0.2f);
  wall.material = D3S_MAT_CONCRETE;
  d3s_engine_set_scene(e, room);
  d3s_engine_set_listener(e, v3(0, 1.6f, 3), v3(0, 0, -1), UP);
  v = play(e, s, v3(0, 1.6f, -3), 1);
  run(e, 0.3, NULL); run(e, 0.3, open);
  id = d3s_scene_add_object(room, &wall);
  d3s_engine_set_scene(e, room);
  run(e, 1, NULL); run(e, 0.3, closed);
  d3s_voice_get_info(e, v, &info);
  CHECK(info.occlusion_db > 6 && info.bands[0] > info.bands[6] * 2, "за стеной: %.1f дБ", info.occlusion_db);
  CHECK(db(open[0], closed[0]) > 6, "стена глушит на %.1f дБ", db(open[0], closed[0]));
  CHECK(d3s_scene_remove_object(room, id) == D3S_OK && d3s_scene_remove_object(room, id) == D3S_ERR_ARGUMENT, "удаление");
  d3s_engine_set_scene(e, room);
  run(e, 0.1, NULL);
  d3s_voice_get_info(e, v, &info);
  CHECK(info.occlusion_db == 0, "стены уже нет");
  d3s_sound_destroy(s);
  d3s_scene_destroy(room);
  d3s_engine_destroy(e);
}

static void test_voices(void) {
  d3s_engine *e = make(NULL);
  d3s_sound *click = make_click(), *loop = make_noise(1000);
  d3s_voice v[16], old;
  d3s_voice_params p = d3s_voice_params_default();
  d3s_stats st;
  double sound[2];
  int i;
  for (i = 0; i < 16; i++) v[i] = play(e, loop, v3((float)i, 0, -3), 1);
  p.sound = loop;
  p.priority = 127;
  CHECK(!d3s_voice_play(e, &p), "семнадцатый голос из шестнадцати, и он не важнее");
  run(e, 0.3, sound);
  CHECK(sound[0] > 0.01, "голоса молчат");
  d3s_sound_destroy(loop);              /* данные живут, пока играют голоса */
  run(e, 0.1, NULL);
  d3s_voice_set_paused(e, v[0], 1);
  CHECK(d3s_voice_is_playing(e, v[0]), "пауза — не конец");
  for (i = 0; i < 16; i++) { d3s_voice_stop(e, v[i]); CHECK(!d3s_voice_is_playing(e, v[i]), "не остановлен"); }
  run(e, 2, NULL);
  d3s_engine_get_stats(e, &st);
  CHECK(st.voices == 0, "голоса не освободились: %u", st.voices);
  run(e, 1.5, NULL);
  run(e, 0.2, sound);
  CHECK(sound[0] < 1e-9, "после остановки шумит: %g", sound[0]);
  old = v[0];
  v[0] = play(e, click, v3(0, 0, -1), 0);
  CHECK(v[0] != old && !d3s_voice_is_playing(e, old), "старый id указывает на новый голос");
  d3s_voice_stop(e, old);
  CHECK(d3s_voice_is_playing(e, v[0]), "старый id остановил новый голос");
  run(e, 0.1, NULL);
  CHECK(!d3s_voice_is_playing(e, v[0]), "щелчок не кончился");
  d3s_voice_stop(e, play(e, click, v3(0, 0, -1), 0));   /* стоп до первого update */
  d3s_sound_destroy(click);
  d3s_engine_destroy(e);                 /* с живым голосом внутри */
}

static uint32_t ramp_stream(void *user, float *out, uint32_t frames) {
  int *left = (int *)user;
  uint32_t i, n = frames < (uint32_t)*left ? frames : (uint32_t)*left;
  for (i = 0; i < n; i++) { out[i * 2] = 0.25f; out[i * 2 + 1] = -0.5f; }
  *left -= (int)n;
  return n;
}

static void test_flat(void) {
  /* плоский голос проходит без изменений: стерео, усиление, потоковый источник */
  d3s_engine *e = make(NULL);
  d3s_voice_params p = d3s_voice_params_default();
  float x[2000], out[4000];
  int i, left = 1000, bad = 0;
  d3s_sound *s;
  for (i = 0; i < 1000; i++) { x[i * 2] = (float)i / 4000; x[i * 2 + 1] = -(float)i / 8000; }
  s = d3s_sound_create(x, 1000, 2, FS);
  p.sound = s; p.flat = 1; p.gain = 0.5f;
  d3s_voice_play(e, &p);
  d3s_engine_update(e, 0.01f);
  d3s_engine_render(e, out, 2000);
  for (i = 0; i < 1000; i++) bad += fabsf(out[(i + 63) * 2] - x[i * 2] / 2) > 1e-6f || fabsf(out[(i + 63) * 2 + 1] - x[i * 2 + 1] / 2) > 1e-6f;
  CHECK(!bad, "плоский звук искажён в %d кадрах", bad);
  CHECK(out[1100 * 2] == 0, "после конца не тишина");
  p.sound = NULL; p.stream = ramp_stream; p.stream_user = &left; p.stream_channels = 2; p.gain = 1;
  d3s_voice_play(e, &p);
  d3s_engine_update(e, 0.01f);
  d3s_engine_render(e, out, 2000);
  CHECK(fabsf(out[1200] - 0.25f) < 1e-6f && fabsf(out[1201] + 0.5f) < 1e-6f, "поток: %g %g", out[1200], out[1201]);
  CHECK(left == 0 && out[1999 * 2] == 0, "поток не кончился");
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

/* Результат не зависит от того, какими кусками его просят. */
static void test_chunks(void) {
  static float a[24000 * 2], b[24000 * 2];
  int k, i;
  for (k = 0; k < 2; k++) {
    d3s_engine *e = make(NULL);
    d3s_scene *room = make_room(6, 8, 3, D3S_MAT_WOOD_PANEL);
    d3s_sound *s = make_noise(FS);
    float *out = k ? b : a;
    int at = 0, chunk = 1;
    d3s_engine_set_scene(e, room);
    d3s_voice_set_pitch(e, play(e, s, v3(1, 1, -2), 1), 1.3f);
    d3s_engine_update(e, 0.01f);
    while (at < 24000) {
      int n = k ? chunk : 24000;
      if (n > 24000 - at) n = 24000 - at;
      d3s_engine_render(e, out + at * 2, (uint32_t)n);
      at += n;
      chunk = chunk * 7 % 1009;
    }
    d3s_sound_destroy(s);
    d3s_scene_destroy(room);
    d3s_engine_destroy(e);
  }
  for (i = k = 0; i < 48000; i++) k += a[i] != b[i];
  CHECK(!k, "разные куски — разный звук: %d отсчётов", k);
}

/* ---------------- потоки ---------------- */

typedef struct { d3s_engine *e; d3s_atomic_int quit; int blocks, bad; } audio;

static void audio_main(void *arg) {
  audio *a = (audio *)arg;
  static float buf[512 * 2];
  int i;
  while (!d3s_load(&a->quit)) {
    d3s_engine_render(a->e, buf, 512);
    for (i = 0; i < 1024; i++) if (!isfinite(buf[i]) || fabsf(buf[i]) > 0.8912f) a->bad++;
    a->blocks++;
  }
}

static void tune_stress(d3s_config *c) { c->worker_threads = 3; c->sim_seconds = 0.4f; c->max_voices = 12; c->sim_rays = 128; }

/* Игра, звук и расчёты одновременно; гонки ловит сборка с -fsanitize=thread. */
static void test_threads(void) {
  d3s_engine *e = make(tune_stress);
  d3s_scene *room = make_room(8, 8, 3, D3S_MAT_BRICK);
  d3s_sound *s = make_noise(3000);
  d3s_voice v[12] = {0};
  d3s_object door;
  d3s_stats st;
  audio a;
  d3s_thread t;
  uint32_t rnd = 5;
  double start = d3s_now_ms();
  int i, id;
  memset(&door, 0, sizeof door);
  door.position = v3(0, 1, 0);
  door.size = v3(1, 2, 0.1f);
  id = d3s_scene_add_object(room, &door);
  memset(&a, 0, sizeof a);
  a.e = e;
  CHECK(d3s_thread_start(&t, audio_main, &a) == 0, "поток");
  for (i = 0; d3s_now_ms() - start < 2500; i++) {
    int k = (int)((rnd = rnd * 1664525u + 1013904223u) >> 16) % 12;
    float q = (float)(i % 200) / 40 - 2.5f;
    if (!d3s_voice_is_playing(e, v[k])) v[k] = d3s_voice_play(e, &(d3s_voice_params){.sound = s, .gain = 0.7f, .pitch = 1, .reverb = 1, .loop = k & 1, .position = v3(q, 1, 1)});
    else if (k < 3) d3s_voice_stop(e, v[k]);
    d3s_voice_set_position(e, v[k], v3(q, 1.5f, -q));
    d3s_engine_set_listener(e, v3(-q, 1.6f, 2), v3(q, 0, -1), UP);
    door.position.x = q;
    d3s_scene_set_object(room, id, &door);
    d3s_engine_set_scene(e, room);
    if (i % 97 == 0) d3s_engine_set_reverb(e, i % 194 ? D3S_REVERB_FDN : D3S_REVERB_CONVOLUTION);
    d3s_engine_update(e, 1.0f / 60);
    d3s_sleep_ms(1);
  }
  d3s_engine_get_stats(e, &st);
  d3s_store(&a.quit, 1);
  d3s_thread_join(&t);
  CHECK(!a.bad, "плохих отсчётов: %d", a.bad);
  CHECK(st.sims_done > 5, "расчётов: %u", st.sims_done);
  printf("  потоки: %d кадров игры, %d буферов звука, %u расчётов поля\n", i, a.blocks, st.sims_done);
  d3s_sound_destroy(s);
  d3s_scene_destroy(room);
  d3s_engine_destroy(e);                 /* расчёты могут ещё идти */
}

int main(void) {
  test_arguments();
  test_arrival();
  test_direction();
  test_field();
  test_level();
  test_wall();
  test_voices();
  test_flat();
  test_chunks();
  test_threads();
  return check_done("engine");
}

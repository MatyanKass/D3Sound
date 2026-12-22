/* Замер: сколько стоит звуковой поток и расчёт поля. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "d3sound/d3sound.h"

#define FS 48000

/* timespec_get есть не у всех сборок под Windows */
#ifdef _WIN32
#include <windows.h>
static double now_ms(void) {
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t);
  QueryPerformanceFrequency(&f);
  return (double)t.QuadPart * 1000 / (double)f.QuadPart;
}
#else
static double now_ms(void) {
  struct timespec t;
  timespec_get(&t, TIME_UTC);
  return (double)t.tv_sec * 1000 + (double)t.tv_nsec / 1e6;
}
#endif

static int by_value(const void *a, const void *b) {
  double d = *(const double *)a - *(const double *)b;
  return (d > 0) - (d < 0);
}

static d3s_hrtf *head;             /* измеренная голова, если дан файл */

static void bench(int voices, int moving, d3s_reverb_mode reverb, d3s_sound *sound) {
  enum { FRAMES = 240, BLOCK = 256 };
  static double cost[8192];
  float out[BLOCK * 2];
  d3s_config c = d3s_config_default();
  d3s_scene *s = d3s_scene_create();
  d3s_room room = {14, 18, 4, D3S_MAT_BRICK, D3S_MAT_PARQUET, D3S_MAT_PLASTER};
  d3s_engine *e = NULL;
  d3s_voice v[256];
  d3s_stats st;
  double update = 0, total = 0, audio = 0;
  int i, f, n = 0, blocks;
  c.max_voices = 256;
  c.worker_threads = 0;          /* расчёт поля меряем отдельно, внутри update */
  c.sim_budget_ms = 0;
  if (!s || d3s_scene_set_room(s, &room) != D3S_OK || d3s_engine_create(&c, &e) != D3S_OK) exit(1);
  d3s_engine_set_scene(e, s);
  d3s_engine_set_reverb(e, reverb);
  d3s_engine_set_hrtf(e, head);
  for (i = 0; i < voices; i++) {
    d3s_voice_params p = d3s_voice_params_default();
    p.sound = sound;
    p.loop = 1;
    p.position.x = (float)(i * 37 % 13) - 6;
    p.position.y = 1.5f;
    p.position.z = (float)(i * 53 % 17) - 8;
    v[i] = d3s_voice_play(e, &p);
  }
  /* прогрев: все поля посчитаны, переходы закончены */
  for (f = 0; f < 60; f++) { d3s_engine_update(e, 1.0f / 60); for (i = 0; i < 3; i++) d3s_engine_render(e, out, BLOCK); }
  for (f = 0; f < FRAMES; f++) {
    double t;
    if (moving) for (i = 0; i < voices; i++) {
      d3s_vec3 q;
      q.x = (float)(i * 37 % 13) - 6 + 0.3f * sinf((float)f * 0.05f + (float)i);
      q.y = 1.5f;
      q.z = (float)(i * 53 % 17) - 8;
      d3s_voice_set_position(e, v[i], q);
    }
    t = now_ms();
    d3s_engine_update(e, 1.0f / 60);
    update += now_ms() - t;
    for (blocks = 0; blocks < 3; blocks++) {
      t = now_ms();
      d3s_engine_render(e, out, BLOCK);
      cost[n++] = now_ms() - t;
      total += cost[n - 1];
      audio += BLOCK * 1000.0 / FS;
    }
  }
  qsort(cost, (size_t)n, sizeof *cost, by_value);
  d3s_engine_get_stats(e, &st);
  printf("%4d %-9s %-8s | %5.1f%% ядра | блок 5.33 мс: средн. %.3f, 99%% %.3f мс | кадр update %.3f мс\n",
         voices, moving ? "движутся" : "стоят", reverb == D3S_REVERB_CONVOLUTION ? "свёртка" : reverb == D3S_REVERB_FDN ? "FDN" : "без поля",
         100 * total / audio, total / n, cost[n * 99 / 100], update / FRAMES);
  if (voices == 1 && reverb == D3S_REVERB_CONVOLUTION) printf("     один расчёт поля: %.1f мс, %.0f отскоков на луч\n", st.sim_ms, st.avg_bounces);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
}

int main(int argc, char **argv) {
  float *x = (float *)malloc(FS * sizeof(float));
  d3s_sound *sound;
  uint32_t a = 1;
  int i;
  if (!x) return 1;
  for (i = 0; i < FS; i++) { a = a * 1664525u + 1013904223u; x[i] = (float)((int32_t)a / 2147483648.0 * 0.02); }
  sound = d3s_sound_create(x, FS, 1, FS);
  free(x);
  if (argc > 1) {                    /* bench assets/hrtf/sadie-d1-48k.bin */
    FILE *f = fopen(argv[1], "rb");
    unsigned char *data = (unsigned char *)malloc(1 << 24);
    double t = now_ms();
    if (!f || !data || d3s_hrtf_create(data, fread(data, 1, 1 << 24, f), FS, &head) != D3S_OK) { printf("не прочитан %s\n", argv[1]); return 1; }
    printf("измеренная голова: разбор %.0f мс\n", now_ms() - t);
    free(data);
    fclose(f);
  }
  bench(1, 0, D3S_REVERB_CONVOLUTION, sound);
  bench(16, 1, D3S_REVERB_CONVOLUTION, sound);
  bench(64, 0, D3S_REVERB_CONVOLUTION, sound);
  bench(64, 1, D3S_REVERB_CONVOLUTION, sound);
  bench(256, 1, D3S_REVERB_CONVOLUTION, sound);
  bench(64, 1, D3S_REVERB_FDN, sound);
  bench(64, 1, D3S_REVERB_OFF, sound);
  d3s_sound_destroy(sound);
  d3s_hrtf_destroy(head);
  return 0;
}

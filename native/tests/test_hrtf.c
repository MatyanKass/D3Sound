/*
 * Измеренная голова против исходных данных: отклик движка в наушниках
 * сравнивается с записанным в файле — по спектру, по фазе между ушами и по
 * направлениям, которых в наборе нет.
 */
#include <string.h>
#include "check.h"
#include "dsp.h"
#include "d3sound/d3sound.h"

#ifndef D3S_ASSETS
#define D3S_ASSETS "assets"
#endif

#define FS 48000
#define LEN 1024

static uint8_t *file;
static size_t file_size;
static int taps, count;

static float number(size_t at) {
  const uint8_t *p = file + at;
  const uint32_t u = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
  float f;
  memcpy(&f, &u, 4);
  return f;
}
static size_t record(int i) { return 20 + (size_t)i * (size_t)(2 + 2 * taps) * 4; }
static void raw_response(int i, float out[2][LEN]) {
  int e, k;
  memset(out, 0, 2 * LEN * sizeof(float));
  for (e = 0; e < 2; e++) for (k = 0; k < taps; k++) out[e][k] = number(record(i) + 8 + (size_t)(e * taps + k) * 4);
}
static void direction(int i, double d[3]) {
  const double a = number(record(i)) * D3S_PI / 180, b = number(record(i) + 4) * D3S_PI / 180;
  d[0] = sin(a) * cos(b);
  d[1] = sin(b);
  d[2] = -cos(a) * cos(b);
}

static int load(void) {
  FILE *f = fopen(D3S_ASSETS "/hrtf/sadie-d1-48k.bin", "rb");
  long n;
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  rewind(f);
  file = (uint8_t *)malloc((size_t)n);
  file_size = file ? fread(file, 1, (size_t)n, f) : 0;
  fclose(f);
  if (file_size != (size_t)n) return 0;
  taps = file[14] << 8 | file[15];
  count = file[18] << 8 | file[19];
  return 1;
}

/* спектр на частоте f */
static void bin(const float *x, int n, double f, double *re, double *im) {
  const double w = 2 * D3S_PI * f / FS;
  int i;
  *re = *im = 0;
  for (i = 0; i < n; i++) { *re += x[i] * cos(w * i); *im -= x[i] * sin(w * i); }
}

typedef struct match { double level, spectrum, itd_us; } match;

/* level — общая разница громкости, spectrum — средняя ошибка без неё, itd — ошибка разности хода на 200–1500 Гц */
static match compare(float a[2][LEN], float b[2][LEN]) {
  enum { N = 48 };
  double d[2 * N], sum = 0, itd = 0;
  match m = {0, 0, 0};
  int e, i, lows = 0;
  for (i = 0; i < N; i++) {
    const double f = 200 * pow(70, i / (double)(N - 1));     /* 200 Гц … 14 кГц */
    double z[4][2], pa, pb;
    for (e = 0; e < 2; e++) {
      bin(a[e], LEN, f, &z[e][0], &z[e][1]);
      bin(b[e], LEN, f, &z[2 + e][0], &z[2 + e][1]);
      d[2 * i + e] = 20 * log10((hypot(z[e][0], z[e][1]) + 1e-9) / (hypot(z[2 + e][0], z[2 + e][1]) + 1e-9));
      sum += d[2 * i + e];
    }
    if (f > 1500) continue;
    pa = atan2(z[0][1], z[0][0]) - atan2(z[1][1], z[1][0]);
    pb = atan2(z[2][1], z[2][0]) - atan2(z[3][1], z[3][0]);
    itd += fabs(remainder(pa - pb, 2 * D3S_PI)) / (2 * D3S_PI * f) * 1e6;
    lows++;
  }
  m.level = sum / (2 * N);
  for (i = 0; i < 2 * N; i++) m.spectrum += fabs(d[i] - m.level) / (2 * N);
  m.itd_us = itd / lows;
  return m;
}

/* Что слышно в наушниках от щелчка с направления dir. */
static void hear(d3s_hrtf *h, const double dir[3], float distance, float out[2][LEN]) {
  static float pcm[LEN * 2 * 2];
  const float click = 1;
  d3s_config c = d3s_config_default();
  d3s_voice_params p = d3s_voice_params_default();
  d3s_sound *s = d3s_sound_create(&click, 1, 1, FS);
  d3s_engine *e = NULL;
  const int skip = fabs(dir[0]) + fabs(dir[1]) + fabs(dir[2]) < 0.5 ? 0 : 60;    /* издалека звук ещё в пути */
  int i;
  c.worker_threads = 0;
  c.sim_budget_ms = 0;
  CHECK(d3s_engine_create(&c, &e) == D3S_OK && s, "движок");
  CHECK(d3s_engine_set_hrtf(e, h) == D3S_OK, "голова принята");
  d3s_engine_set_reverb(e, D3S_REVERB_OFF);
  p.sound = s;
  p.gain = 0.5f;
  p.position.x = (float)dir[0] * distance;
  p.position.y = (float)dir[1] * distance;
  p.position.z = (float)dir[2] * distance;
  d3s_voice_play(e, &p);
  d3s_engine_update(e, 1.0f / 60);
  d3s_engine_render(e, pcm, 2 * LEN);
  for (i = 0; i < LEN; i++) { out[0][i] = pcm[2 * (i + skip)]; out[1][i] = pcm[2 * (i + skip) + 1]; }
  d3s_engine_destroy(e);
  d3s_sound_destroy(s);
}

/* Весь путь: голос, линия задержки, отклики. */
static void test_against_data(d3s_hrtf *h) {
  static float got[2][LEN], want[2][LEN];
  double spectrum = 0, itd = 0, worst = 0, worst_itd = 0, low = 1e9, high = -1e9;
  int i, n = 0;
  for (i = 0; i < count; i += 9, n++) {
    double d[3];
    match m;
    direction(i, d);
    hear(h, d, 1, got);
    raw_response(i, want);
    m = compare(got, want);
    spectrum += m.spectrum;
    itd += m.itd_us;
    worst = D3S_MAX(worst, m.spectrum);
    worst_itd = D3S_MAX(worst_itd, m.itd_us);
    low = D3S_MIN(low, m.level);
    high = D3S_MAX(high, m.level);
  }
  printf("  %d направлений против измерений: спектр %.2f дБ (худшее %.2f), между ушами %.1f мкс (худшее %.1f), громкость ±%.2f дБ\n",
         n, spectrum / n, worst, itd / n, worst_itd, (high - low) / 2);
  CHECK(spectrum / n < 0.4 && worst < 1, "спектр совпадает с измеренным");
  CHECK(itd / n < 12 && worst_itd < 45, "разность хода совпадает с измеренной");
  CHECK(high - low < 1, "громкость одинаково верна со всех сторон");
}

/* Уберём часть точек и спросим движок именно о них. */
static void test_between_points(void) {
  static float got[2][LEN], want[2][LEN], flat[2][LEN];
  const size_t size = (size_t)(2 + 2 * taps) * 4;
  uint8_t *less = (uint8_t *)malloc(file_size);
  d3s_hrtf *h = NULL;
  double measured = 0, computed = 0;
  int i, kept = 0, n = 0;
  if (!less) return;
  memcpy(less, file, 20);
  for (i = 0; i < count; i++) if (i % 16 != 5) memcpy(less + 20 + (size_t)kept++ * size, file + record(i), size);
  less[18] = (uint8_t)(kept >> 8);
  less[19] = (uint8_t)kept;
  CHECK(d3s_hrtf_create(less, 20 + (size_t)kept * size, FS, &h) == D3S_OK, "прореженный набор");
  for (i = 5; h && i < count; i += 32, n++) {
    double d[3];
    direction(i, d);
    raw_response(i, want);
    hear(h, d, 1, got);
    hear(NULL, d, 1, flat);
    measured += compare(got, want).spectrum;
    computed += compare(flat, want).spectrum;
  }
  printf("  между точками: ошибка спектра %.2f дБ, у расчётной головы %.2f дБ\n", measured / n, computed / n);
  CHECK(measured / n < 1.5, "между точками отклик верен");
  CHECK(computed > 2 * measured, "измеренная голова заметно ближе расчётной");
  d3s_hrtf_destroy(h);
  free(less);
}

static void test_pick(d3s_hrtf *h) {
  uint32_t a = 1;
  double turn = 0;
  d3s_head_pick last;
  int i, k;
  for (i = 0; i < 20000; i++) {
    double v[3], len = 0, sum = 0, away = 0, at[3] = {0, 0, 0};
    d3s_head_pick p;
    for (k = 0; k < 3; k++) { a = a * 1664525u + 1013904223u; v[k] = (int32_t)a / 2147483648.0; len += v[k] * v[k]; }
    if (len < 0.01) continue;
    for (k = 0; k < 3; k++) v[k] /= sqrt(len);
    d3s_hrtf_pick(h, v, &p);
    for (k = 0; k < 3; k++) {
      double q[3];
      int j;
      direction(p.node[k], q);
      sum += p.weight[k];
      for (j = 0; j < 3; j++) at[j] += p.weight[k] * q[j];
    }
    len = sqrt(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]);
    for (k = 0; k < 3; k++) away += (at[k] / len - v[k]) * (at[k] / len - v[k]);
    CHECK(fabs(sum - 1) < 1e-5 && sqrt(away) < 1e-3, "точки окружают направление: %g %g", sum, sqrt(away));
  }
  /* по кругу разность хода меняется плавно */
  for (i = 0; i <= 3600; i++) {
    const double w = i * D3S_PI / 1800, v[3] = {sin(w), 0, -cos(w)};
    d3s_head_pick p;
    d3s_hrtf_pick(h, v, &p);
    if (i) for (k = 0; k < 2; k++) turn = D3S_MAX(turn, fabs((double)p.delay[k] - last.delay[k]) * 1e6);
    last = p;
  }
  CHECK(turn < 5, "за 0.1 градуса задержка уходит не больше чем на 5 мкс: %.2f", turn);
}

/* Энергия выше 6 кГц: щелчок выдаёт себя именно там. */
static double hiss(const float *x, int n) {
  double sum = 0;
  int i;
  for (i = 3; i < n; i++) { const double d = x[2 * i] - 3 * x[2 * i - 2] + 3 * x[2 * i - 4] - x[2 * i - 6]; sum = D3S_MAX(sum, fabs(d)); }
  return sum;
}

/* Включение, выключение и движение на чистом тоне. */
static void test_smooth(d3s_hrtf *h) {
  enum { BLOCK = 800 };
  static float tone[FS], pcm[BLOCK * 2];
  d3s_config c = d3s_config_default();
  d3s_voice_params p = d3s_voice_params_default();
  d3s_engine *e = NULL;
  d3s_sound *s;
  d3s_voice v;
  double calm = 0, change = 0, usual = 0;
  int i;
  for (i = 0; i < FS; i++) tone[i] = (float)(0.3 * sin(2 * D3S_PI * 300 * i / FS));
  s = d3s_sound_create(tone, FS, 1, FS);
  c.worker_threads = 0;
  c.sim_budget_ms = 0;
  CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
  d3s_engine_set_reverb(e, D3S_REVERB_OFF);
  p.sound = s;
  p.loop = 1;
  p.position.x = 2;
  v = d3s_voice_play(e, &p);
  for (i = 0; i < 180; i++) {
    double now;
    if (i == 20) d3s_voice_set_gain(e, v, 0.5f);       /* мерка: обычное изменение громкости */
    if (i == 30) d3s_voice_set_gain(e, v, 1);
    if (i == 40 || i == 80) d3s_engine_set_hrtf(e, h);
    if (i == 60 || i == 100) d3s_engine_set_hrtf(e, NULL);
    if (i == 110) d3s_engine_set_hrtf(e, h);
    if (i > 130) {
      d3s_vec3 q = {0, 0, 0};
      q.x = (float)(2 * cos((i - 130) * 0.06));
      q.z = (float)(2 * sin((i - 130) * 0.06));
      d3s_voice_set_position(e, v, q);
    }
    d3s_engine_update(e, 1.0f / 60);
    d3s_engine_render(e, pcm, BLOCK);
    now = hiss(pcm, BLOCK);
    if (i > 10 && i < 20) calm = D3S_MAX(calm, now);
    if (i >= 20 && i < 40) usual = D3S_MAX(usual, now);
    if (i >= 40) change = D3S_MAX(change, now);
  }
  printf("  резкость при переключении и движении %.2g, при смене громкости %.2g, в покое %.2g\n", change, usual, calm);
  /* меняется и громкость ушей, и тембр сразу, поэтому не вровень, а того же порядка; щелчок дал бы в сотни раз больше */
  CHECK(change < 3 * usual && calm < usual, "сменить голову почти так же гладко, как громкость");
  d3s_engine_destroy(e);
  d3s_sound_destroy(s);
}

/* Мусор на входе не должен ронять игру. */
static void test_bad_input(void) {
  uint8_t *b = (uint8_t *)malloc(file_size);
  d3s_hrtf *h = (d3s_hrtf *)1;
  const size_t half = 20 + (size_t)(count / 2) * (size_t)(2 + 2 * taps) * 4;
  uint32_t a = 7;
  int i, n;
  if (!b) return;
  CHECK(d3s_hrtf_create(NULL, 0, FS, &h) == D3S_ERR_ARGUMENT && !h, "пусто");
  CHECK(d3s_hrtf_create(file, file_size - 1, FS, &h) == D3S_ERR_ARGUMENT && !h, "обрезано");
  CHECK(d3s_hrtf_create(file, file_size, 100, &h) == D3S_ERR_ARGUMENT, "частота");
  CHECK(d3s_hrtf_create(file, file_size, FS, NULL) == D3S_ERR_ARGUMENT, "некуда");
  memcpy(b, file, file_size);
  b[0] = 0;
  CHECK(d3s_hrtf_create(b, file_size, FS, &h) == D3S_ERR_ARGUMENT, "чужой файл");
  memcpy(b, file, 20);
  for (i = n = 0; i < count; i++) {                 /* только верхняя половина сферы */
    if (number(record(i) + 4) < 1) continue;
    memcpy(b + record(n++), file + record(i), (size_t)(2 + 2 * taps) * 4);
  }
  b[18] = (uint8_t)(n >> 8);
  b[19] = (uint8_t)n;
  CHECK(d3s_hrtf_create(b, record(n), FS, &h) == D3S_ERR_ARGUMENT && !h, "полусфера не годится");
  for (i = 0; i < 6; i++) {
    int k;
    memcpy(b, file, half);
    b[18] = (uint8_t)(count / 2 >> 8);
    b[19] = (uint8_t)(count / 2);
    for (k = 0; k < 40; k++) { a = a * 1664525u + 1013904223u; b[20 + a % (half - 20)] ^= (uint8_t)(a >> 24); }
    h = NULL;
    d3s_hrtf_create(b, half, FS, &h);
    d3s_hrtf_destroy(h);
  }
  free(b);
}

static void write_number(uint8_t *p, float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  p[0] = (uint8_t)(u >> 24); p[1] = (uint8_t)(u >> 16); p[2] = (uint8_t)(u >> 8); p[3] = (uint8_t)u;
}

/* Свой набор: сетка направлений с полюсами; импульсы ушей на заданных местах. */
static d3s_result grid(int step_az, int step_el, int left, int right, uint32_t rate, d3s_hrtf **out) {
  const int n = 360 / step_az * (180 / step_el - 1) + 2, size = 2 + 2 * 256;
  uint8_t *b = (uint8_t *)calloc(20 + (size_t)n * (size_t)size * 4, 1), *p;
  d3s_result r;
  int el, az, at = 0;
  if (!b) return D3S_ERR_MEMORY;
  memcpy(b, file, 12);
  b[14] = 1;
  b[18] = (uint8_t)(n >> 8);
  b[19] = (uint8_t)n;
  for (el = -90; el <= 90; el += step_el) for (az = 0; az < (abs(el) == 90 ? 1 : 360); az += step_az) {
    const int swap = az > 180;
    p = b + 20 + (size_t)at++ * (size_t)size * 4;
    write_number(p, (float)az);
    write_number(p + 4, (float)el);
    write_number(p + 8 + (swap ? right : left) * 4, 1);
    write_number(p + 8 + (256 + (swap ? left : right)) * 4, 1);
  }
  r = d3s_hrtf_create(b, 20 + (size_t)n * (size_t)size * 4, rate, out);
  free(b);
  return r;
}

/* Частые кольца у полюсов, нелепая разность хода, большая голова и быстрый поворот. */
static void test_extremes(void) {
  static float out[2 * 4096], x[4800];
  int k, i;
  for (i = 0; i < 4800; i++) x[i] = (float)(0.3 * sin(i * 0.05));
  for (k = 0; k < 3; k++) {
    const uint32_t rate = k == 1 ? 192000 : 96000;
    const int fps = k == 1 ? 1000 : 500;
    d3s_config c = d3s_config_default();
    d3s_voice_params p = d3s_voice_params_default();
    d3s_hrtf *h = NULL;
    d3s_engine *e = NULL;
    d3s_sound *s = d3s_sound_create(x, 4800, 1, rate);
    c.sample_rate = rate;
    c.worker_threads = 0;
    c.field_slots = 0;
    if (k == 2) c.head_radius = 1;
    else CHECK(grid(k ? 5 : 3, k ? 15 : 5, 250, 5, rate, &h) == D3S_OK, "сетка %d", k);
    CHECK(d3s_engine_create(&c, &e) == D3S_OK && d3s_engine_set_hrtf(e, h) == D3S_OK, "движок");
    d3s_hrtf_destroy(h);
    d3s_engine_set_reverb(e, D3S_REVERB_OFF);
    p.sound = s;
    p.loop = 1;
    d3s_voice_play(e, &p);
    for (i = 0; i < 400; i++) {
      d3s_vec3 at = {0, 0, 0}, look = {0, 0, -1}, up = {0, 1, 0};
      at.x = 200 - 165.0f * (float)i / (float)fps;
      if (i / 9 & 1) look.z = 1;
      d3s_engine_set_listener(e, at, look, up);
      d3s_engine_update(e, 1.0f / (float)fps);
      d3s_engine_render(e, out, rate / (uint32_t)fps);
      CHECK(isfinite(out[0]) && fabsf(out[0]) < 0.9f, "отсчёт %g", out[0]);
    }
    d3s_engine_destroy(e);
    d3s_sound_destroy(s);
  }
}

/* Звук в самой голове (свой голос, своё оружие) ни с какой стороны; к уху сторона нарастает плавно. */
static void test_inside_head(d3s_hrtf *h) {
  static float got[2][LEN];
  int k, e, i;
  for (k = 0; k < 2; k++) {
    double last = 0, most = 0, ahead = 0, mm;
    for (mm = -5; mm <= 100; mm += 5) {        /* первым — звук прямо впереди */
      const double at[3] = {mm < 0 ? 0 : mm / 1000, 0, mm < 0 ? -1 : 0};
      double power[2] = {0, 0}, side;
      hear(k ? h : NULL, at, 1, got);
      for (e = 0; e < 2; e++) for (i = 0; i < LEN; i++) power[e] += got[e][i] * got[e][i];
      side = 10 * log10(power[1] / power[0]);
      if (mm < 0) ahead = side;
      else if (mm < 1) CHECK(fabs(side - ahead) < 0.6,   /* сам импульс между отсчётами даёт ±0.25 */
                              "в центре головы %.1f дБ между ушами, спереди %.1f", side, ahead);
      else most = fmax(most, fabs(side - last));
      last = side;
    }
    CHECK(last > 5 && most < 4, "голова %d: у уха %.1f дБ, наибольший шаг на 5 мм %.1f дБ", k, last, most);
    printf("  голова %d: у уха %.1f дБ, наибольший шаг на 5 мм %.1f дБ\n", k, last, most);
  }
}

/* Медленный движок слышит те же стороны: верх набора не заворачивается вниз. */
static void test_slow_engine(d3s_hrtf *h) {
  static const uint32_t rates[3] = {16000, 22050, 32000};
  int k, i;
  for (k = 0; k < 3; k++) {
    d3s_hrtf *slow = NULL;
    double worst = 0;
    CHECK(d3s_hrtf_create(file, file_size, rates[k], &slow) == D3S_OK, "частота %u", rates[k]);
    for (i = 0; slow && i < 200; i++) {
      const double w = i * 0.1, tilt = i * 0.037, d[3] = {sin(w) * cos(tilt), sin(tilt), -cos(w) * cos(tilt)};
      d3s_head_pick a, b;
      d3s_hrtf_pick(h, d, &a);
      d3s_hrtf_pick(slow, d, &b);
      worst = fmax(worst, fabs((double)(a.delay[0] - a.delay[1]) - (b.delay[0] - b.delay[1])) * 1e6);
    }
    CHECK(worst < 50, "%u Гц: разность хода ушла на %.0f мкс", rates[k], worst);
    d3s_hrtf_destroy(slow);
  }
}

static int left_before_failure;
static void *stingy(size_t size, void *user) { (void)user; return left_before_failure-- > 0 ? malloc(size) : NULL; }
static void give_back(void *p, void *user) { (void)user; free(p); }

static void test_no_memory(void) {
  int i, ok = 0;
  for (i = 0; i < 40 && !ok; i++) {
    d3s_hrtf *h = NULL;
    left_before_failure = i;
    d3s_set_allocator(stingy, give_back, NULL);
    ok = d3s_hrtf_create(file, file_size, 22050, &h) == D3S_OK;
    if (!ok) CHECK(!h, "ничего не отдано");
    d3s_hrtf_destroy(h);
  }
  d3s_set_allocator(NULL, NULL, NULL);
  CHECK(ok && i > 5, "отказ проверен в каждом месте: %d", i);
}

/* Сколько бы голова ни менялась, куски возвращаются в запас. */
static void test_pool(d3s_hrtf *h) {
  static float x[256], l[256], r[256];
  d3s_pool pool;
  d3s_spatializer s;
  d3s_head_pick pick[D3S_TAP_IMAGE];
  const double front[3] = {0, 0, -1}, side[3] = {1, 0, 0};
  int i, full, least = 1 << 30;
  for (i = 0; i < 256; i++) x[i] = (float)(i % 7) * 0.1f;
  CHECK(d3s_pool_init(&pool, 600) && d3s_spat_init(&s, &pool, FS, 1), "память");
  d3s_pool_sync(&pool);
  full = pool.spare_count;
  d3s_hrtf_pick(h, front, &pick[0]);
  d3s_hrtf_pick(h, side, &pick[1]);
  for (i = 0; i < 400; i++) {
    d3s_tap t[2];
    int k, e, b;
    memset(t, 0, sizeof t);
    for (k = 0; k < 2; k++) {
      t[k].id = k;
      for (e = 0; e < 2; e++) { t[k].delay[e] = 0.01f; for (b = 0; b < 3; b++) t[k].gain[e][b] = 1; }
    }
    d3s_spat_set_head(&s, i / 5 % 3 ? h : NULL, pick);
    d3s_spat_set_taps(&s, t, i / 7 % 3, i * 256.0 / FS);
    d3s_spat_process(&s, i % 11 ? x : NULL, i % 13 ? l : NULL, r, 256, 0);
    least = D3S_MIN(least, pool.spare_count);
    if (i % 90 == 89) { d3s_spat_reset(&s); CHECK(pool.spare_count == full, "потеряно кусков: %d", full - pool.spare_count); }
  }
  CHECK(least < full - 4, "куски брались");
  d3s_spat_free(&s);
  d3s_pool_free(&pool);
}

typedef struct { d3s_engine *e; d3s_atomic_int quit; int bad; } audio;
static void audio_main(void *arg) {
  audio *a = (audio *)arg;
  static float buf[512 * 2];
  int i;
  while (!d3s_load(&a->quit)) {
    d3s_engine_render(a->e, buf, 512);
    for (i = 0; i < 1024; i++) if (!isfinite(buf[i]) || fabsf(buf[i]) > 0.8912f) a->bad++;
  }
}

/* Голова меняется, голоса начинаются, замолкают и меряются громкостью, а звук идёт. */
static void test_threads(d3s_hrtf *h) {
  static float noise[3000];
  d3s_config c = d3s_config_default();
  d3s_voice v[16] = {0};
  d3s_engine *e = NULL;
  d3s_sound *s;
  d3s_thread t;
  audio a;
  uint32_t rnd = 5;
  const double start = d3s_now_ms();
  int i;
  for (i = 0; i < 3000; i++) { rnd = rnd * 1664525u + 1013904223u; noise[i] = (float)((int32_t)rnd / 2147483648.0 * 0.3); }
  s = d3s_sound_create(noise, 3000, 1, FS);
  c.measured_voices = 5;
  c.active_voices = 10;
  c.max_voices = 16;
  CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
  d3s_engine_set_reverb(e, D3S_REVERB_OFF);
  memset(&a, 0, sizeof a);
  a.e = e;
  CHECK(d3s_thread_start(&t, audio_main, &a) == 0, "поток");
  for (i = 0; d3s_now_ms() - start < 1500; i++) {
    const int k = (int)((rnd = rnd * 1664525u + 1013904223u) >> 16) % 16;
    d3s_vec3 q;
    q.x = (float)(rnd >> 8 & 255) / 32 - 4;
    q.y = (float)(rnd >> 5 & 255) / 64 - 2;
    q.z = (float)(rnd >> 12 & 255) / 32 - 4;
    if (!d3s_voice_is_playing(e, v[k])) {
      d3s_voice_params p = d3s_voice_params_default();
      p.sound = s;
      p.loop = k & 1;
      p.position = q;
      v[k] = d3s_voice_play(e, &p);
    } else if (k < 3) d3s_voice_stop(e, v[k]);
    else d3s_voice_set_position(e, v[k], q);
    if (i % 23 == 0) d3s_engine_set_hrtf(e, i % 46 ? NULL : h);
    d3s_engine_update(e, 1.0f / 60);
    d3s_sleep_ms(1);
  }
  d3s_store(&a.quit, 1);
  d3s_thread_join(&t);
  CHECK(!a.bad, "плохих отсчётов: %d", a.bad);
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

int main(void) {
  static const int rates[3] = {44100, 96000, 22050};
  d3s_hrtf *h = NULL, *other = NULL;
  d3s_engine *e = NULL;
  int i;
  if (!load()) { printf("нет набора %s\n", D3S_ASSETS); return 1; }
  CHECK(d3s_hrtf_create(file, file_size, FS, &h) == D3S_OK, "набор прочитан");
  if (!h) return check_done("hrtf");
  test_pick(h);
  test_against_data(h);
  test_between_points();
  test_smooth(h);
  test_pool(h);
  test_threads(h);
  test_bad_input();
  test_extremes();
  test_inside_head(h);
  test_slow_engine(h);
  test_no_memory();
  CHECK(d3s_engine_create(NULL, &e) == D3S_OK, "движок");
  for (i = 0; i < 3; i++) {
    CHECK(d3s_hrtf_create(file, file_size, (uint32_t)rates[i], &other) == D3S_OK, "частота %d", rates[i]);
    CHECK(d3s_engine_set_hrtf(e, other) == D3S_ERR_ARGUMENT, "чужая частота отвергнута");
    d3s_hrtf_destroy(other);
  }
  CHECK(d3s_engine_set_hrtf(e, h) == D3S_OK && d3s_engine_set_hrtf(e, h) == D3S_OK, "дважды одна и та же");
  d3s_hrtf_destroy(h);                              /* движок держит свою ссылку */
  d3s_engine_update(e, 0.01f);
  d3s_engine_destroy(e);
  free(file);
  return check_done("hrtf");
}

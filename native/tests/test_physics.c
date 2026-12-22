/*
 * Физика через публичный API, без единого числа из JS: только формулы и
 * сравнение движка с самим собой в свободном поле.
 */
#include "check.h"
#include <string.h>
#include "d3sound/d3sound.h"

#define FS 48000
#define PI 3.14159265358979323846

static const d3s_vec3 UP = {0, 1, 0}, AHEAD = {0, 0, -1};
static d3s_vec3 v3(double x, double y, double z) { d3s_vec3 v; v.x = (float)x; v.y = (float)y; v.z = (float)z; return v; }
static double db(double a, double b) { return 10 * log10((a + 1e-30) / (b + 1e-30)); }

static d3s_engine *make(d3s_reverb_mode reverb, int slots, int reflections) {
  d3s_config c = d3s_config_default();
  d3s_engine *e = NULL;
  c.worker_threads = 0;
  c.sim_budget_ms = 0;
  c.sim_rays = 96;
  c.sim_seconds = 0.5f;
  c.field_slots = (uint32_t)slots;
  c.reflection_voices = (uint32_t)reflections;
  CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
  d3s_engine_set_reverb(e, reverb);
  return e;
}

static d3s_voice play(d3s_engine *e, d3s_sound *s, d3s_vec3 at, float gain, int loop) {
  d3s_voice_params p = d3s_voice_params_default();
  p.sound = s;
  p.position = at;
  p.gain = gain;
  p.loop = loop;
  return d3s_voice_play(e, &p);
}

static d3s_sound *click_at(int at, float level) {
  float *x = (float *)calloc((size_t)at + 64, sizeof(float));
  d3s_sound *s;
  x[at] = level;
  s = d3s_sound_create(x, (uint32_t)at + 64, 1, FS);
  free(x);
  return s;
}

static d3s_sound *tone(double hz) {          /* целое число периодов в секунде */
  float *x = (float *)malloc(FS * sizeof(float));
  d3s_sound *s;
  int i;
  for (i = 0; i < FS; i++) x[i] = (float)(0.25 * sin(2 * PI * hz * i / FS));
  s = d3s_sound_create(x, FS, 1, FS);
  free(x);
  return s;
}

/* Одинаковое на всех частотах отражение или звукоизоляция. */
static int flat_material(d3s_scene *s, float absorption, float loss) {
  d3s_material m;
  int b;
  memset(&m, 0, sizeof m);
  for (b = 0; b < D3S_BANDS; b++) { m.absorption[b] = absorption; m.transmission[b] = loss; }
  return d3s_scene_add_material(s, &m);
}

static void lowpass(float *x, int n) {       /* 4 порядка, около 800 Гц */
  int pass, c, i;
  for (pass = 0; pass < 4; pass++) for (c = 0; c < 2; c++) {
    float y = 0;
    for (i = 0; i < n; i++) { y += 0.1f * (x[i * 2 + c] - y); x[i * 2 + c] = y; }
  }
}

/*
 * Комната против её определения: отражение — это такой же источник за стеной.
 * 24 образа ставятся в открытом пространстве голосами, и звук обязан совпасть.
 */
static void test_images(void) {
  enum { N = 4096 };
  static float room_out[N * 2], free_out[N * 2];
  const double size[3] = {7, 3.2, 9}, low[3] = {-3.5, 0, -4.5}, S[3] = {1.3, 1.1, -2.2}, L[3] = {-0.8, 1.7, 1.4};
  const float reflect = 0.8f;                /* по энергии */
  d3s_scene *s = d3s_scene_create();
  d3s_sound *click = click_at(0, 0.2f);
  d3s_engine *e = make(D3S_REVERB_OFF, 0, 16);
  d3s_voice_info info;
  d3s_voice v;
  d3s_room r;
  double err = 0, power = 0;
  int n[3], i, k, count = 0;
  r.width = (float)size[0]; r.height = (float)size[1]; r.depth = (float)size[2];
  r.walls = r.floor = r.ceiling = flat_material(s, 1 - reflect, 40);
  CHECK(d3s_scene_set_room(s, &r) == D3S_OK, "комната");
  d3s_engine_set_scene(e, s);
  d3s_engine_set_listener(e, v3(L[0], L[1], L[2]), AHEAD, UP);
  v = play(e, click, v3(S[0], S[1], S[2]), 1, 0);
  d3s_engine_update(e, 0.01f);
  d3s_voice_get_info(e, v, &info);
  d3s_engine_render(e, room_out, N);
  d3s_engine_destroy(e);

  e = make(D3S_REVERB_OFF, 0, 0);
  d3s_engine_set_listener(e, v3(L[0], L[1], L[2]), AHEAD, UP);
  for (n[0] = -2; n[0] <= 2; n[0]++) for (n[1] = -2; n[1] <= 2; n[1]++) for (n[2] = -2; n[2] <= 2; n[2]++) {
    const int turns = abs(n[0]) + abs(n[1]) + abs(n[2]);
    double p[3];
    if (turns > 2) continue;
    for (k = 0; k < 3; k++) {
      const double u = S[k] - low[k];
      p[k] = low[k] + n[k] * size[k] + (n[k] & 1 ? size[k] - u : u);
    }
    play(e, click, v3(p[0], p[1], p[2]), (float)pow(sqrt(reflect), turns), 0);
    count++;
  }
  d3s_engine_update(e, 0.01f);
  d3s_engine_render(e, free_out, N);
  lowpass(room_out, N);                      /* вырез ушной раковины есть только у прямого звука */
  lowpass(free_out, N);
  for (i = 0; i < N * 2; i++) { err += pow(room_out[i] - free_out[i], 2); power += pow(free_out[i], 2); }
  printf("  комната против %d источников: разница %.1f дБ, путей %d\n", count, db(err, power), info.paths);
  CHECK(count == 25 && info.paths == 25, "путей %d вместо 1 + 6 + 18", info.paths);
  CHECK(db(err, power) < -20, "отражения не на своих местах: разница %.1f дБ", db(err, power));
  d3s_sound_destroy(click);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
}

/* Замкнутый ящик, нормали наружу. */
static int put_box(float *pos, uint32_t *index, int *vertices, int triangles, const double lo[3], const double hi[3]) {
  static const int quad[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
  int i, k;
  for (i = 0; i < 8; i++) for (k = 0; k < 3; k++) pos[(*vertices + i) * 3 + k] = (float)(i >> k & 1 ? hi[k] : lo[k]);
  for (i = 0; i < 6; i++) {
    static const int corner[6] = {0, 1, 2, 0, 2, 3};
    for (k = 0; k < 6; k++) index[triangles * 3 + i * 6 + k] = (uint32_t)(*vertices + quad[i][corner[k]]);
  }
  *vertices += 8;
  return triangles + 12;
}

static double loss_between(d3s_scene *s, d3s_vec3 S, d3s_vec3 L, d3s_voice_info *info) {
  d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
  d3s_sound *click = click_at(0, 0.1f);
  d3s_voice v;
  d3s_engine_set_scene(e, s);
  d3s_engine_set_listener(e, L, AHEAD, UP);
  v = play(e, click, S, 1, 0);
  d3s_engine_update(e, 0.01f);
  d3s_voice_get_info(e, v, info);
  d3s_sound_destroy(click);
  d3s_engine_destroy(e);
  return info->occlusion_db;
}

/* Каждая стена на пути ослабляет: 8, 16, 24 дБ. Стена из двух кусков — одна стена. */
static void test_walls(void) {
  int walls, split;
  for (split = 0; split < 2; split++) for (walls = 1; walls <= 3; walls++) {
    float pos[6 * 8 * 3];
    uint32_t index[6 * 36];
    int mats[6 * 12], vertices = 0, triangles = 0, i, mat;
    d3s_scene *s = d3s_scene_create();
    d3s_mesh_desc m;
    d3s_voice_info info;
    double loss;
    mat = flat_material(s, 0.5f, 8);
    for (i = 0; i < walls; i++) {
      double lo[3] = {-300, -300, 0}, hi[3] = {300, 300, 0};
      lo[2] = i * 2 - 2.1; hi[2] = i * 2 - 1.9;
      if (split) {                           /* шов рядом с линией звука */
        hi[0] = 0.003;
        triangles = put_box(pos, index, &vertices, triangles, lo, hi);
        lo[0] = 0.003; hi[0] = 300;
      }
      triangles = put_box(pos, index, &vertices, triangles, lo, hi);
    }
    for (i = 0; i < triangles; i++) mats[i] = mat;
    memset(&m, 0, sizeof m);
    m.positions = pos; m.vertex_count = (uint32_t)vertices;
    m.indices = index; m.triangle_count = (uint32_t)triangles;
    m.materials = mats;
    CHECK(d3s_scene_set_mesh(s, &m) == D3S_OK, "сетка");
    loss = loss_between(s, v3(0.1, 1, -5), v3(-0.1, 1.2, 5), &info);
    CHECK_NEAR(loss, 8 * walls, 0.6, 0, "стен %d%s: %.1f дБ", walls, split ? " из двух кусков" : "", loss);
    d3s_scene_destroy(s);
  }
}

static d3s_object box(d3s_vec3 at, d3s_vec3 size, int mat) {
  d3s_object o;
  memset(&o, 0, sizeof o);
  o.position = at;
  o.size = size;
  o.material = mat;
  return o;
}

/* Стена из ящиков глушит так же, как та же стена целиком. */
static void test_stacked(void) {
  uint32_t a = 5;
  double worst = 0;
  int i, k;
  for (i = 0; i < 60; i++) {
    d3s_voice_info info;
    double loss[2], r[4];
    for (k = 0; k < 4; k++) { a = a * 1664525u + 1013904223u; r[k] = (a >> 8) / 16777216.0 * 2 - 1; }
    for (k = 0; k < 2; k++) {
      d3s_scene *s = d3s_scene_create();
      d3s_object whole = box(v3(0, 0, 0), v3(6, 6, 0.3), D3S_MAT_CONCRETE);
      d3s_object top = box(v3(0, 1.5, 0), v3(6, 3, 0.3), D3S_MAT_CONCRETE), bottom = box(v3(0, -1.5, 0), v3(6, 3, 0.3), D3S_MAT_CONCRETE);
      if (k) { d3s_scene_add_object(s, &top); d3s_scene_add_object(s, &bottom); }
      else d3s_scene_add_object(s, &whole);
      loss[k] = loss_between(s, v3(r[0] * 2, r[1] * 2, -3), v3(r[2] * 2, r[3] * 2, 3), &info);
      d3s_scene_destroy(s);
    }
    worst = fmax(worst, fabs(loss[0] - loss[1]));
  }
  printf("  стена из двух ящиков против целой: наибольшая разница %.1f дБ\n", worst);
  CHECK(worst < 1.5, "стена из ящиков протекает: %.1f дБ", worst);
}

/* Кромка длинной стены: формула Маекавы на 1 кГц и расхождение на лишнем пути. */
static void test_edge(void) {
  const double edges[3] = {0.5, 1, 3};
  int i;
  for (i = 0; i < 3; i++) {
    d3s_scene *s = d3s_scene_create();
    d3s_object wall = box(v3(edges[i] - 500, 0, 0), v3(1000, 1000, 0.02), D3S_MAT_CONCRETE);
    const double bent = 2 * sqrt(9 + edges[i] * edges[i]), delta = bent - 6;
    d3s_voice_info open, closed;
    double got, want;
    loss_between(s, v3(0, 0, -3), v3(0, 0, 3), &open);
    d3s_scene_add_object(s, &wall);
    loss_between(s, v3(0, 0, -3), v3(0, 0, 3), &closed);
    got = -20 * log10(closed.bands[3] / open.bands[3]);
    want = fmin(25, 10 * log10(3 + 20 * 2 * delta * 1000 / 343.9)) + 20 * log10(bent / 6);
    CHECK_NEAR(got, want, 1, 0, "кромка в %.1f м: %.1f дБ, по формуле %.1f", edges[i], got, want);
    d3s_scene_destroy(s);
  }
}

/* Источник внутри своего коллайдера слышен так, будто коллайдера нет. */
static void test_own_body(void) {
  int shape;
  for (shape = 0; shape < 3; shape++) {
    d3s_scene *s = d3s_scene_create();
    d3s_object o = box(v3(0, 1, -4), v3(1, 1, 1), D3S_MAT_CONCRETE);
    d3s_voice_info info;
    o.shape = (d3s_shape)shape;
    d3s_scene_add_object(s, &o);
    CHECK(loss_between(s, v3(0.1, 1.1, -4), v3(0, 1, 0), &info) == 0, "своё тело глушит на %.1f дБ", info.occlusion_db);
    d3s_scene_destroy(s);
  }
}

/*
 * Частота у слушателя в момент t, если источник летит вдоль x, а игра отстаёт
 * на lag. Задержка в движке — по нынешнему месту источника, отсюда 1 - v/c, а не
 * 1 / (1 + v/c): до 30 м/с разница меньше 14 центов.
 */
static double doppler_at(double t, double lag, double speed, double hz) {
  const double x = -20 + speed * (t - lag);
  return hz * (1 - speed * x / sqrt(x * x + 25) / 343.9);
}

/*
 * Игра двигает источник раз в кадр; тон при этом обязан идти ровно.
 * Постоянное отставание не слышно, поэтому оно подбирается. Отклонение делится
 * на плавное (пружина скругляет быстрый пролёт) и дрожь с частотой кадров:
 * вторую слышно, ухо различает около 5 центов.
 */
static void test_doppler(void) {
  static float out[FS * 2 * 2];
  static double when[8000], hz[8000];
  static const double speeds[3] = {5, 30, 60}, smooth[3] = {2, 6, 20}, steady[3] = {5, 5, 8};
  int k;
  for (k = 0; k < 3; k++) {
    d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
    d3s_sound *s = tone(2000);
    d3s_voice v = play(e, s, v3(-20, 0, -5), 1, 1);
    double prev = -1, best = 1e9, best_lag = 0, lag, shake = 0;
    int f, i, n = 0, count = 0;
    for (f = 0; f < 60; f++, n += 800) {
      d3s_voice_set_position(e, v, v3(-20 + speeds[k] * f / 60, 0, -5));
      d3s_engine_update(e, 1.0f / 60);
      d3s_engine_render(e, out + n * 2, 800);
    }
    for (i = FS / 4; i < n; i++) {           /* частота — по переходам через ноль */
      const float a = out[(i - 1) * 2], b = out[i * 2];
      double t;
      if (!(a < 0 && b >= 0)) continue;
      t = i - 1 + a / (a - b);
      if (prev > 0) { when[count] = (prev + t) / 2 / FS; hz[count++] = FS / (t - prev); }
      prev = t;
    }
    for (lag = -0.05; lag < 0.12; lag += 0.002) {
      double sum = 0;
      for (i = 0; i < count; i++) sum += pow(1200 * log2(hz[i] / doppler_at(when[i], lag, speeds[k], 2000)), 2);
      if (sqrt(sum / count) < best) { best = sqrt(sum / count); best_lag = lag; }
    }
    for (i = 0; i < count; i++) hz[i] = 1200 * log2(hz[i] / doppler_at(when[i], best_lag, speeds[k], 2000));
    for (i = 40; i < count - 40; i++) {      /* отличие от среднего за два с половиной кадра */
      double mean = 0;
      int j;
      for (j = -40; j <= 40; j++) mean += hz[i + j] / 81;
      shake += pow(hz[i] - mean, 2) / (count - 80);
    }
    shake = sqrt(shake);
    printf("  доплер, %2.0f м/с: отклонение тона %.1f цента, дрожь %.1f, отставание %.0f мс\n", speeds[k], best, shake, best_lag * 1000);
    CHECK(count > 1000 && best < smooth[k], "%.0f м/с: тон уходит на %.1f цента", speeds[k], best);
    CHECK(shake < steady[k], "%.0f м/с: тон дрожит на %.1f цента", speeds[k], shake);
    CHECK(best_lag < 0.08, "%.0f м/с: отставание %.0f мс", speeds[k], best_lag * 1000);
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
}

/* Перестановка источника не свистит: звук остаётся на своей частоте. */
static void test_teleport(void) {
  static float out[FS * 2];
  static const double from[2] = {4, 90}, to[2] = {90, 4};
  int k;
  for (k = 0; k < 2; k++) {
    d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
    d3s_sound *s = tone(1000);
    d3s_voice v = play(e, s, v3(0, 0, -from[k]), 1, 1);
    double high = 0, all = 0, y1 = 0, y2 = 0, y3 = 0, x1 = 0;
    int f, i;
    for (f = 0; f < 60; f++) {
      if (f == 30) d3s_voice_set_position(e, v, v3(0, 0, -to[k]));
      d3s_engine_update(e, 1.0f / 60);
      d3s_engine_render(e, out + f * 1600, 800);
    }
    for (i = FS * 2 / 5; i < FS; i++) {      /* выше 3 кГц в тоне 1 кГц ничего нет */
      const double x = out[i * 2], g = exp(-2 * PI * 3000 / FS);
      double h = x - x1; x1 = x;
      y1 = g * y1 + h; h = y1 * (1 + g) / 2;
      { double p = h - y2; y2 = h; y3 = g * y3 + p; h = y3 * (1 + g) / 2; }
      high += h * h; all += x * x;
    }
    CHECK(db(high, all) < -16.5, "телепорт %g → %g м: выше 3 кГц %.1f дБ", from[k], to[k], db(high, all));
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
}

static double heard(double dist, int at) {
  enum { N = 24000 };
  static float out[N * 2];
  d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
  d3s_sound *s = click_at(at, 1);
  double sum = 0;
  int i;
  play(e, s, v3(0, 0, -dist), 0.1f, 0);
  for (i = 0; i < N; i += 800) { d3s_engine_update(e, 1.0f / 60); d3s_engine_render(e, out + i * 2, 800); }
  for (i = 0; i < N * 2; i++) sum += out[i] * out[i];
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
  return sum;
}

/* Щелчок в первом отсчёте звука слышен так же, как посреди звука. */
static void test_attack(void) {
  static const double dist[4] = {0.3, 1, 2, 10};
  int i;
  for (i = 0; i < 4; i++) {
    const double lost = db(heard(dist[i], 9600), heard(dist[i], 0));
    CHECK(fabs(lost) < 0.3, "%.1f м: атака потеряла %.1f дБ", dist[i], lost);
  }
}

/* Верх не проседает оттого, что задержка попала между отсчётами. */
static void test_treble(void) {
  static float out[9600 * 2];
  double lo = 1e9, hi = 0;
  int k, i;
  for (k = 0; k < 8; k++) {
    const double d = 1 + k * 343.9 / FS / 8;
    d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
    d3s_sound *s = tone(15000);
    double sum = 0;
    play(e, s, v3(0, 0, -d), 1, 1);
    d3s_engine_update(e, 0.01f);
    d3s_engine_render(e, out, 9600);
    for (i = 4800; i < 9600; i++) sum += out[i * 2] * out[i * 2] * d * d;
    lo = fmin(lo, sum); hi = fmax(hi, sum);
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
  printf("  15 кГц между отсчётами: проседание до %.2f дБ\n", db(hi, lo));
  CHECK(db(hi, lo) < 0.6, "15 кГц дышит на %.2f дБ", db(hi, lo));
}

/* Сдвиг между ушами зависит только от угла к оси ушей, на любой высоте. */
static void test_itd(void) {
  static const double dir[4][3] = {{1, 0, 0}, {0.7071, 0, -0.7071}, {0.7071, 0.7071, 0}, {0.5, 0.75, 0.4330}};
  static float out[2400 * 2];
  int k, i, e2;
  for (k = 0; k < 4; k++) {
    d3s_engine *e = make(D3S_REVERB_OFF, 0, 0);
    d3s_sound *s = click_at(0, 0.5f);
    double at[2] = {0, 0}, want = 0.0875 / 343.9 * FS * (asin(dir[k][0]) + dir[k][0]);
    play(e, s, v3(dir[k][0] * 3, dir[k][1] * 3, dir[k][2] * 3), 1, 0);
    d3s_engine_update(e, 0.01f);
    d3s_engine_render(e, out, 2400);
    for (e2 = 0; e2 < 2; e2++) {             /* пик с долями отсчёта */
      int best = 1;
      double a, b, c;
      for (i = 1; i < 2399; i++) if (fabsf(out[i * 2 + e2]) > fabsf(out[best * 2 + e2])) best = i;
      a = out[(best - 1) * 2 + e2]; b = out[best * 2 + e2]; c = out[(best + 1) * 2 + e2];
      at[e2] = best + 0.5 * (a - c) / (a - 2 * b + c);
    }
    CHECK_NEAR(at[0] - at[1], want, 0.8, 0, "направление %d: ITD %.1f отсчёта, ждали %.1f", k, at[0] - at[1], want);
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
}

/* За стеной — другое помещение: своё поле, даже если до слушателя полметра. */
static void test_field_wall(void) {
  float pos[8 * 3];
  uint32_t index[36];
  const double lo[3] = {-20, -20, -0.6}, hi[3] = {20, 20, -0.4};
  int vertices = 0, triangles = put_box(pos, index, &vertices, 0, lo, hi), i;
  d3s_scene *s = d3s_scene_create();
  d3s_engine *e = make(D3S_REVERB_CONVOLUTION, 4, 0);
  d3s_sound *hum = tone(500);
  d3s_mesh_desc m;
  d3s_voice near_one, behind;
  d3s_voice_info a, b;
  memset(&m, 0, sizeof m);
  m.positions = pos; m.vertex_count = (uint32_t)vertices;
  m.indices = index; m.triangle_count = (uint32_t)triangles;
  CHECK(d3s_scene_set_mesh(s, &m) == D3S_OK, "сетка");
  d3s_engine_set_scene(e, s);
  near_one = play(e, hum, v3(0.5, 0, 0.5), 1, 1);
  behind = play(e, hum, v3(0, 0, -1), 1, 1);
  for (i = 0; i < 120; i++) { static float out[1600]; d3s_engine_update(e, 1.0f / 60); d3s_engine_render(e, out, 800); }
  d3s_voice_get_info(e, near_one, &a);
  d3s_voice_get_info(e, behind, &b);
  CHECK(a.field_slot == 0, "рядом со слушателем: слот %d", a.field_slot);
  CHECK(b.field_slot != 0, "источник за стеной звучит в помещении слушателя");
  d3s_sound_destroy(hum);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
}

/* Средняя громкость поля в открытой сцене из квадратов; источник — ровный шум из памяти. */
static double field_level(const d3s_mesh_desc *m, d3s_vec3 S, d3s_vec3 L, double *rt60) {
  static float out[1600];
  d3s_scene *s = d3s_scene_create();
  d3s_config c = d3s_config_default();
  d3s_engine *e = NULL;
  d3s_sound *hum = tone(500);
  d3s_stats st;
  double with[2] = {0, 0};
  int k, i, j;
  CHECK(d3s_scene_set_mesh(s, m) == D3S_OK, "сетка");
  for (k = 0; k < 2; k++) {                  /* с полем и без него */
    c.worker_threads = 0; c.sim_budget_ms = 0; c.sim_rays = 2048; c.sim_seconds = 1; c.reflection_voices = 0;
    CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
    d3s_engine_set_reverb(e, k ? D3S_REVERB_OFF : D3S_REVERB_CONVOLUTION);
    d3s_engine_set_scene(e, s);
    d3s_engine_set_listener(e, L, AHEAD, UP);
    play(e, hum, S, 1, 1);
    for (i = 0; i < 180; i++) {
      d3s_engine_update(e, 1.0f / 60);
      d3s_engine_render(e, out, 800);
      if (i >= 120) for (j = 0; j < 1600; j++) with[k] += out[j] * out[j];
    }
    d3s_engine_get_stats(e, &st);
    if (!k && rt60) *rt60 = st.rt60[3];
    d3s_engine_destroy(e);
  }
  d3s_sound_destroy(hum);
  d3s_scene_destroy(s);
  return fmax(with[0] - with[1], 1e-12);
}

/* Стена в один слой держит поле не хуже стены с двумя сторонами. */
static void test_thin_wall(void) {
  static const double room[2][3] = {{-5, 0, -3}, {5, 3, 3}};
  double got[2];
  int k;
  for (k = 0; k < 2; k++) {
    float pos[3 * 8 * 3];
    uint32_t index[3 * 36] = {0};
    int vertices = 0, n, i;
    double lo[3] = {-0.05, 0, -3}, hi[3] = {0.05, 3, 3};
    d3s_mesh_desc m;
    n = put_box(pos, index, &vertices, 0, room[0], room[1]);
    for (i = 0; i < n; i++) { uint32_t t = index[i * 3]; index[i * 3] = index[i * 3 + 1]; index[i * 3 + 1] = t; }
    if (k) {                                 /* один лист: две половины одного квадрата */
      static const double leaf[4][3] = {{0, 0, -3}, {0, 3, -3}, {0, 3, 3}, {0, 0, 3}};
      static const uint32_t two[6] = {0, 1, 2, 0, 2, 3};
      int j;
      for (i = 0; i < 4; i++) for (j = 0; j < 3; j++) pos[(vertices + i) * 3 + j] = (float)leaf[i][j];
      for (i = 0; i < 6; i++) index[n * 3 + i] = (uint32_t)vertices + two[i];
      vertices += 4; n += 2;
    } else n = put_box(pos, index, &vertices, n, lo, hi);
    memset(&m, 0, sizeof m);
    m.positions = pos; m.vertex_count = (uint32_t)vertices;
    m.indices = index; m.triangle_count = (uint32_t)n;
    got[k] = db(field_level(&m, v3(-2, 1.5, 0.5), v3(-3, 1.5, -1), NULL), field_level(&m, v3(-2, 1.5, 0.5), v3(2, 1.5, -1), NULL));
  }
  printf("  поле за глухой стеной: тише на %.0f дБ, за листом на %.0f дБ\n", got[0], got[1]);
  CHECK(got[0] > 30 && got[1] > 30, "поле проходит сквозь стену: %.1f и %.1f дБ", got[0], got[1]);
}

/* Шаг ровно на полу звучит как шаг в сантиметре над ним. Под открытым небом нет гула. */
static void test_on_floor(void) {
  static const double heights[3] = {0, -0.0001, 0.0001};
  float pos[8 * 3];
  uint32_t index[36];
  const double lo[3] = {-5, 0, -4}, hi[3] = {5, 3, 4};
  int vertices = 0, n = put_box(pos, index, &vertices, 0, lo, hi), i;
  double ref, rt = -1;
  d3s_mesh_desc m;
  for (i = 0; i < n; i++) { uint32_t t = index[i * 3]; index[i * 3] = index[i * 3 + 1]; index[i * 3 + 1] = t; }
  memset(&m, 0, sizeof m);
  m.positions = pos; m.vertex_count = (uint32_t)vertices;
  m.indices = index; m.triangle_count = (uint32_t)n;
  ref = field_level(&m, v3(2, 0.01, 1), v3(-1, 1.6, 0), NULL);
  for (i = 0; i < 3; i++) {
    const double off = db(field_level(&m, v3(2, heights[i], 1), v3(-1, 1.6, 0), NULL), ref);
    CHECK(fabs(off) < 1, "источник на высоте %g мм: поле %+.1f дБ", heights[i] * 1000, off);
  }
  {
    static const float ground[12] = {-200, 0, -200, 200, 0, -200, 200, 0, 200, -200, 0, 200};
    static const uint32_t two[6] = {0, 2, 1, 0, 3, 2};
    m.positions = ground; m.vertex_count = 4; m.indices = two; m.triangle_count = 2;
    field_level(&m, v3(2, 1, 1), v3(-1, 1.6, 0), &rt);
    CHECK(rt >= 0 && rt < 0.3, "RT60 под открытым небом %.1f с", rt);
  }
}

/* Катящийся ящик в стороне не заставляет пересчитывать поле без конца. */
static void test_moving_crate(void) {
  d3s_scene *s = d3s_scene_create();
  d3s_engine *e = make(D3S_REVERB_CONVOLUTION, 4, 0);
  d3s_sound *hum = tone(500);
  d3s_room r = {16, 16, 5, 0, 0, 0};
  d3s_object o = box(v3(5, 0.5, 5), v3(1, 1, 1), D3S_MAT_CONCRETE);
  d3s_stats st;
  int id, i;
  d3s_scene_set_room(s, &r);
  id = d3s_scene_add_object(s, &o);
  d3s_engine_set_scene(e, s);
  d3s_engine_set_listener(e, v3(0, 1.6, 0), AHEAD, UP);
  play(e, hum, v3(0, 1.6, -5), 1, 1);
  for (i = 0; i < 360; i++) {                /* 6 секунд */
    static float out[1600];
    o.position.x = (float)(5 + sin(i * 0.05));
    d3s_scene_set_object(s, id, &o);
    d3s_engine_set_scene(e, s);
    d3s_engine_update(e, 1.0f / 60);
    d3s_engine_render(e, out, 800);
  }
  d3s_engine_get_stats(e, &st);
  printf("  ящик катается 6 с: расчётов поля %u\n", st.sims_done);
  CHECK(st.sims_done >= 2 && st.sims_done <= 8, "расчётов поля %u", st.sims_done);
  d3s_sound_destroy(hum);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
}

/* Сплошная плита из треугольников; у граней спереди и сзади свои материалы. */
static double slab_loss(const double (*slab)[2], const int (*mat)[2], int slabs, double from, double to) {
  static const int face[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}}, order[6] = {0, 1, 2, 0, 2, 3};
  static float pos[4 * 12 * 9];
  static int mats[4 * 12];
  d3s_scene *s = d3s_scene_create();
  d3s_mesh_desc m;
  d3s_voice_info info;
  double loss;
  int b, f, k, n = 0;
  for (b = 0; b < slabs; b++) for (f = 0; f < 6; f++) for (k = 0; k < 6; k++) {
    const int c = face[f][order[k]];
    pos[3 * n] = c & 1 ? 30.0f : -30.0f;
    pos[3 * n + 1] = c & 2 ? 30.0f : -30.0f;
    pos[3 * n + 2] = (float)slab[b][c & 4 ? 1 : 0];
    mats[n / 3] = mat[b][f == 1];
    n++;
  }
  memset(&m, 0, sizeof m);
  m.positions = pos;
  m.vertex_count = (uint32_t)n;
  m.triangle_count = (uint32_t)n / 3;
  m.materials = mats;
  CHECK(d3s_scene_set_mesh(s, &m) == D3S_OK, "сетка");
  loss = loss_between(s, v3(0.3, 0.2, from), v3(0.1, 0.4, to), &info);
  d3s_scene_destroy(s);
  return loss;
}

/* Кирпич снаружи и штукатурка внутри — одна стена; два приклеенных слоя — две. */
static void test_faces(void) {
  static const double one[1][2] = {{-0.1, 0.1}}, two[2][2] = {{-0.1, 0.1}, {0.1, 0.2}};
  static const int brick[1][2] = {{D3S_MAT_BRICK, D3S_MAT_BRICK}}, mixed[1][2] = {{D3S_MAT_BRICK, D3S_MAT_PLASTER}};
  static const int layers[2][2] = {{D3S_MAT_BRICK, D3S_MAT_BRICK}, {D3S_MAT_WOOD_PANEL, D3S_MAT_WOOD_PANEL}};
  const double same = slab_loss(one, brick, 1, -3, 3), there = slab_loss(one, mixed, 1, -3, 3), back = slab_loss(one, mixed, 1, 3, -3);
  const double both = slab_loss(two, layers, 2, -3, 3);
  CHECK(fabs(there - same) < 8 && fabs(there - back) < 0.5, "кирпич %.1f дБ, кирпич со штукатуркой %.1f и %.1f", same, there, back);
  CHECK(both > same + 3, "слой дерева прибавляет к кирпичу: %.1f против %.1f", both, same);
}

int main(void) {
  test_images();
  test_walls();
  test_stacked();
  test_faces();
  test_edge();
  test_own_body();
  test_doppler();
  test_teleport();
  test_attack();
  test_treble();
  test_itd();
  test_field_wall();
  test_moving_crate();
  test_thin_wall();
  test_on_floor();
  return check_done("physics");
}

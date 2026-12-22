/* Физика и DSP против теории и прямого счёта; регрессии на ошибки JS-версии. */
#include "check.h"
#include "dsp.h"

static double noise(d3s_rng *r) { return d3s_rand(r) * 2 - 1; }

/* ---------------- свёртка ---------------- */

static float *random_ir(d3s_rng *rng, int n) {
  float *h = (float *)malloc((size_t)n * sizeof(float));
  int i;
  for (i = 0; i < n; i++) h[i] = (float)(noise(rng) * exp(-3.0 * i / n));
  return h;
}

static void direct_conv(const float *x, int nx, const float *h, int nh, double *y) {
  int i, k;
  for (i = 0; i < nx; i++) {
    double s = 0;
    for (k = D3S_MAX(0, i - nh + 1); k <= i; k++) if (x[k] != 0) s += (double)x[k] * h[i - k];
    y[i] = s;
  }
}

/* Вход: всплеск, долгая тишина (свёртка должна заснуть), снова всплеск. */
static void test_convolver(int block, int ir_len, int phase) {
  const int max_ir = 9000, blocks = 24000 / block, n = blocks * block;
  d3s_rng rng = {123};
  d3s_conv_plan plan;
  d3s_convolver c;
  float *hl = random_ir(&rng, ir_len), *hr = random_ir(&rng, ir_len), *x = (float *)calloc((size_t)n, 4);
  float *l = (float *)calloc((size_t)n, 4), *r = (float *)calloc((size_t)n, 4);
  double *yl = (double *)malloc((size_t)n * 8), *yr = (double *)malloc((size_t)n * 8), err = 0, power = 0;
  int i, b;
  for (i = 0; i < 600; i++) { x[i] = (float)noise(&rng); x[n - 6000 + i] = (float)noise(&rng); }
  CHECK(d3s_conv_plan_init(&plan, block, max_ir) && d3s_conv_init(&c, &plan, phase, 4), "память");
  d3s_conv_accept(&c, d3s_kernel_create(&plan, hl, hr, ir_len));
  CHECK(!d3s_conv_process(&c, NULL, l, r, 1, 1), "первая ИХ ничего не вытесняет");
  CHECK(d3s_conv_can_accept(&c), "в тишине ИХ берётся сразу");
  for (b = 0; b < blocks; b++) {
    int silent = 1;
    for (i = 0; i < block; i++) silent &= x[b * block + i] == 0;
    d3s_conv_process(&c, silent ? NULL : x + b * block, l + b * block, r + b * block, 1, 1);
  }
  direct_conv(x, n, hl, ir_len, yl);
  direct_conv(x, n, hr, ir_len, yr);
  for (i = 0; i < n; i++) {
    err += pow(l[i] - yl[i], 2) + pow(r[i] - yr[i], 2);
    power += yl[i] * yl[i] + yr[i] * yr[i];
  }
  CHECK(sqrt(err / power) < 1e-5, "свёртка блок %d, ИХ %d: ошибка %g", block, ir_len, sqrt(err / power));
  d3s_conv_free(&c);
  d3s_conv_plan_free(&plan);
  free(hl); free(hr); free(x); free(l); free(r); free(yl); free(yr);
}

/* Подмена ИХ на ходу: выход — линейный переход между двумя точными свёртками. */
static void test_crossfade(void) {
  enum { B = 64, LEN = 5000, BLOCKS = 200, N = B * BLOCKS, AT = 83 };
  static float x[N], l[N], r[N];
  static double y0[N], y1[N];
  d3s_rng rng = {77};
  d3s_conv_plan plan;
  d3s_convolver c;
  float *h0 = random_ir(&rng, LEN), *h1 = random_ir(&rng, LEN);
  double err0 = 0, err1 = 0, power = 0, worst = 0;
  int i, b, swapped = 0, from = 0, period = B * D3S_TAIL_RATIO;
  for (i = 0; i < N; i++) x[i] = (float)noise(&rng);
  CHECK(d3s_conv_plan_init(&plan, B, LEN) && d3s_conv_init(&c, &plan, 0, 3), "память");
  d3s_conv_accept(&c, d3s_kernel_create(&plan, h0, h0, LEN));
  d3s_conv_process(&c, NULL, l, r, 1, 1);
  for (b = 0; b < BLOCKS; b++) {
    d3s_kernel *old;
    if (b == AT) d3s_conv_accept(&c, d3s_kernel_create(&plan, h1, h1, LEN));
    old = d3s_conv_process(&c, x + b * B, l + b * B, r + b * B, 1, 1);
    if (old) { swapped = b; d3s_kernel_free(old); }
  }
  direct_conv(x, N, h0, LEN, y0);
  direct_conv(x, N, h1, LEN, y1);
  CHECK(swapped > AT, "старая ИХ не вернулась");
  from = swapped * B - 3 * period;
  for (i = 0; i < N; i++) {
    double w = d3s_clamp((double)(i - from + 1) / (3 * period), 0, 1), want = y0[i] * (1 - w) + y1[i] * w;
    worst = D3S_MAX(worst, fabs(l[i] - want));
    if (i < from) err0 += pow(l[i] - y0[i], 2);
    if (i >= swapped * B) err1 += pow(l[i] - y1[i], 2);
    power += y0[i] * y0[i];
  }
  CHECK(sqrt(err0 / power) < 1e-5 && sqrt(err1 / power) < 1e-5, "до и после перехода: %g, %g", sqrt(err0 / power), sqrt(err1 / power));
  CHECK(worst < 1e-3 * sqrt(power / N) + 1e-4, "внутри перехода: %g", worst);
  d3s_conv_free(&c);
  d3s_conv_plan_free(&plan);
  free(h0); free(h1);
}

/* ---------------- выход ---------------- */

static void test_limiter(void) {
  d3s_limiter m;
  d3s_rng rng = {9};
  float peak = 0, l[512], r[512], quiet[512];
  int b, i;
  d3s_limiter_init(&m, 48000);
  for (i = 0; i < 512; i++) { quiet[i] = l[i] = (float)noise(&rng) * 0.5f; r[i] = 0; }
  d3s_limiter_process(&m, l, r, 512);
  for (i = 63; i < 512; i++) CHECK(l[i] == quiet[i - 63], "тихий сигнал изменился");
  for (b = 0; b < 400; b++) {
    float g = b % 7 ? 0.3f : 8.0f;
    for (i = 0; i < 512; i++) { l[i] = (float)noise(&rng) * g; r[i] = d3s_rand(&rng) < 0.01 ? 20.0f : 0.1f; }
    if (b == 50) l[3] = NAN;
    if (b == 51) r[9] = INFINITY;
    d3s_limiter_process(&m, l, r, 512);
    for (i = 0; i < 512; i++) {
      CHECK(isfinite(l[i]) && isfinite(r[i]), "лимитер выпустил NaN");
      peak = D3S_MAX(peak, D3S_MAX(fabsf(l[i]), fabsf(r[i])));
    }
  }
  CHECK(peak <= 0.8912f && peak > 0.85f, "пик после лимитера %g", peak);
}

static void test_resampler(void) {
  static float x[8192];
  const double freq[3] = {1000, 8000, 15000}, ratio[3] = {44100 / 48000.0, 0.5, 1};
  int f, k, i;
  d3s_sinc_init();
  for (f = 0; f < 3; f++) for (k = 0; k < 3; k++) {
    double err = 0, w = 2 * D3S_PI * freq[f] / 44100;
    for (i = 0; i < 8192; i++) x[i] = (float)sin(w * i);
    for (i = 0; i < 4000; i++) {
      double pos = 100.37 + i * ratio[k], e = d3s_sinc_read(x + (int)pos - 15, pos - floor(pos), ratio[k]) - sin(w * pos);
      err += e * e;
    }
    CHECK(10 * log10(err / 4000 * 2) < -70, "ресемплер %g Гц x%g: шум %.1f дБ", freq[f], ratio[k], 10 * log10(err / 2000));
  }
  /* ускорение вдвое: 18 кГц легли бы зеркалом на 8.1 кГц */
  {
    double w = 2 * D3S_PI * 18000 / 44100, power = 0;
    for (i = 0; i < 8192; i++) x[i] = (float)sin(w * i);
    for (i = 0; i < 3000; i++) {
      double pos = 100.37 + i * 2.0, y = d3s_sinc_read(x + (int)pos - 15, pos - floor(pos), 2);
      power += y * y;
    }
    CHECK(10 * log10(power / 1500) < -60, "зеркала при ускорении: %.1f дБ", 10 * log10(power / 1500));
  }
}

/* ---------------- физика ---------------- */

static void test_head(void) {
  d3s_head h;
  int deg, k;
  h.radius = 0.0875;
  memset(h.pos, 0, sizeof h.pos);
  /* спереди и сзади сдвига нет, слева и справа он зеркален */
  CHECK(fabs(d3s_woodworth(0, 0.0875, 343)) < 1e-12, "ITD спереди и сзади");
  CHECK_NEAR(d3s_woodworth(1, 0.0875, 343.2), 0.000655, 2e-6, 0, "ITD сбоку");
  for (deg = 0; deg < 90; deg += 10) {
    double a = deg * D3S_PI / 180;
    CHECK_NEAR(d3s_woodworth(sin(a), 0.0875, 343), -d3s_woodworth(-sin(a), 0.0875, 343), 1e-12, 0, "симметрия %d", deg);
    CHECK_NEAR(d3s_woodworth(sin(a), 0.0875, 343), 0.0875 / 343 * (a + sin(a)), 1e-12, 0, "формула Вудворта %d", deg);
  }
  /* куда бы ни смотрела голова, источник по направлению взгляда — спереди */
  for (deg = 0; deg < 360; deg += 15) {
    double a = deg * D3S_PI / 180;
    const double f[3] = {-sin(a), 0, -cos(a)}, up[3] = {0, 1, 0}, right[3] = {cos(a), 0, -sin(a)};
    d3s_path p;
    d3s_tap t;
    memset(&p, 0, sizeof p);
    p.dist = 1;
    for (k = 0; k < D3S_BANDS; k++) p.bands[k] = 1;
    d3s_head_orient(&h, f, up);
    memcpy(p.dir, f, sizeof f);
    d3s_binaural_tap(&p, &h, 343, &t);
    CHECK(fabsf(t.delay[0] - t.delay[1]) < 1e-9f && fabsf(t.gain[0][2] - t.gain[1][2]) < 1e-6f && t.gain[0][2] > 0.3f, "взгляд %d°: звук не спереди", deg);
    memcpy(p.dir, right, sizeof right);
    d3s_binaural_tap(&p, &h, 343, &t);
    CHECK(t.delay[0] > t.delay[1] + 0.0006f && t.gain[1][2] > t.gain[0][2] * 4, "взгляд %d°: право не справа", deg);
  }
}

static d3s_scene *room_scene(float w, float d, float h, int mat) {
  d3s_scene *s = d3s_scene_create();
  d3s_room r;
  r.width = w; r.depth = d; r.height = h;
  r.walls = r.floor = r.ceiling = mat;
  CHECK(d3s_scene_set_room(s, &r) == D3S_OK, "комната");
  return s;
}

/* Уровень поля против p² = 16π/A и RT60 ИХ против симуляции. */
static void test_field(float w, float d, float h, int mat, double dist) {
  d3s_scene *s = room_scene(w, d, h, mat);
  const double S[3] = {0, 1.6, -dist}, L[3] = {0, 1.6, 0}, fwd[3] = {0, 0, -1}, up[3] = {0, 1, 0};
  d3s_sim_params p = d3s_sim_defaults();
  d3s_air air;
  d3s_field f;
  d3s_ir ir;
  d3s_head head;
  double sum = 0, area = 2.0 * (w * d + w * h + d * h), theory, db, rt;
  int i;
  d3s_air_init(&air, 20, 45, 101.325);
  p.rays = 2048; p.seconds = 4; p.seed = 3; p.min_order = 1;
  CHECK(d3s_simulate(d3s_scene_snapshot(s), NULL, S, L, &air, &p, NULL, &f) == D3S_OK, "симуляция");
  for (i = 0; i < f.bins; i++) sum += f.energy[2 * f.bins + i];
  theory = 16 * D3S_PI / (area * d3s_material_builtin(mat)->absorption[2]);
  db = 10 * log10(sum * 16 / theory);
  CHECK(fabs(db) < 1.5, "поле %gx%gx%g: %.2f дБ от теории", w, d, h, db);
  head.radius = 0.0875;
  memcpy(head.pos, L, sizeof L);
  d3s_head_orient(&head, fwd, up);
  CHECK(d3s_ir_build(&f, &head, air.c, 48000, 4, 3, &ir) == D3S_OK, "ИХ");
  rt = d3s_measure_rt60(ir.left, ir.length, 48000);
  /* у ковролина бас звенит в разы дольше середины: широкополосный RT60 там ни о чём */
  if (mat == D3S_MAT_PLASTER) CHECK(rt > f.rt60[2] * 0.5 && rt < f.rt60[2] * 1.5, "RT60 ИХ %.2f, симуляция %.2f", rt, f.rt60[2]);
  printf("  поле %gx%gx%g: %+.1f дБ от теории, RT60 %.2f с (ИХ %.2f)\n", w, d, h, db, f.rt60[2], rt);
  d3s_ir_free(&ir);
  d3s_field_free(&f);
  d3s_scene_destroy(s);
}

static d3s_object box(float x, float y, float z, float sx, float sy, float sz, int mat) {
  d3s_object o;
  memset(&o, 0, sizeof o);
  o.position.x = x; o.position.y = y; o.position.z = z;
  o.size.x = sx; o.size.y = sy; o.size.z = sz;
  o.material = mat;
  return o;
}

static void test_js_bugs(void) {
  /* квадрат в стороне: луч мимо сетки обязан попасть в предмет */
  const float quad[] = {5, 0, 0, 6, 0, 0, 5, 1, 0};
  d3s_scene *s = d3s_scene_create();
  d3s_mesh_desc m;
  d3s_object o = box(0, 0, 5, 2, 2, 0.1f, D3S_MAT_GLASS);
  d3s_ray_hit h;
  d3s_vec3 from = {0, 0, 0}, dir = {0, 0, 1}, slanted = {0, 0.6f, 0.8f};
  memset(&m, 0, sizeof m);
  m.positions = quad; m.vertex_count = 3; m.triangle_count = 1;
  CHECK(d3s_scene_set_mesh(s, &m) == D3S_OK, "сетка");
  CHECK(d3s_scene_add_object(s, &o) == 0, "предмет");
  CHECK(d3s_scene_raycast(s, from, dir, 100, &h) && h.object == 0 && fabsf(h.distance - 4.95f) < 1e-4f, "луч прошёл сквозь стекло");
  CHECK(!d3s_scene_raycast(s, from, dir, 4, &h), "дальность не учтена");
  /* изнутри ящика нормаль берётся у грани выхода */
  o = box(0, 0, 0, 2, 2, 2, D3S_MAT_BRICK);
  CHECK(d3s_scene_set_object(s, 0, &o) == D3S_OK, "замена");
  CHECK(d3s_scene_raycast(s, from, slanted, 100, &h) && h.normal.z < -0.999f, "нормаль изнутри: %g %g %g", h.normal.x, h.normal.y, h.normal.z);
  d3s_scene_destroy(s);
}

/* BVH против перебора на случайной каше из треугольников. */
static void test_bvh(void) {
  enum { TRIS = 3000 };
  static float pos[TRIS * 9];
  d3s_rng rng = {31};
  d3s_mesh_desc d;
  d3s_mesh *m = NULL, *one;
  int i, k, bad = 0;
  for (i = 0; i < TRIS; i++) {
    double c[3];
    for (k = 0; k < 3; k++) c[k] = noise(&rng) * 20;
    for (k = 0; k < 9; k++) pos[i * 9 + k] = (float)(c[k % 3] + noise(&rng));
  }
  memset(&d, 0, sizeof d);
  d.positions = pos; d.vertex_count = TRIS * 3; d.triangle_count = TRIS;
  CHECK(d3s_mesh_build(&d, 1, &m) == D3S_OK, "сетка");
  for (i = 0; i < 300; i++) {
    double o[3], v[3], best = 1e9;
    const double zero[3] = {0, 0, 0};
    d3s_hit h, g;
    int hit;
    for (k = 0; k < 3; k++) { o[k] = noise(&rng) * 20; v[k] = noise(&rng); }
    d3s_segment(zero, v, v);
    hit = d3s_mesh_trace(m, o, v, 1e9, &h);
    /* тот же код на дереве из одного листа — это и есть перебор */
    for (k = 0; k < TRIS; k++) {
      d3s_node leaf;
      d3s_mesh flat = *m;
      flat.nodes = &leaf;
      leaf = m->nodes[0];
      leaf.first = k; leaf.count = 1;
      one = &flat;
      if (d3s_mesh_trace(one, o, v, best, &g)) best = g.t;
    }
    if (hit != (best < 1e9) || (hit && fabs(h.t - best) > 1e-9)) bad++;
  }
  CHECK(!bad, "BVH: расхождений %d", bad);
  d3s_mesh_release(m);
  /* мусор на входе */
  pos[4] = NAN;
  CHECK(d3s_mesh_build(&d, 1, &m) == D3S_ERR_ARGUMENT && !m, "NaN в сетке");
  pos[4] = 0;
  d.material = 1;
  CHECK(d3s_mesh_build(&d, 1, &m) == D3S_ERR_ARGUMENT, "нет такого материала");
  /* все треугольники в одной точке: дерево обязано построиться */
  memset(pos, 0, sizeof pos);
  d.material = 0;
  CHECK(d3s_mesh_build(&d, 1, &m) == D3S_OK, "вырожденная сетка");
  d3s_mesh_release(m);
}

int main(void) {
  test_convolver(64, 40, 0);
  test_convolver(64, 1024, 3);
  test_convolver(64, 1025, 5);
  test_convolver(128, 9000, 7);
  test_convolver(256, 8999, 2);
  test_convolver(512, 3000, 1);
  test_crossfade();
  test_limiter();
  test_resampler();
  test_head();
  test_field(6, 8, 3, D3S_MAT_PLASTER, 2);
  test_field(6, 8, 3, D3S_MAT_CARPET, 2);
  test_field(12, 16, 6, D3S_MAT_PLASTER, 4);
  test_js_bugs();
  test_bvh();
  return check_done("dsp");
}

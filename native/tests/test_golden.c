/* Сверка с JS-движком: те же входы — те же числа. */
#include "check.h"
#include "dsp.h"
#include "golden.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define DEG (D3S_PI / 180)

static d3s_vec3 v3(double x, double y, double z) { d3s_vec3 v; v.x = (float)x; v.y = (float)y; v.z = (float)z; return v; }

static void add_object(d3s_scene *s, int shape, int mat, const double *v) {
  d3s_object o;
  memset(&o, 0, sizeof o);
  o.shape = (d3s_shape)shape;
  o.material = mat;
  o.position = v3(v[0], v[1], v[2]);
  o.rotation = d3s_quat_from_euler((float)v[3], (float)v[4], (float)v[5]);
  o.size = v3(v[6], v[7], v[8]);
  CHECK(d3s_scene_add_object(s, &o) >= 0, "объект не добавлен");
}

static void add_level(d3s_scene *s, int level) {
  d3s_mesh_desc m;
  int i;
  memset(&m, 0, sizeof m);
  m.positions = g_levels[level].tris;
  m.vertex_count = (uint32_t)g_levels[level].count * 3;
  m.triangle_count = (uint32_t)g_levels[level].count;
  m.materials = g_levels[level].mats;
  CHECK(d3s_scene_set_mesh(s, &m) == D3S_OK, "сетка не построена");
  for (i = 0; i < g_levels[level].portal_count; i++) {
    const double *p = g_levels[level].portals[i];
    d3s_portal q;
    q.center = v3(p[0], p[1], p[2]);
    /* отрицательная ширина в эталоне — проём вдоль Z */
    q.half_width = p[3] > 0 ? v3(p[3], 0, 0) : v3(0, 0, -p[3]);
    q.half_height = v3(0, p[4], 0);
    d3s_scene_add_portal(s, &q);
  }
}

static void test_air(void) {
  int i, b;
  for (i = 0; i < COUNT(g_air); i++) {
    d3s_air a;
    d3s_air_init(&a, g_air[i].in[0], g_air[i].in[1], g_air[i].in[2]);
    CHECK_NEAR(a.c, g_air[i].c, 0, 1e-8, "c: %g / %g", a.c, g_air[i].c);
    CHECK_NEAR(a.rho, g_air[i].rho, 0, 1e-8, "rho");
    for (b = 0; b < 7; b++) CHECK_NEAR(a.alpha_db[b], g_air[i].alpha[b], 0, 1e-8, "alpha %d", b);
  }
}

/* Самый похожий из ещё не занятых: порядок отражений в C и JS разный. */
static int closest(const double (*have)[9], int n, int size, const double *want, const char *used) {
  double best = INFINITY;
  int i, k, at = -1;
  for (i = 0; i < n; i++) {
    double d = 0;
    if (used[i]) continue;
    for (k = 0; k < size; k++) d += fabs(have[i][k] - want[k]) / (fabs(want[k]) + 1e-6) * (k < 2 ? 1e3 : 1);
    if (d < best) { best = d; at = i; }
  }
  return at;
}

/*
 * Обход преграды с JS не сравнить: он не проверяет, свободен ли путь, и ведёт
 * звук поверх стены до потолка. Сверяемся с перебором сотен тысяч точек.
 */
static void check_detour(const d3s_snapshot *s, const d3s_ignore *g, const double (*S)[3], const double (*L)[3],
                         const d3s_bend *bends, int n, const char *name) {
  const double length = sqrt(pow((*S)[0] - (*L)[0], 2) + pow((*S)[1] - (*L)[1], 2) + pow((*S)[2] - (*L)[2], 2));
  double best = INFINITY, found = INFINITY, at[3] = {0, 0, 0}, u[3];
  d3s_rng rnd = {7};
  int i, k;
  for (i = 0; i < 300000; i++) {
    const int near = i > 150000 && best < INFINITY;       /* потом уточняем вокруг лучшей */
    double p[3], d;
    for (k = 0; k < 3; k++) p[k] = near ? at[k] + (d3s_rand(&rnd) - 0.5) * 0.5 : ((*S)[k] + (*L)[k]) / 2 + (d3s_rand(&rnd) - 0.5) * (length + 4);
    d = d3s_segment(*S, p, u) + d3s_segment(p, *L, u) - length;
    if (d >= best || d3s_occluded(s, g, *S, p) || d3s_occluded(s, g, p, *L)) continue;
    best = d;
    memcpy(at, p, sizeof at);
  }
  for (i = 0; i < n; i++) {
    if (bends[i].loss[2] < 0.999) continue;               /* сквозь створку, а не мимо */
    found = D3S_MIN(found, d3s_segment(*S, bends[i].p, u) + d3s_segment(bends[i].p, *L, u) - length);
  }
  CHECK((best < INFINITY) == (found < INFINITY), "%s: обход %g, перебор %g", name, found, best);
  if (best < INFINITY) CHECK(found < best * 1.25 + 0.01 && found > best * 0.8 - 0.01, "%s: обход +%.3f м, перебор +%.3f м", name, found, best);
}

static void test_scenes(void) {
  int i, b, k, e;
  for (i = 0; i < COUNT(g_scenes); i++) {
    d3s_scene *s = d3s_scene_create();
    d3s_snapshot *snap;
    d3s_path paths[D3S_TAPS];
    d3s_occlusion occ;
    d3s_ignore ignore;
    d3s_bend bends[D3S_MAX_BENDS];
    d3s_air air;
    d3s_head head;
    d3s_field f;
    d3s_sim_params sp = d3s_sim_defaults();
    const char *name = g_scenes[i].name;
    double yaw = g_scenes[i].yaw * DEG, pitch = g_scenes[i].pitch * DEG;
    const double fwd[3] = {-sin(yaw) * cos(pitch), sin(pitch), -cos(yaw) * cos(pitch)}, up[3] = {0, 1, 0};
    int n, direct, blocked;
    char used[D3S_TAPS] = {0};

    if (g_scenes[i].level < 0) {
      d3s_room r;
      r.width = (float)g_scenes[i].room[0]; r.depth = (float)g_scenes[i].room[1]; r.height = (float)g_scenes[i].room[2];
      r.walls = g_scenes[i].mats[0]; r.floor = g_scenes[i].mats[1]; r.ceiling = g_scenes[i].mats[2];
      CHECK(d3s_scene_set_room(s, &r) == D3S_OK, "%s: комната", name);
    } else add_level(s, g_scenes[i].level);
    for (k = 0; k < g_scenes[i].objects; k++) {
      int q = g_scenes[i].first_object + k;
      add_object(s, g_objects[q].shape, g_objects[q].mat, g_objects[q].v);
    }
    snap = d3s_scene_snapshot(s);
    d3s_air_init(&air, g_scenes[i].air[0], g_scenes[i].air[1], g_scenes[i].air[2]);

    d3s_ignore_init(&ignore, snap, g_scenes[i].S, g_scenes[i].L, 0, 0);
    blocked = d3s_is_blocked(snap, &ignore, g_scenes[i].S, g_scenes[i].L);
    n = blocked ? d3s_find_bends(snap, &ignore, g_scenes[i].S, g_scenes[i].L, bends) : 0;
    d3s_occlude(snap, &ignore, &air, g_scenes[i].S, g_scenes[i].L, 0.3, bends, n, &occ);
    direct = d3s_direct_paths(&air, g_scenes[i].S, g_scenes[i].L, 0.3, &occ, paths);
    CHECK((g_scenes[i].loss_db > 0.01) == blocked, "%s: преграда %g / %g дБ", name, occ.loss_db, g_scenes[i].loss_db);
    if (blocked) check_detour(snap, &ignore, &g_scenes[i].S, &g_scenes[i].L, bends, n, name);
    else CHECK_NEAR(paths[0].delay, g_scenes[i].delay, 1e-8, 1e-6, "%s: задержка %g / %g", name, paths[0].delay, g_scenes[i].delay);
    if (blocked) {
      printf("  %s: преграда %.1f дБ, обходов %d (в JS %.1f дБ)\n", name, occ.loss_db, n, g_scenes[i].loss_db);
    } else for (b = 0; b < 7; b++) {
      CHECK_NEAR(paths[0].bands[b], g_scenes[i].bands[b], 1e-9, 1e-5, "%s: полоса %d: %g / %g", name, b, paths[0].bands[b], g_scenes[i].bands[b]);
    }

    n = d3s_image_paths(snap, &ignore, &air, g_scenes[i].S, g_scenes[i].L, 0.3, 2, paths + direct);
    CHECK(n == g_scenes[i].images, "%s: отражений %d / %d", name, n, g_scenes[i].images);
    {
      double have[D3S_IMAGES][9] = {{0}}, want[9] = {0};
      for (k = 0; k < n; k++) {
        have[k][0] = paths[direct + k].delay;
        for (b = 0; b < 7; b++) have[k][b + 2] = paths[direct + k].bands[b];
      }
      for (k = 0; k < g_scenes[i].images; k++) {
        int q = g_scenes[i].first_image + k, at;
        want[0] = g_images[q].delay;
        for (b = 0; b < 7; b++) want[b + 2] = g_images[q].bands[b];
        at = closest(have, n, 9, want, used);
        if (at < 0) break;
        used[at] = 1;
        CHECK_NEAR(have[at][0], want[0], 1e-8, 1e-6, "%s: отражение %d, задержка", name, k);
        for (b = 0; b < 7; b++) CHECK_NEAR(have[at][b + 2], want[b + 2], 1e-9, 1e-5, "%s: отражение %d, полоса %d", name, k, b);
      }
    }

    head.radius = 0.0875;
    memcpy(head.pos, g_scenes[i].L, sizeof head.pos);
    d3s_head_orient(&head, fwd, up);
    {
      double have[D3S_TAPS][9] = {{0}};
      int count = 0;
      for (k = 0; k < direct + n; k++) {
        d3s_tap tap;
        const double *g = g_taps[g_scenes[i].first_tap];
        if (!d3s_binaural_tap(&paths[k], &head, air.c, &tap)) continue;
        if (k == 0) {
          CHECK_NEAR(tap.notch_hz, g[8], 0, 1e-5, "%s: вырез", name);
          CHECK_NEAR(tap.notch_db, g[9], 0, 1e-5, "%s: вырез, дБ", name);
          if (!blocked) for (e = 0; e < 2; e++) CHECK_NEAR(tap.delay[e], g[e], 2e-8, 1e-6, "%s: прямой звук, ухо %d", name, e);
          if (!blocked) for (e = 0; e < 6; e++) CHECK_NEAR(tap.gain[e / 3][e % 3], g[2 + e], 1e-8, 1e-5, "%s: прямой звук, усиление", name);
        }
        if (k < direct) continue;
        have[count][0] = tap.delay[0];
        have[count][1] = tap.delay[1];
        for (e = 0; e < 6; e++) have[count][2 + e] = tap.gain[e / 3][e % 3];
        count++;
      }
      CHECK(count == g_scenes[i].taps - 1, "%s: отводов %d / %d", name, count + 1, g_scenes[i].taps);
      memset(used, 0, sizeof used);
      for (k = 1; k < g_scenes[i].taps; k++) {
        const double *g = g_taps[g_scenes[i].first_tap + k];
        const int at = closest(have, count, 8, g, used);
        if (at < 0) break;
        used[at] = 1;
        for (e = 0; e < 2; e++) CHECK_NEAR(have[at][e], g[e], 2e-8, 1e-6, "%s: отвод %d, ухо %d: %g / %g", name, k, e, have[at][e], g[e]);
        for (e = 2; e < 8; e++) CHECK_NEAR(have[at][e], g[e], 1e-8, 1e-5, "%s: отвод %d, усиление", name, k);
      }
    }

    /* траектории хаотичны: сравниваем средние с допуском по разбросу JS */
    {
      double mean[16] = {0};
      int seed;
      sp.rays = 512; sp.seconds = 3;
      sp.min_order = g_scenes[i].level < 0 ? 2 : 1;
      for (seed = 1; seed <= G_SEEDS; seed++) {
        sp.seed = (uint32_t)seed;
        CHECK(d3s_simulate(snap, &ignore, g_scenes[i].S, g_scenes[i].L, &air, &sp, NULL, &f) == D3S_OK, "%s: симуляция", name);
        mean[0] += (double)f.bounces / G_SEEDS;
        mean[1] += (double)f.deposits / G_SEEDS;
        for (b = 0; b < 7; b++) {
          for (k = 0; k < f.bins; k++) mean[2 + b] += f.energy[(size_t)b * f.bins + k] / G_SEEDS;
          mean[9 + b] += f.rt60[b] / G_SEEDS;
        }
        d3s_field_free(&f);
      }
      for (k = 0; k < 16; k++) {
        double tol = 4.5 * g_scenes[i].dev[k] * sqrt(2.0 / G_SEEDS);
        /* щель у закрытой двери ловит единицы лучей из тысяч: ниже -30 дБ от открытой
           двери результат случаен (на 60000 лучах JS и C сходятся) */
        if (k >= 2 && k < 9) tol = D3S_MAX(tol, 5e-5);
        CHECK_NEAR(mean[k], g_scenes[i].mean[k], tol, 0.01, "%s: поле, величина %d: %g / %g (допуск %g)", name, k, mean[k], g_scenes[i].mean[k], tol);
      }
    }
    d3s_scene_destroy(s);
  }
}

static void test_rays(void) {
  d3s_scene *level = d3s_scene_create(), *room = d3s_scene_create();
  d3s_room r = {12, 12, 5, 0, 0, 0};
  int i, k;
  add_level(level, 0);
  d3s_scene_set_room(room, &r);
  for (i = 0; i < COUNT(g_ray_objects); i++) add_object(room, g_ray_objects[i].shape, g_ray_objects[i].mat, g_ray_objects[i].v);
  for (i = 0; i < COUNT(g_rays); i++) {
    const double *v = g_rays[i].v;
    d3s_hit h;
    int ok = d3s_trace(d3s_scene_snapshot(g_rays[i].level >= 0 ? level : room), NULL, v, v + 3, &h);
    CHECK(ok == (v[6] > 0), "луч %d: попадание %d", i, ok);
    if (!ok) continue;
    CHECK_NEAR(h.t, v[6], 2e-5, 1e-5, "луч %d: t %g / %g", i, h.t, v[6]);
    for (k = 0; k < 3; k++) CHECK_NEAR(h.n[k], v[7 + k], 2e-4, 0, "луч %d: нормаль", i);
  }
  d3s_scene_destroy(level);
  d3s_scene_destroy(room);
}

static void test_ir(void) {
  const double fwd[3] = {0, 0, -1}, up[3] = {0, 1, 0};
  d3s_field f;
  d3s_head h;
  d3s_ir ir;
  int i;
  memset(&f, 0, sizeof f);
  f.bins = G_IR_BINS;
  f.bin_sec = 0.004;
  f.receiver = 0.5;
  f.energy = (double *)g_ir_energy;
  f.bin_energy = (double *)g_ir_total;
  for (i = 0; i < 3; i++) f.dir[i] = (double *)g_ir_dir[i];
  h.radius = 0.0875;
  memset(h.pos, 0, sizeof h.pos);
  d3s_head_orient(&h, fwd, up);
  CHECK(d3s_ir_build(&f, &h, 343, 48000, 3, 17, &ir) == D3S_OK, "ИХ не построена");
  CHECK(ir.length == G_IR_LENGTH, "длина ИХ %d / %d", ir.length, G_IR_LENGTH);
  CHECK_NEAR(ir.peak, g_ir_peak, 0, 1e-5, "пик ИХ %g / %g", ir.peak, g_ir_peak);
  for (i = 0; i * 97 < ir.length; i++) {
    CHECK_NEAR(ir.left[i * 97], g_ir_samples[i * 2], 1e-6 * g_ir_peak, 1e-5, "ИХ, левое, %d", i * 97);
    CHECK_NEAR(ir.right[i * 97], g_ir_samples[i * 2 + 1], 1e-6 * g_ir_peak, 1e-5, "ИХ, правое, %d", i * 97);
  }
  d3s_ir_free(&ir);
}

static void test_spatializer(void) {
  d3s_spatializer s;
  d3s_pool pool;
  d3s_tap t[3];
  d3s_rng rng = {5};
  double err = 0, power = 0;
  int b, i, k;
  CHECK(d3s_pool_init(&pool, 1000) && d3s_spat_init(&s, &pool, 48000, 1.5), "память");
  for (k = 0; k < 3; k++) {
    const double *g = g_spat_taps[k];
    t[k].id = k ? D3S_TAP_IMAGE + k : D3S_TAP_DIRECT;
    t[k].delay[0] = (float)g[0]; t[k].delay[1] = (float)g[1];
    for (i = 0; i < 6; i++) t[k].gain[i / 3][i % 3] = (float)g[2 + i];
    t[k].notch_hz = (float)g[8]; t[k].notch_db = (float)g[9];
  }
  d3s_spat_set_taps(&s, t, 3, 0);
  for (b = 0; b < 150; b++) {
    float x[128], l[128] = {0}, r[128] = {0};
    for (i = 0; i < 128; i++) x[i] = (float)(d3s_rand(&rng) * 2 - 1);
    d3s_spat_process(&s, x, l, r, 128, 0);
    if (b < 40) continue;               /* в JS усиления и вырез вначале нарастают */
    for (i = 0; i < 2; i++) {
      int at = i ? (b * 31 + 64) % 128 : b % 128;
      double dl = l[at] - g_spat[(b * 2 + i) * 2], dr = r[at] - g_spat[(b * 2 + i) * 2 + 1];
      err += dl * dl + dr * dr;
      power += l[at] * l[at] + r[at] * r[at];
    }
  }
  /* белый шум до 24 кГц — худший случай для интерполяции: ядро в C сглажено иначе */
  CHECK(sqrt(err / power) < 0.01, "спатиализатор: %g", sqrt(err / power));
  printf("  спатиализатор против JS: %.1f дБ\n", 10 * log10(err / power + 1e-30));
  d3s_spat_free(&s);
  d3s_pool_free(&pool);
}

static void test_fdn(void) {
  d3s_fdn f;
  d3s_rng rng = {6};
  double err = 0, power = 0;
  int b, i;
  CHECK(d3s_fdn_init(&f, 48000), "память");
  d3s_fdn_set(&f, g_fdn_delays, 1.31, 0.51, 260);
  for (b = 0; b < 400; b++) {
    float x[128], l[128] = {0}, r[128] = {0};
    for (i = 0; i < 128; i++) x[i] = b < 40 ? (float)(d3s_rand(&rng) * 2 - 1) : 0;
    d3s_fdn_process(&f, x, l, r, 128);
    err += pow(l[b % 128] - g_fdn[b * 2], 2) + pow(r[b % 128] - g_fdn[b * 2 + 1], 2);
    power += pow(g_fdn[b * 2], 2) + pow(g_fdn[b * 2 + 1], 2);
  }
  CHECK(sqrt(err / power) < 1e-3, "FDN: %g", sqrt(err / power));
  printf("  FDN против JS: %.1f дБ\n", 10 * log10(err / power + 1e-30));
  d3s_fdn_free(&f);
}

int main(void) {
  test_air();
  test_scenes();
  test_rays();
  test_ir();
  test_spatializer();
  test_fdn();
  return check_done("golden");
}

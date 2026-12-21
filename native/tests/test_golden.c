/* Сверка с JS-движком: те же входы — те же числа. */
#include "check.h"
#include "dsp.h"
#include "golden.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define DEG (D3S_PI / 180)

static d3s_vec3 v3(double x, double y, double z) { d3s_vec3 v; v.x = (float)x; v.y = (float)y; v.z = (float)z; return v; }

static void add_object(d3s_scene *s, int shape, int mat, const double *v) {
  d3s_object o;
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

static int by_id(const void *a, const void *b) { return ((const d3s_path *)a)->id - ((const d3s_path *)b)->id; }

static void test_scenes(void) {
  int i, b, k, e;
  for (i = 0; i < COUNT(g_scenes); i++) {
    d3s_scene *s = d3s_scene_create();
    d3s_snapshot *snap;
    d3s_path paths[D3S_MAX_PATHS];
    d3s_occlusion occ;
    d3s_air air;
    d3s_head head;
    d3s_field f;
    d3s_sim_params sp = d3s_sim_defaults();
    const char *name = g_scenes[i].name;
    double yaw = g_scenes[i].yaw * DEG, pitch = g_scenes[i].pitch * DEG;
    const double fwd[3] = {sin(yaw) * cos(pitch), sin(pitch), -cos(yaw) * cos(pitch)}, up[3] = {0, 1, 0};
    int n, t;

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

    d3s_direct_path(snap, &air, g_scenes[i].S, g_scenes[i].L, 0.3, &paths[0], &occ);
    CHECK_NEAR(paths[0].delay, g_scenes[i].delay, 1e-8, 1e-6, "%s: задержка %g / %g", name, paths[0].delay, g_scenes[i].delay);
    CHECK_NEAR(occ.loss_db, g_scenes[i].loss_db, 1e-4, 1e-5, "%s: преграда %g / %g дБ", name, occ.loss_db, g_scenes[i].loss_db);
    for (b = 0; b < 7; b++) {
      CHECK_NEAR(paths[0].bands[b], g_scenes[i].bands[b], 1e-9, 1e-5, "%s: полоса %d: %g / %g", name, b, paths[0].bands[b], g_scenes[i].bands[b]);
    }

    n = d3s_image_paths(snap, &air, g_scenes[i].S, g_scenes[i].L, 0.3, 2, paths + 1);
    CHECK(n == g_scenes[i].images, "%s: отражений %d / %d", name, n, g_scenes[i].images);
    qsort(paths + 1, (size_t)n, sizeof *paths, by_id);
    for (k = 0; k < n && k < g_scenes[i].images; k++) {
      int q = g_scenes[i].first_image + k;
      CHECK_NEAR(paths[k + 1].delay, g_images[q].delay, 1e-8, 1e-6, "%s: отражение %d, задержка", name, k);
      for (b = 0; b < 7; b++) CHECK_NEAR(paths[k + 1].bands[b], g_images[q].bands[b], 1e-9, 1e-5, "%s: отражение %d, полоса %d", name, k, b);
    }

    head.radius = 0.0875;
    memcpy(head.pos, g_scenes[i].L, sizeof head.pos);
    d3s_head_orient(&head, fwd, up);
    for (k = t = 0; k <= n; k++) {
      d3s_tap tap;
      const double *g;
      if (!d3s_binaural_tap(&paths[k], &head, air.c, &tap)) continue;
      if (t >= g_scenes[i].taps) { t++; break; }
      g = g_taps[g_scenes[i].first_tap + t].v;
      if (g_taps[g_scenes[i].first_tap + t].front) {
        for (e = 0; e < 2; e++) CHECK_NEAR(tap.delay[e], g[e], 2e-8, 1e-6, "%s: отвод %d, ухо %d: %g / %g", name, t, e, tap.delay[e], g[e]);
      }
      for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) CHECK_NEAR(tap.gain[e][b], g[2 + e * 3 + b], 1e-8, 1e-5, "%s: отвод %d, усиление", name, t);
      CHECK_NEAR(tap.notch_hz, g[8], 0, 1e-5, "%s: вырез", name);
      CHECK_NEAR(tap.notch_db, g[9], 0, 1e-5, "%s: вырез, дБ", name);
      t++;
    }
    CHECK(t == g_scenes[i].taps, "%s: отводов %d / %d", name, t, g_scenes[i].taps);

    /* траектории хаотичны: сравниваем средние с допуском по разбросу JS */
    {
      double mean[16] = {0};
      int seed;
      sp.rays = 512; sp.seconds = 3;
      sp.min_order = g_scenes[i].level < 0 ? 2 : 1;
      for (seed = 1; seed <= G_SEEDS; seed++) {
        sp.seed = (uint32_t)seed;
        CHECK(d3s_simulate(snap, g_scenes[i].S, g_scenes[i].L, &air, &sp, NULL, &f) == D3S_OK, "%s: симуляция", name);
        mean[0] += (double)f.bounces / G_SEEDS;
        mean[1] += (double)f.deposits / G_SEEDS;
        for (b = 0; b < 7; b++) {
          for (k = 0; k < f.bins; k++) mean[2 + b] += f.energy[(size_t)b * f.bins + k] / G_SEEDS;
          mean[9 + b] += f.rt60[b] / G_SEEDS;
        }
        d3s_field_free(&f);
      }
      for (k = 0; k < 16; k++) {
        /* twoRooms: лучи, ушедшие мимо сетки, JS теряет, даже если их ждёт предмет
           (дверь в проёме); у нас они отражаются — отскоков на 3.5% больше */
        double rel = g_scenes[i].level == 0 ? 0.04 : 0.01;
        double tol = 4.5 * g_scenes[i].dev[k] * sqrt(2.0 / G_SEEDS);
        CHECK_NEAR(mean[k], g_scenes[i].mean[k], tol, rel, "%s: поле, величина %d: %g / %g (допуск %g)", name, k, mean[k], g_scenes[i].mean[k], tol);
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
    int ok = d3s_trace(d3s_scene_snapshot(g_rays[i].level >= 0 ? level : room), v, v + 3, &h);
    CHECK(ok == (v[6] > 0), "луч %d: попадание %d", i, ok);
    if (!ok) continue;
    CHECK_NEAR(h.t, v[6], 2e-5, 1e-5, "луч %d: t %g / %g", i, h.t, v[6]);
    if (g_rays[i].inside) continue;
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
  d3s_rng rng = {5};
  double err = 0, power = 0, moving = 0;
  int b, i, k, step = 0;
  CHECK(d3s_spat_init(&s, 48000, 1.5, 128), "память");
  for (b = 0; b < 150; b++) {
    float x[128], l[128] = {0}, r[128] = {0};
    if (step < COUNT(g_spat_steps) && g_spat_steps[step].at == b) {
      d3s_tap t[3];
      for (k = 0; k < 3; k++) {
        const double *g = g_spat_steps[step].taps[k];
        t[k].id = k;
        t[k].delay[0] = (float)g[0]; t[k].delay[1] = (float)g[1];
        for (i = 0; i < 6; i++) t[k].gain[i / 3][i % 3] = (float)g[2 + i];
        t[k].notch_hz = (float)g[8]; t[k].notch_db = (float)g[9];
      }
      d3s_spat_set_taps(&s, t, 3);
      step++;
    }
    for (i = 0; i < 128; i++) x[i] = (float)(d3s_rand(&rng) * 2 - 1);
    d3s_spat_process(&s, x, l, r, 128);
    for (i = 0; i < 2; i++) {
      int at = i ? (b * 31 + 64) % 128 : b % 128;
      double dl = l[at] - g_spat[(b * 2 + i) * 2], dr = r[at] - g_spat[(b * 2 + i) * 2 + 1];
      if (b < 60) err += dl * dl + dr * dr;
      else moving += dl * dl + dr * dr;
      power += l[at] * l[at] + r[at] * r[at];
    }
  }
  /* пока задержки стоят, порядок «фильтр — задержка» неважен; в движении
     разница есть, но она на уровне сдвига частоты раздела */
  CHECK(sqrt(err / power) < 1e-4, "спатиализатор, покой: %g", sqrt(err / power));
  CHECK(sqrt(moving / power) < 0.01, "спатиализатор, движение: %g", sqrt(moving / power));
  printf("  спатиализатор против JS: покой %.1f дБ, движение %.1f дБ\n", 10 * log10(err / power + 1e-30), 10 * log10(moving / power + 1e-30));
  d3s_spat_free(&s);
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

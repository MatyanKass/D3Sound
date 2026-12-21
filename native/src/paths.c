/*
 * Прямой звук, преграды и зеркальные отражения — по октавным полосам.
 * Порт src/audio/physics.js и src/audio/occlusion.js.
 */
#include "acoustics.h"

#define LN10_20 0.11512925464970229      /* ln(10) / 20 */
#define DETOUR_MARGIN 0.12
#define MAX_DIFFRACTION_DB 25
#define MAX_BLOCKERS 32
#define MAX_DETOURS 4
#define MAX_AROUND 6

/* Тень головы для дальнего уха и ослабление звука строго сзади, дБ. */
const float d3s_shadow_db[D3S_BANDS] = {1.5f, 3, 6, 9, 13, 17, 19};
static const double rear_db[D3S_BANDS] = {0, 0.5, 1.5, 3, 5, 7, 8};

static double amp(double db) { return exp(db * LN10_20); }

static double distance(const double a[3], const double b[3]) {
  double d[3];
  return d3s_segment(a, b, d);
}

double d3s_maekawa(double delta, double hz, double c) {
  double x;
  if (delta <= 0) return 0;
  x = sqrt(2 * D3S_PI * 2 * delta * hz / c);
  return d3s_clamp(5 + 20 * log10(x / tanh(x)), 0, MAX_DIFFRACTION_DB);
}

/* ---------------- обходные пути ---------------- */

typedef struct { double delta; double loss[D3S_BANDS]; } around_path;
typedef struct { around_path p[MAX_AROUND]; int n; } around_list;

static int around_wants(const around_list *l, double delta) {
  return delta > 0 && (l->n < MAX_AROUND || delta < l->p[l->n - 1].delta);
}

static void around_add(around_list *l, double delta, const double loss[D3S_BANDS]) {
  int i = l->n < MAX_AROUND ? l->n++ : MAX_AROUND - 1, b;
  for (; i > 0 && l->p[i - 1].delta > delta; i--) l->p[i] = l->p[i - 1];
  l->p[i].delta = delta;
  for (b = 0; b < D3S_BANDS; b++) l->p[i].loss[b] = loss[b];
}

/* Точки обхода предмета: углы и середины рёбер с отступом. */
static int bypass_points(const d3s_solid *s, double pts[20][3]) {
  int x, y, z, k, n = 0;
  if (s->shape == D3S_SHAPE_SPHERE) {
    for (k = 0; k < 6; k++) {
      memcpy(pts[k], s->center, sizeof pts[k]);
      pts[k][k / 2] += (k & 1 ? -1 : 1) * (s->radius + DETOUR_MARGIN);
    }
    return 6;
  }
  for (x = -1; x <= 1; x++) for (y = -1; y <= 1; y++) for (z = -1; z <= 1; z++) {
    double l[3];
    if ((x == 0) + (y == 0) + (z == 0) > 1) continue;    /* центр и середины граней не нужны */
    l[0] = x * (s->half[0] + DETOUR_MARGIN);
    l[1] = y * (s->half[1] + DETOUR_MARGIN);
    l[2] = z * (s->half[2] + DETOUR_MARGIN);
    for (k = 0; k < 3; k++) {
      pts[n][k] = s->center[k] + s->rot[k * 3] * l[0] + s->rot[k * 3 + 1] * l[1] + s->rot[k * 3 + 2] * l[2];
    }
    n++;
  }
  return n;
}

static void find_detours(const d3s_snapshot *s, const double S[3], const double L[3],
                         const int *list, int count, double direct, around_list *out) {
  double best[MAX_DETOURS], pts[20][3], one[D3S_BANDS];
  int i, j, k, n = 0;
  for (i = 0; i < count; i++) {
    int np = bypass_points(&s->solids[list[i]], pts);
    for (j = 0; j < np; j++) {
      double d = distance(S, pts[j]) + distance(pts[j], L) - direct;
      if (d <= 0 || (n == MAX_DETOURS && d >= best[n - 1])) continue;
      /* сам огибаемый предмет — не преграда: точка лежит у его грани */
      if (d3s_occluded(s, S, pts[j], list[i]) || d3s_occluded(s, pts[j], L, list[i])) continue;
      k = n < MAX_DETOURS ? n++ : MAX_DETOURS - 1;
      for (; k > 0 && best[k - 1] > d; k--) best[k] = best[k - 1];
      best[k] = d;
    }
  }
  for (i = 0; i < D3S_BANDS; i++) one[i] = 1;
  for (i = 0; i < n; i++) around_add(out, best[i], one);
}

/*
 * Пути через проёмы. Стена такой путь закрывает, а предмет в проёме (створка)
 * только ослабляет: звук идёт сквозь него с потерей на звукоизоляцию.
 */
static void portal_paths(const d3s_snapshot *s, const double S[3], const double L[3],
                         double direct, around_list *out) {
  static const double at[7][2] = {{0, 0}, {-0.9, 0}, {0.9, 0}, {0, 0.9}, {0, -0.9}, {-0.9, 0.9}, {0.9, 0.9}};
  int i, j, k, b;
  for (i = 0; i < s->opening_count; i++) {
    const d3s_opening *p = &s->openings[i];
    for (j = 0; j < 7; j++) {
      double q[3], loss[D3S_BANDS], d;
      int objs[MAX_BLOCKERS * 2], n, m;
      for (k = 0; k < 3; k++) q[k] = p->center[k] + p->u[k] * at[j][0] + p->v[k] * at[j][1];
      d = distance(S, q) + distance(q, L) - direct;
      if (!around_wants(out, d)) continue;
      if (d3s_mesh_blocks(s, S, q) || d3s_mesh_blocks(s, q, L)) continue;
      n = d3s_blocking_solids(s, S, q, objs, MAX_BLOCKERS);
      m = n + d3s_blocking_solids(s, q, L, objs + n, MAX_BLOCKERS);
      for (b = 0; b < D3S_BANDS; b++) loss[b] = 1;
      for (k = 0; k < m; k++) {
        const float *through = s->surfaces[s->solids[objs[k]].surf].through;
        int seen = 0, t;
        for (t = 0; t < k && t < n; t++) seen |= objs[t] == objs[k];
        if (!seen) for (b = 0; b < D3S_BANDS; b++) loss[b] *= through[b];
      }
      around_add(out, d, loss);
    }
  }
}

void d3s_direct_occlusion(const d3s_snapshot *s, const double S[3], const double L[3],
                          double c, d3s_occlusion *out) {
  int solids[MAX_BLOCKERS], walls[MAX_BLOCKERS], n, m, i, b;
  double through[D3S_BANDS], direct;
  around_list around;
  memset(out, 0, sizeof *out);
  for (b = 0; b < D3S_BANDS; b++) out->gain[b] = through[b] = 1;
  n = d3s_blocking_solids(s, S, L, solids, MAX_BLOCKERS);
  m = d3s_blocking_surfaces(s, S, L, walls, MAX_BLOCKERS);
  if (!n && !m) return;

  for (i = 0; i < n; i++) for (b = 0; b < D3S_BANDS; b++) through[b] *= s->surfaces[s->solids[solids[i]].surf].through[b];
  for (i = 0; i < m; i++) for (b = 0; b < D3S_BANDS; b++) through[b] *= s->surfaces[walls[i]].through[b];

  direct = distance(S, L);
  around.n = 0;
  find_detours(s, S, L, solids, n, direct, &around);
  if (m) portal_paths(s, S, L, direct, &around);

  for (b = 0; b < D3S_BANDS; b++) {
    double e = through[b] * through[b];
    for (i = 0; i < around.n; i++) {
      double a = amp(-d3s_maekawa(around.p[i].delta, d3s_band_hz[b], c)) * around.p[i].loss[b];
      e += a * a;
    }
    out->gain[b] = D3S_MIN(1.0, sqrt(e));
    out->loss_db -= 20 * log10(D3S_MAX(1e-6, out->gain[b])) / D3S_BANDS;
  }
  out->extra_delay = around.n ? around.p[0].delta / c : 0;
  out->detours = around.n;
  out->blocked = 1;
}

/* ---------------- пути ---------------- */

static void path_init(d3s_path *p, int id, const d3s_air *air, const double from[3], const double L[3], double min_dist) {
  double d[3];
  int b;
  p->id = id;
  p->dist = D3S_MAX(1e-6, d3s_segment(L, from, d));
  p->delay = p->dist / air->c;
  memcpy(p->dir, d, sizeof d);
  for (b = 0; b < D3S_BANDS; b++) p->bands[b] = amp(-air->alpha_db[b] * p->dist) / D3S_MAX(min_dist, p->dist);
}

void d3s_direct_path(const d3s_snapshot *s, const d3s_air *air, const double S[3], const double L[3],
                     double min_dist, d3s_path *out, d3s_occlusion *occ) {
  int b;
  path_init(out, 0, air, S, L, min_dist);
  d3s_direct_occlusion(s, S, L, air->c, occ);
  out->delay += occ->extra_delay;
  for (b = 0; b < D3S_BANDS; b++) out->bands[b] *= occ->gain[b];
}

/* Упрощённое ослабление отражённого пути предметами. */
static void path_occlusion(const d3s_snapshot *s, const double a[3], const double b[3], double bands[D3S_BANDS]) {
  int list[MAX_BLOCKERS], n = d3s_blocking_solids(s, a, b, list, MAX_BLOCKERS), i, k;
  for (i = 0; i < n; i++) {
    const float *through = s->surfaces[s->solids[list[i]].surf].through;
    for (k = 0; k < D3S_BANDS; k++) {
      double bend = amp(-(10 + k * 2));
      bands[k] *= D3S_MIN(1.0, sqrt((double)through[k] * through[k] + bend * bend));
    }
  }
}

typedef struct { int axis; double value; int surf; } plane;

static int add_image(const d3s_snapshot *s, const d3s_air *air, const double S[3], const double L[3],
                     double min_dist, const double img[3], const plane *first, const plane *last,
                     int id, d3s_path *p) {
  double denom = L[last->axis] - img[last->axis], t, hit[3], sum = 0;
  int k, b;
  if (fabs(denom) < 1e-9) return 0;
  t = (last->value - img[last->axis]) / denom;
  if (t < 0 || t > 1) return 0;
  for (k = 0; k < 3; k++) hit[k] = img[k] + (L[k] - img[k]) * t;
  path_init(p, id, air, img, L, min_dist);
  for (b = 0; b < D3S_BANDS; b++) {
    p->bands[b] *= s->surfaces[last->surf].mirror[b];
    if (first) p->bands[b] *= s->surfaces[first->surf].mirror[b];
  }
  path_occlusion(s, S, hit, p->bands);
  path_occlusion(s, hit, L, p->bands);
  for (b = 0; b < D3S_BANDS; b++) sum += p->bands[b];
  return sum >= 1e-7;
}

int d3s_image_paths(const d3s_snapshot *s, const d3s_air *air, const double S[3], const double L[3],
                    double min_dist, int order, d3s_path *out) {
  plane pl[6];
  double img[3], img2[3];
  int i, j, n = 0, id = 7;
  if (!s->has_room || order < 1) return 0;
  pl[0].axis = pl[1].axis = 0; pl[2].axis = pl[3].axis = 2; pl[4].axis = pl[5].axis = 1;
  pl[0].value = -s->hx; pl[1].value = s->hx; pl[2].value = -s->hz; pl[3].value = s->hz;
  pl[4].value = 0; pl[5].value = s->h;
  for (i = 0; i < 4; i++) pl[i].surf = s->walls;
  pl[4].surf = s->floor; pl[5].surf = s->ceiling;

  /* номер пути закреплён за парой стен: при пропаже одного отражения
     остальные не перескакивают на чужие задержки */
  for (i = 0; i < 6; i++) {
    memcpy(img, S, sizeof img);
    img[pl[i].axis] = 2 * pl[i].value - S[pl[i].axis];
    n += add_image(s, air, S, L, min_dist, img, NULL, &pl[i], 1 + i, &out[n]);
    if (order < 2) continue;
    for (j = 0; j < 6; j++) {
      if (pl[j].axis == pl[i].axis) continue;
      memcpy(img2, img, sizeof img2);
      img2[pl[j].axis] = 2 * pl[j].value - img[pl[j].axis];
      n += add_image(s, air, S, L, min_dist, img2, &pl[i], &pl[j], id++, &out[n]);
    }
  }
  return n;
}

/* ---------------- голова ---------------- */

void d3s_head_orient(d3s_head *h, const double forward[3], const double up[3]) {
  const double zero[3] = {0, 0, 0};
  double f[3], u[3], r[3], *m = h->basis;
  int k;
  if (!(d3s_segment(zero, forward, f) > 1e-9)) { f[0] = f[1] = 0; f[2] = -1; }
  r[0] = f[1] * up[2] - f[2] * up[1];
  r[1] = f[2] * up[0] - f[0] * up[2];
  r[2] = f[0] * up[1] - f[1] * up[0];
  if (!(d3s_segment(zero, r, r) > 1e-9)) {
    /* up вдоль взгляда: берём любую поперечную ось */
    double a[3] = {0, 0, 0};
    a[fabs(f[1]) < 0.9 ? 1 : 0] = 1;
    r[0] = f[1] * a[2] - f[2] * a[1];
    r[1] = f[2] * a[0] - f[0] * a[2];
    r[2] = f[0] * a[1] - f[1] * a[0];
    d3s_segment(zero, r, r);
  }
  u[0] = r[1] * f[2] - r[2] * f[1];
  u[1] = r[2] * f[0] - r[0] * f[2];
  u[2] = r[0] * f[1] - r[1] * f[0];
  for (k = 0; k < 3; k++) { m[k] = r[k]; m[3 + k] = u[k]; m[6 + k] = -f[k]; }
}

/*
 * ITD сферической головы по Вудворту. Угол считается от срединной плоскости:
 * источник строго сзади даёт ноль, как и строго спереди.
 */
double d3s_woodworth(double x, double y, double z, double radius, double c) {
  double theta = atan2(fabs(x), fabs(z));
  double itd = radius / c * (theta + sin(theta)) * sqrt(D3S_MAX(0.0, 1 - y * y));
  return x < 0 ? -itd : itd;
}

int d3s_binaural_tap(const d3s_path *p, const d3s_head *h, double c, d3s_tap *t) {
  static const int group[D3S_BANDS] = {0, 0, 1, 1, 1, 2, 2};
  static const double weight[3] = {1.0 / 2, 1.0 / 3, 1.0 / 2};
  const double *m = h->basis, *v = p->dir;
  double x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2];
  double y = d3s_clamp(m[3] * v[0] + m[4] * v[1] + m[5] * v[2], -1, 1);
  double z = m[6] * v[0] + m[7] * v[1] + m[8] * v[2];
  double rear = D3S_MAX(0.0, z), peak = 0, itd, base = p->delay + h->radius / c;
  double g[2][3] = {{0, 0, 0}, {0, 0, 0}};
  int b, e;
  for (b = 0; b < D3S_BANDS; b++) peak = D3S_MAX(peak, p->bands[b]);
  if (peak < 1e-6) return 0;
  itd = d3s_woodworth(x, y, z, h->radius, c);
  for (b = 0; b < D3S_BANDS; b++) {
    double a = p->bands[b] * amp(-rear_db[b] * rear) * weight[group[b]];
    g[0][group[b]] += a * amp(-d3s_shadow_db[b] * (1 + x) / 2);
    g[1][group[b]] += a * amp(-d3s_shadow_db[b] * (1 - x) / 2);
  }
  t->id = p->id;
  t->delay[0] = (float)(base + itd / 2);
  t->delay[1] = (float)(base - itd / 2);
  for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) t->gain[e][b] = (float)g[e][b];
  /* вырез ушной раковины — только для прямого звука */
  t->notch_hz = p->id ? 0 : (float)d3s_clamp(7600 + 3600 * y, 4500, 12000);
  t->notch_db = p->id ? 0 : (float)(-9 - 4 * sqrt(1 - y * y));
  return 1;
}

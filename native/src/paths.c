/*
 * Прямой звук, преграды и зеркальные отражения — по октавным полосам.
 * Начиналось как порт src/audio/physics.js и src/audio/occlusion.js.
 */
#include "acoustics.h"

#define LN10_20 0.11512925464970229      /* ln(10) / 20 */
#define MAX_DIFFRACTION_DB 25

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

/* ---------------- обход преград ---------------- */

/*
 * Поиск точки сгиба. Вокруг отрезка S–L раскрыт веер полуплоскостей; в каждой
 * из S и из L пущены лучи под разными углами и измерено, докуда они свободны.
 * Любая пара лучей пересекается в известной точке: если она видна с обеих
 * сторон — это обход. Лучей немного, а проверенных точек — их произведение,
 * и геометрия годится любая: ящики, сетки, стены из многих кусков.
 */
#define FANS 8
#define ANGLES 9
#define REACH 60.0               /* м сверх прямого пути: дальше не ищем */

typedef struct {
  const d3s_snapshot *s;
  const d3s_ignore *g;
  const double *end[2];          /* S и L */
  double along[2][3], side[3];   /* от конца к другому концу; вбок, вдоль полуплоскости */
  double length;
} fan;

typedef struct { double delta, p[3]; } bend_point;

static double free_length(const fan *f, int end, double angle) {
  const double c = cos(angle), s = sin(angle);
  double d[3];
  d3s_hit h;
  int k;
  for (k = 0; k < 3; k++) d[k] = f->along[end][k] * c + f->side[k] * s;
  return d3s_trace(f->s, f->g, f->end[end], d, &h) ? h.t - 1e-3 : 1e9;
}

/* Удлинение пути через пересечение лучей или INFINITY, если точка не видна. */
static double corner(const fan *f, double a, double b, double free_a, double free_b) {
  const double sum = sin(a + b);
  double la, lb;
  if (a + b >= D3S_PI - 0.02) return INFINITY;
  la = f->length * sin(b) / sum;
  lb = f->length * sin(a) / sum;
  return la < free_a && lb < free_b && la + lb < f->length + REACH ? la + lb - f->length : INFINITY;
}

static int search_fan(const fan *f, bend_point *out) {
  static const double deg[ANGLES] = {2.5, 6, 11, 18, 28, 41, 57, 76, 100};
  double angle[ANGLES], len[2][ANGLES], best = INFINITY, a, b, fa, fb, lo[2];
  int i, j, e, bi = 0, bj = 0, step;
  for (i = 0; i < ANGLES; i++) {
    angle[i] = deg[i] * D3S_PI / 180;
    for (e = 0; e < 2; e++) len[e][i] = free_length(f, e, angle[i]);
  }
  for (i = 0; i < ANGLES; i++) for (j = 0; j < ANGLES; j++) {
    double d = corner(f, angle[i], angle[j], len[0][i], len[1][j]);
    if (d < best) { best = d; bi = i; bj = j; }
  }
  if (!(best < INFINITY)) return 0;
  a = angle[bi]; b = angle[bj];
  fa = len[0][bi]; fb = len[1][bj];
  lo[0] = bi ? angle[bi - 1] : 0;
  lo[1] = bj ? angle[bj - 1] : 0;
  /* прижать точку к кромке: делим пополам то один угол, то другой */
  for (step = 0; step < 10; step++) {
    double m, l, d;
    e = step & 1;
    m = ((e ? b : a) + lo[e]) / 2;
    l = free_length(f, e, m);
    d = e ? corner(f, a, m, fa, l) : corner(f, m, b, l, fb);
    if (d < best) {
      best = d;
      if (e) { b = m; fb = l; } else { a = m; fa = l; }
    } else lo[e] = m;
  }
  {
    const double r = f->length * sin(b) / sin(a + b);
    int k;
    for (k = 0; k < 3; k++) out->p[k] = f->end[0][k] + r * (f->along[0][k] * cos(a) + f->side[k] * sin(a));
  }
  out->delta = best;
  return 1;
}

/* Полуплоскость номер at; дробный номер — между соседними. */
static void turn_fan(fan *f, const double u[3], const double v[3], double at) {
  const double a = at * 2 * D3S_PI / FANS, c = cos(a), s = sin(a);
  int k;
  for (k = 0; k < 3; k++) f->side[k] = u[k] * c + v[k] * s;
}

static double bend_delta(const double S[3], const double p[3], const double L[3]) {
  return D3S_MAX(0.0, distance(S, p) + distance(p, L) - distance(S, L));
}

/*
 * Лучшая точка проёма. Стена такой путь закрывает, а предмет в проёме (створка)
 * только ослабляет: звук идёт сквозь него с потерей на звукоизоляцию.
 */
static int search_opening(const d3s_snapshot *s, const d3s_ignore *g, const d3s_opening *o,
                          const double S[3], const double L[3], d3s_bend *out) {
  static const double at[7][2] = {{0, 0}, {-0.9, 0}, {0.9, 0}, {0, 0.9}, {0, -0.9}, {-0.9, 0.9}, {0.9, 0.9}};
  double best = INFINITY;
  int j, k, b;
  for (j = 0; j < 7; j++) {
    int surf[D3S_MAX_WALLS * 2], n;
    double q[3], d, cost, loss[D3S_BANDS];
    for (k = 0; k < 3; k++) q[k] = o->center[k] + o->u[k] * at[j][0] + o->v[k] * at[j][1];
    d = bend_delta(S, q, L);
    if (d > REACH || d3s_walls_block(s, S, q) || d3s_walls_block(s, q, L)) continue;
    /* створка стоит в самом проёме, и точка сгиба лежит внутри неё */
    n = d3s_solid_surfaces(s, g, S, q, surf, D3S_MAX_WALLS);
    k = d3s_solid_surfaces(s, g, q, L, surf + n, D3S_MAX_WALLS);
    if (n && k && surf[n - 1] == surf[n]) k--;
    n += k;
    for (b = 0; b < D3S_BANDS; b++) loss[b] = 1;
    for (k = 0; k < n; k++) for (b = 0; b < D3S_BANDS; b++) loss[b] *= s->surfaces[surf[k]].through[b];
    cost = (d + 0.05) / D3S_MAX(1e-12, loss[2] * loss[2]);
    if (cost >= best) continue;
    best = cost;
    memcpy(out->p, q, sizeof q);
    memcpy(out->loss, loss, sizeof loss);
  }
  return best < INFINITY;
}

/* Два пути с одной стороны — это одна и та же кромка, второй раз не считаем. */
static int add_bend(d3s_bend *list, int n, const d3s_bend *b, const double S[3], const double L[3]) {
  double u[3], v[3], worst = -1, cost;
  int i, k, at = -1;
  d3s_segment(L, b->p, u);
  cost = (bend_delta(S, b->p, L) + 0.05) / D3S_MAX(1e-12, b->loss[2] * b->loss[2]);
  for (i = 0; i < n; i++) {
    double c = (bend_delta(S, list[i].p, L) + 0.05) / D3S_MAX(1e-12, list[i].loss[2] * list[i].loss[2]), dot = 0;
    d3s_segment(L, list[i].p, v);
    for (k = 0; k < 3; k++) dot += u[k] * v[k];
    if (dot > 0.94) { if (cost < c) list[i] = *b; return n; }   /* ближе 20° */
    if (c > worst) { worst = c; at = i; }
  }
  if (n < D3S_MAX_BENDS) { list[n] = *b; return n + 1; }
  if (cost < worst) list[at] = *b;
  return n;
}

int d3s_find_bends(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3], d3s_bend out[D3S_MAX_BENDS]) {
  bend_point p[FANS], best;
  double up[3] = {0, 1, 0}, u[3], v[3], dot;
  const double zero[3] = {0, 0, 0};
  fan f;
  int i, k, b, n = 0;
  f.s = s;
  f.g = g;
  f.end[0] = S;
  f.end[1] = L;
  f.length = d3s_segment(S, L, f.along[0]);
  if (f.length < 1e-3) return 0;
  for (k = 0; k < 3; k++) f.along[1][k] = -f.along[0][k];
  if (fabs(f.along[0][1]) > 0.99) { up[0] = 1; up[1] = 0; }
  dot = up[0] * f.along[0][0] + up[1] * f.along[0][1];
  for (k = 0; k < 3; k++) u[k] = up[k] - f.along[0][k] * dot;
  d3s_segment(zero, u, u);
  for (k = 0; k < 3; k++) v[k] = f.along[0][(k + 1) % 3] * u[(k + 2) % 3] - f.along[0][(k + 2) % 3] * u[(k + 1) % 3];

  for (i = 0; i < FANS; i++) {
    turn_fan(&f, u, v, i);
    if (!search_fan(&f, &p[i])) p[i].delta = INFINITY;
  }
  /* одна кромка видна в нескольких полуплоскостях; берётся только ближайшая к ней */
  for (i = 0; i < FANS; i++) {
    d3s_bend q;
    int side;
    if (!(p[i].delta < INFINITY) || p[i].delta > p[(i + FANS - 1) % FANS].delta || p[i].delta >= p[(i + 1) % FANS].delta) continue;
    best = p[i];
    for (side = -1; side <= 1 && best.delta > 0.01; side += 2) {   /* кромка между полуплоскостями */
      bend_point r;
      turn_fan(&f, u, v, i + side * 0.5);
      if (search_fan(&f, &r) && r.delta < best.delta) best = r;
    }
    memcpy(q.p, best.p, sizeof q.p);
    for (b = 0; b < D3S_BANDS; b++) q.loss[b] = 1;
    n = add_bend(out, n, &q, S, L);
  }
  for (i = 0; i < s->opening_count; i++) {
    d3s_bend q;
    if (search_opening(s, g, &s->openings[i], S, L, &q)) n = add_bend(out, n, &q, S, L);
  }
  return n;
}

int d3s_is_blocked(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3]) {
  return d3s_occluded(s, g, S, L);
}

void d3s_occlude(const d3s_snapshot *s, const d3s_ignore *g, const d3s_air *air, const double S[3], const double L[3],
                 double min_dist, const d3s_bend *bends, int count, d3s_occlusion *out) {
  int surf[D3S_MAX_WALLS * 2], n, i, b, k;
  const double direct = distance(S, L);
  double total = 0, loudest = 0;
  memset(out, 0, sizeof *out);
  for (b = 0; b < D3S_BANDS; b++) out->through[b] = 1;
  n = d3s_solid_surfaces(s, g, S, L, surf, D3S_MAX_WALLS);
  n += d3s_wall_surfaces(s, S, L, surf + n, D3S_MAX_WALLS);
  if (!n) return;
  out->blocked = 1;
  out->detours = count;
  for (i = 0; i < n; i++) for (b = 0; b < D3S_BANDS; b++) out->through[b] *= s->surfaces[surf[i]].through[b];

  for (i = 0; i < count; i++) {
    const double a = distance(S, bends[i].p), z = distance(bends[i].p, L), delta = D3S_MAX(0.0, a + z - direct);
    /* Маекава отвечает за кромку, а лишние метры — это ещё и расхождение, и воздух */
    const double spread = D3S_MAX(min_dist, direct) / D3S_MAX(min_dist, direct + delta);
    double power = 0, u[3];
    for (b = 0; b < D3S_BANDS; b++) {
      const double e = spread * bends[i].loss[b] * amp(-air->alpha_db[b] * delta)
                     * amp(delta > 0 ? -d3s_maekawa(delta, d3s_band_hz[b], air->c) : -5);
      out->around[b] += e * e;
      power += e * e;
    }
    d3s_segment(L, bends[i].p, u);
    for (k = 0; k < 3; k++) out->around_dir[k] += u[k] * power;
    total += power;
    if (power > loudest) {
      loudest = power;
      out->around_dist = direct + delta;
      d3s_segment(S, bends[i].p, out->emit);
    }
  }
  for (b = 0; b < D3S_BANDS; b++) {
    const double t = out->through[b] * out->through[b];
    out->around[b] = sqrt(D3S_MIN(out->around[b], D3S_MAX(0.0, 1 - t)));   /* громче открытого звука не бывает */
    out->loss_db -= 10 * log10(D3S_MAX(1e-12, t + out->around[b] * out->around[b])) / D3S_BANDS;
  }
  if (total > 0) for (k = 0; k < 3; k++) out->around_dir[k] /= total;
}

/* ---------------- пути ---------------- */

static void path_init(d3s_path *p, int id, const d3s_air *air, double dist, const double dir[3], double min_dist) {
  int b;
  p->id = id;
  p->dist = D3S_MAX(1e-6, dist);
  p->delay = p->dist / air->c;
  memcpy(p->dir, dir, sizeof p->dir);
  for (b = 0; b < D3S_BANDS; b++) p->bands[b] = amp(-air->alpha_db[b] * p->dist) / D3S_MAX(min_dist, p->dist);
}

int d3s_direct_paths(const d3s_air *air, const double S[3], const double L[3], double min_dist, const d3s_occlusion *occ, d3s_path out[2]) {
  double d[3], dist = d3s_segment(L, S, d);
  int b, k;
  path_init(&out[0], D3S_TAP_DIRECT, air, dist, d, min_dist);
  for (k = 0; k < 3; k++) out[0].emit[k] = -d[k];
  if (occ->around_dist <= 0) {
    for (b = 0; b < D3S_BANDS; b++) out[0].bands[b] *= occ->through[b];
    return 1;
  }
  out[1] = out[0];
  out[1].id = D3S_TAP_AROUND;
  out[1].dist = occ->around_dist;
  out[1].delay = occ->around_dist / air->c;
  memcpy(out[1].dir, occ->around_dir, sizeof out[1].dir);
  memcpy(out[1].emit, occ->emit, sizeof out[1].emit);
  for (b = 0; b < D3S_BANDS; b++) {
    out[0].bands[b] *= occ->through[b];
    out[1].bands[b] *= occ->around[b];
  }
  return 2;
}

/* Упрощённое ослабление отражённого пути предметами. */
static void path_occlusion(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3], double bands[D3S_BANDS]) {
  int surf[D3S_MAX_WALLS], n = d3s_solid_surfaces(s, g, a, b, surf, D3S_MAX_WALLS), i, k;
  for (i = 0; i < n; i++) {
    const float *through = s->surfaces[surf[i]].through;
    for (k = 0; k < D3S_BANDS; k++) {
      double bend = amp(-(10 + k * 2));
      bands[k] *= D3S_MIN(1.0, sqrt((double)through[k] * through[k] + bend * bend));
    }
  }
}

/*
 * Образы источника в комнате-коробке стоят решёткой. По каждой оси образ n
 * получается из |n| отражений: чётный — сдвиг на n размеров комнаты, нечётный —
 * ещё и зеркало. В пустой коробке виден каждый образ, поэтому перебирать пары
 * стен и проверять точки попадания незачем: 6 образов с одним отражением и
 * 18 с двумя, без повторов.
 */
static const signed char lattice[D3S_IMAGES][3] = {
  {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1},
  {-2, 0, 0}, {2, 0, 0}, {0, -2, 0}, {0, 2, 0}, {0, 0, -2}, {0, 0, 2},
  {-1, -1, 0}, {-1, 1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 0, -1}, {-1, 0, 1},
  {1, 0, -1}, {1, 0, 1}, {0, -1, -1}, {0, -1, 1}, {0, 1, -1}, {0, 1, 1}};

int d3s_image_paths(const d3s_snapshot *s, const d3s_ignore *g, const d3s_air *air, const double S[3], const double L[3],
                    double min_dist, int order, d3s_path *out) {
  const double low[3] = {-s->hx, 0, -s->hz}, size[3] = {s->hx * 2, s->h, s->hz * 2};
  const int near_wall[3] = {s->walls, s->floor, s->walls}, far_wall[3] = {s->walls, s->ceiling, s->walls};
  const int count = order < 1 ? 0 : order < 2 ? 6 : D3S_IMAGES;
  int i, k, b, n = 0;
  if (!s->has_room) return 0;
  for (k = 0; k < 3; k++) if (S[k] < low[k] || S[k] > low[k] + size[k] || L[k] < low[k] || L[k] > low[k] + size[k]) return 0;

  for (i = 0; i < count; i++) {
    d3s_path *p = &out[n];
    double img[3], d[3], cross[2], at[4][3], gain[D3S_BANDS], sum = 0, dist;
    int hits = 0, m;
    for (b = 0; b < D3S_BANDS; b++) gain[b] = 1;
    for (k = 0; k < 3; k++) {
      const int c = lattice[i][k], turns = abs(c);
      const double u = S[k] - low[k];
      img[k] = low[k] + c * size[k] + (turns & 1 ? size[k] - u : u);
      for (m = 0; m < turns; m++) {
        /* m-я пройденная плоскость, если идти от слушателя к образу */
        const double wall = low[k] + (c > 0 ? (m + 1) * size[k] : -m * size[k]);
        const int far = (c > 0) == !(m & 1);
        const float *mirror = s->surfaces[far ? far_wall[k] : near_wall[k]].mirror;
        for (b = 0; b < D3S_BANDS; b++) gain[b] *= mirror[b];
        cross[hits++] = (wall - L[k]) / (img[k] - L[k]);
      }
    }
    dist = d3s_segment(L, img, d);
    path_init(p, D3S_TAP_IMAGE + i, air, dist, d, min_dist);
    for (k = 0; k < 3; k++) p->emit[k] = lattice[i][k] & 1 ? d[k] : -d[k];
    for (b = 0; b < D3S_BANDS; b++) p->bands[b] *= gain[b];

    if (s->solid_count) {
      /* свернуть прямую обратно в комнату: точки отражения от слушателя к источнику */
      if (hits == 2 && cross[0] > cross[1]) { double t = cross[0]; cross[0] = cross[1]; cross[1] = t; }
      memcpy(at[0], L, sizeof at[0]);
      memcpy(at[hits + 1], S, sizeof at[0]);
      for (m = 0; m < hits; m++) for (k = 0; k < 3; k++) {
        double u = (L[k] + (img[k] - L[k]) * cross[m] - low[k]) / size[k], cell = floor(u);
        u -= cell;
        at[m + 1][k] = low[k] + size[k] * (fmod(fabs(cell), 2) > 0.5 ? 1 - u : u);
      }
      for (m = 0; m <= hits; m++) path_occlusion(s, g, at[m], at[m + 1], p->bands);
    }
    for (b = 0; b < D3S_BANDS; b++) sum += p->bands[b];
    n += sum >= 1e-7;
  }
  return n;
}

/* ---------------- направленность ---------------- */

/* Низ огибает сам источник и уходит во все стороны, верх идёт пучком. */
static const double beam_weight[D3S_BANDS] = {0.15, 0.3, 0.5, 0.7, 0.85, 0.95, 1};
#define BEAM_FLOOR 0.03

void d3s_directivity(d3s_directivity_kind kind, const double forward[3], const double emit[3], double out[D3S_BANDS]) {
  double cosine = 0, card, p;
  int b, k;
  for (b = 0; b < D3S_BANDS; b++) out[b] = 1;
  if (kind == D3S_OMNI) return;
  for (k = 0; k < 3; k++) cosine += forward[k] * emit[k];
  card = 0.5 * (1 + d3s_clamp(cosine, -1, 1));
  p = D3S_MAX(BEAM_FLOOR, kind == D3S_BEAM ? card * card * card * card : card);
  for (b = 0; b < D3S_BANDS; b++) out[b] = 1 - beam_weight[b] + beam_weight[b] * p;
}

/* Корень из средней по сфере мощности на 1 кГц; карта cos → card равномерна. */
double d3s_directivity_field(d3s_directivity_kind kind) {
  return kind == D3S_CARDIOID ? 0.681 : kind == D3S_BEAM ? 0.478 : 1;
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
 * ITD сферической головы по Вудворту. Угол отсчитан от срединной плоскости,
 * то есть зависит только от косинуса к оси ушей: на одном «конусе неясности»
 * сдвиг одинаков, на какой бы высоте ни был источник.
 */
double d3s_woodworth(double x, double radius, double c) {
  double s = D3S_MIN(1.0, fabs(x)), itd = radius / c * (asin(s) + s);
  return x < 0 ? -itd : itd;
}

/* Семь полос пути → три полосы линии задержки. */
static const int group[D3S_BANDS] = {0, 0, 1, 1, 1, 2, 2};
static const double weight[3] = {1.0 / 2, 1.0 / 3, 1.0 / 2};

double d3s_head_shadow(int band, double toward, double back) {
  return amp(-rear_db[band] * D3S_MAX(0.0, back)) * amp(-d3s_shadow_db[band] * (1 - toward) / 2);
}

/* Внутри головы направление слабеет к центру: иначе звук, который игра держит
   «в слушателе», от дрожи в миллиметр прыгал бы между ушами. */
static double inner(const d3s_path *p, const d3s_head *h) {
  return p->id == D3S_TAP_DIRECT ? D3S_MIN(1.0, p->dist / h->radius) : 1;
}

int d3s_measured_tap(const d3s_path *p, const d3s_head *h, double c, const d3s_hrtf *head, d3s_head_pick *pick, d3s_tap *t) {
  const double *m = h->basis, *v = p->dir;
  const double near = inner(p, h);
  double local[3], peak = 0, l;
  int b, e, k;
  memset(t->gain, 0, sizeof t->gain);
  for (b = 0; b < D3S_BANDS; b++) peak = D3S_MAX(peak, p->bands[b]);
  if (peak < 1e-6) return 0;
  for (k = 0; k < 3; k++) local[k] = near * (m[3 * k] * v[0] + m[3 * k + 1] * v[1] + m[3 * k + 2] * v[2]);
  /* звук в голове или обход сразу с разных сторон: чем меньше направления, тем ближе к «прямо» */
  l = sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
  local[2] -= D3S_MAX(0.0, 1 - l);
  l = sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
  if (l < 1e-6) { local[2] = -1; l = 1; }
  for (k = 0; k < 3; k++) local[k] /= l;
  d3s_hrtf_pick(head, local, pick);
  for (b = 0; b < D3S_BANDS; b++) for (e = 0; e < 2; e++) t->gain[e][group[b]] += (float)(p->bands[b] * weight[group[b]]);
  for (e = 0; e < 2; e++) t->delay[e] = (float)(p->delay + h->radius / c) + pick->delay[e];
  t->id = p->id;
  t->notch_hz = t->notch_db = 0;
  return 1;
}

int d3s_binaural_tap(const d3s_path *p, const d3s_head *h, double c, d3s_tap *t) {
  const double *m = h->basis;
  const double k = inner(p, h), *v = p->dir;
  double x = k * (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]);
  double y = d3s_clamp(k * (m[3] * v[0] + m[4] * v[1] + m[5] * v[2]), -1, 1);
  double z = k * (m[6] * v[0] + m[7] * v[1] + m[8] * v[2]);
  double rear = D3S_MAX(0.0, z), peak = 0, itd, base = p->delay + h->radius / c;
  double g[2][3] = {{0, 0, 0}, {0, 0, 0}};
  int b, e;
  for (b = 0; b < D3S_BANDS; b++) peak = D3S_MAX(peak, p->bands[b]);
  if (peak < 1e-6) return 0;
  itd = d3s_woodworth(x, h->radius, c);
  for (b = 0; b < D3S_BANDS; b++) {
    double a = p->bands[b] * amp(-rear_db[b] * rear) * weight[group[b]];
    g[0][group[b]] += a * amp(-d3s_shadow_db[b] * (1 + x) / 2);
    g[1][group[b]] += a * amp(-d3s_shadow_db[b] * (1 - x) / 2);
  }
  t->id = p->id;
  t->delay[0] = (float)(base + itd / 2);
  t->delay[1] = (float)(base - itd / 2);
  for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) t->gain[e][b] = (float)g[e][b];
  /* вырез ушной раковины — только там, где направление одно, без отражений */
  t->notch_hz = p->id >= D3S_TAP_IMAGE ? 0 : (float)d3s_clamp(7600 + 3600 * y, 4500, 12000);
  t->notch_db = p->id >= D3S_TAP_IMAGE ? 0 : (float)(-9 - 4 * sqrt(1 - y * y));
  return 1;
}

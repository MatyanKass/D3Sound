/* Треугольная сетка и BVH. Порт src/audio/mesh.js. */
#include "acoustics.h"

#define LEAF_SIZE 4
#define BINS 16
#define DEEP 32            /* глубже делим поровну: глубина не больше 32 + log2(n) */
#define STACK_SIZE 96

typedef struct {
  const float *bounds;
  int *order;
  d3s_node *nodes;
  int node_count;
} builder;

typedef struct { float lo[3], hi[3]; int n; } bin;

static void bin_clear(bin *b) {
  int k;
  for (k = 0; k < 3; k++) { b->lo[k] = INFINITY; b->hi[k] = -INFINITY; }
  b->n = 0;
}

static void bin_add(bin *b, const float *lo, const float *hi, int n) {
  int k;
  for (k = 0; k < 3; k++) {
    if (lo[k] < b->lo[k]) b->lo[k] = lo[k];
    if (hi[k] > b->hi[k]) b->hi[k] = hi[k];
  }
  b->n += n;
}

static float bin_cost(const bin *b) {
  const float x = b->hi[0] - b->lo[0], y = b->hi[1] - b->lo[1], z = b->hi[2] - b->lo[2];
  return b->n ? (x * y + y * z + z * x) * (float)b->n : 0;
}

/*
 * Разрез, при котором лучу в среднем меньше работы: цена половины — площадь её
 * ящика на число предметов. Центры раскладываются по 16 корзинам на каждой оси.
 */
static int split(builder *b, int from, int to) {
  float lo[3], hi[3], best = INFINITY;
  int axis = -1, at = 0, i, j, k;
  bin bins[3][BINS];
#define MIDDLE(i, k) (b->bounds[(size_t)(i) * 6 + (size_t)(k)] * 0.5f + b->bounds[(size_t)(i) * 6 + (size_t)(k) + 3] * 0.5f)
#define BIN(i, k) D3S_MIN(BINS - 1, (int)((MIDDLE(i, k) - lo[k]) * scale[k]))
  float scale[3];
  for (k = 0; k < 3; k++) { lo[k] = INFINITY; hi[k] = -INFINITY; }
  for (i = from; i < to; i++) for (k = 0; k < 3; k++) {
    const float m = MIDDLE(b->order[i], k);
    if (m < lo[k]) lo[k] = m;
    if (m > hi[k]) hi[k] = m;
  }
  for (k = 0; k < 3; k++) {
    scale[k] = hi[k] > lo[k] ? BINS / (hi[k] - lo[k]) : 0;
    if (!(scale[k] < 1e30f)) scale[k] = 0;
    for (j = 0; j < BINS; j++) bin_clear(&bins[k][j]);
  }
  for (i = from; i < to; i++) {
    const int o = b->order[i];
    const float *t = b->bounds + (size_t)o * 6;
    for (k = 0; k < 3; k++) if (scale[k] > 0) bin_add(&bins[k][BIN(o, k)], t, t + 3, 1);
  }
  for (k = 0; k < 3; k++) {
    float right[BINS];
    bin side;
    if (!(scale[k] > 0)) continue;
    bin_clear(&side);
    for (j = BINS - 1; j > 0; j--) {
      bin_add(&side, bins[k][j].lo, bins[k][j].hi, bins[k][j].n);
      right[j] = side.n ? bin_cost(&side) : INFINITY;
    }
    bin_clear(&side);
    for (j = 1; j < BINS; j++) {
      float cost;
      bin_add(&side, bins[k][j - 1].lo, bins[k][j - 1].hi, bins[k][j - 1].n);
      if (!side.n) continue;
      cost = bin_cost(&side) + right[j];
      if (cost < best) { best = cost; axis = k; at = j; }
    }
  }
  if (axis < 0) return from + (to - from) / 2;       /* все центры в одной точке */
  for (i = from, j = to - 1; i <= j;) {
    const int o = b->order[i];
    if (BIN(o, axis) < at) i++;
    else { b->order[i] = b->order[j]; b->order[j--] = o; }
  }
  return i;
#undef BIN
#undef MIDDLE
}

static int build_node(builder *b, int from, int to, int depth) {
  const int index = b->node_count++, n = to - from;
  int i, k, mid, right;
  d3s_node *node = &b->nodes[index];
  for (k = 0; k < 3; k++) { node->bmin[k] = INFINITY; node->bmax[k] = -INFINITY; }
  for (i = from; i < to; i++) {
    const float *t = b->bounds + (size_t)b->order[i] * 6;
    for (k = 0; k < 3; k++) {
      if (t[k] < node->bmin[k]) node->bmin[k] = t[k];
      if (t[k + 3] > node->bmax[k]) node->bmax[k] = t[k + 3];
    }
  }
  if (n <= LEAF_SIZE) { node->first = from; node->count = n; return index; }
  mid = depth < DEEP ? split(b, from, to) : from + n / 2;
  if (mid <= from || mid >= to) mid = from + n / 2;
  node->count = 0;
  build_node(b, from, mid, depth + 1);
  right = build_node(b, mid, to, depth + 1);
  b->nodes[index].first = right;
  return index;
}

int d3s_bvh_build(const float *bounds, int n, d3s_node *nodes, int *order) {
  builder b;
  int i;
  for (i = 0; i < n; i++) order[i] = i;
  b.bounds = bounds;
  b.order = order;
  b.nodes = nodes;
  b.node_count = 0;
  if (n > 0) build_node(&b, 0, n, 0);
  return b.node_count;
}

static void mesh_free(d3s_mesh *m) {
  if (!m) return;
  d3s_free(m->tris);
  d3s_free(m->normals);
  d3s_free(m->materials);
  d3s_free(m->nodes);
  d3s_free(m);
}

d3s_result d3s_mesh_build(const d3s_mesh_desc *d, int material_count, d3s_mesh **out) {
  const size_t stride = d->vertex_stride ? d->vertex_stride : 12;
  const uint32_t n = d->triangle_count;
  float *src = NULL, *bounds = NULL;
  int *order = NULL;
  d3s_mesh *m = NULL;
  d3s_result result = D3S_ERR_MEMORY;
  uint32_t i;
  int j, k;

  *out = NULL;
  if (!d->positions || !n || n > 0x10000000u || stride < 12) return D3S_ERR_ARGUMENT;
  if (!d->indices && (uint64_t)d->vertex_count < (uint64_t)n * 3) return D3S_ERR_ARGUMENT;

  src = (float *)d3s_alloc((size_t)n * 9 * sizeof(float));
  bounds = (float *)d3s_alloc((size_t)n * 6 * sizeof(float));
  order = (int *)d3s_alloc((size_t)n * sizeof(int));
  m = (d3s_mesh *)d3s_calloc(1, sizeof *m);
  if (!src || !bounds || !order || !m) goto done;
  m->tris = (float *)d3s_alloc((size_t)n * 9 * sizeof(float));
  m->normals = (float *)d3s_alloc((size_t)n * 3 * sizeof(float));
  m->materials = (int *)d3s_alloc((size_t)n * sizeof(int));
  m->nodes = (d3s_node *)d3s_alloc((size_t)n * 2 * sizeof(d3s_node));
  if (!m->tris || !m->normals || !m->materials || !m->nodes) goto done;

  result = D3S_ERR_ARGUMENT;
  for (i = 0; i < n; i++) {
    float *t = src + (size_t)i * 9;
    int mat = d->materials ? d->materials[i] : d->material;
    if (mat < 0 || mat >= material_count) goto done;
    for (j = 0; j < 3; j++) {
      uint32_t v = d->indices ? d->indices[(size_t)i * 3 + j] : i * 3 + (uint32_t)j;
      if (v >= d->vertex_count) goto done;
      memcpy(t + j * 3, (const char *)d->positions + (size_t)v * stride, 12);
    }
    for (k = 0; k < 9; k++) if (!isfinite(t[k])) goto done;
    for (k = 0; k < 3; k++) {
      bounds[(size_t)i * 6 + k] = D3S_MIN(t[k], D3S_MIN(t[k + 3], t[k + 6]));
      bounds[(size_t)i * 6 + k + 3] = D3S_MAX(t[k], D3S_MAX(t[k + 3], t[k + 6]));
    }
  }

  m->node_count = d3s_bvh_build(bounds, (int)n, m->nodes, order);

  for (i = 0; i < n; i++) {
    const float *t = src + (size_t)order[i] * 9;
    double e1[3], e2[3], nx, ny, nz, l;
    memcpy(m->tris + (size_t)i * 9, t, 9 * sizeof(float));
    m->materials[i] = d->materials ? d->materials[order[i]] : d->material;
    for (k = 0; k < 3; k++) { e1[k] = (double)t[k + 3] - t[k]; e2[k] = (double)t[k + 6] - t[k]; }
    nx = e1[1] * e2[2] - e1[2] * e2[1];
    ny = e1[2] * e2[0] - e1[0] * e2[2];
    nz = e1[0] * e2[1] - e1[1] * e2[0];
    l = sqrt(nx * nx + ny * ny + nz * nz);
    if (!(l > 0)) l = 1;
    m->normals[(size_t)i * 3] = (float)(nx / l);
    m->normals[(size_t)i * 3 + 1] = (float)(ny / l);
    m->normals[(size_t)i * 3 + 2] = (float)(nz / l);
  }
  m->count = (int)n;
  {                                          /* место выделялось под худший случай */
    d3s_node *tight = (d3s_node *)d3s_alloc((size_t)m->node_count * sizeof *tight);
    if (tight) { memcpy(tight, m->nodes, (size_t)m->node_count * sizeof *tight); d3s_free(m->nodes); m->nodes = tight; }
  }
  m->refs.v = 1;
  *out = m;
  m = NULL;
  result = D3S_OK;

done:
  d3s_free(src);
  d3s_free(bounds);
  d3s_free(order);
  mesh_free(m);
  return result;
}

void d3s_mesh_retain(d3s_mesh *m) { if (m) d3s_add(&m->refs, 1); }
void d3s_mesh_release(d3s_mesh *m) { if (m && d3s_add(&m->refs, -1) == 0) mesh_free(m); }

/* Вход луча в ящик узла или -1. */
static inline double node_entry(const d3s_node *n, const double o[3], const double inv[3], double tmax) {
  double t0 = 0, t1 = tmax;
  int k;
  for (k = 0; k < 3; k++) {
    double a = (n->bmin[k] - o[k]) * inv[k];
    double b = (n->bmax[k] - o[k]) * inv[k];
    double lo = a < b ? a : b, hi = a < b ? b : a;
    t0 = lo > t0 ? lo : t0;
    t1 = hi < t1 ? hi : t1;
  }
  return t0 <= t1 ? t0 : -1;
}

/* Мёллер–Трумбор, обе стороны. */
static inline double tri_hit(const float *v, const double o[3], const double d[3], double tmax) {
  double ax = v[0], ay = v[1], az = v[2];
  double e1x = v[3] - ax, e1y = v[4] - ay, e1z = v[5] - az;
  double e2x = v[6] - ax, e2y = v[7] - ay, e2z = v[8] - az;
  double px = d[1] * e2z - d[2] * e2y;
  double py = d[2] * e2x - d[0] * e2z;
  double pz = d[0] * e2y - d[1] * e2x;
  double det = e1x * px + e1y * py + e1z * pz;
  double inv, tx, ty, tz, u, qx, qy, qz, w, t;
  if (det == 0) return -1;                   /* в долях размера не сравниваем: бывают и мелкие сетки */
  inv = 1 / det;
  tx = o[0] - ax; ty = o[1] - ay; tz = o[2] - az;
  u = (tx * px + ty * py + tz * pz) * inv;
  if (u < -1e-6 || u > 1 + 1e-6) return -1;
  qx = ty * e1z - tz * e1y;
  qy = tz * e1x - tx * e1z;
  qz = tx * e1y - ty * e1x;
  w = (d[0] * qx + d[1] * qy + d[2] * qz) * inv;
  if (w < -1e-6 || u + w > 1 + 1e-6) return -1;
  t = (e2x * qx + e2y * qy + e2z * qz) * inv;
  return t > D3S_TOUCH && t < tmax ? t : -1;
}

static void inverse_dir(const double d[3], double inv[3]) {
  int k;
  for (k = 0; k < 3; k++) inv[k] = 1 / (d[k] != 0 ? d[k] : 1e-12);
}

int d3s_mesh_trace(const d3s_mesh *m, const double o[3], const double d[3], double tmax, d3s_hit *hit) {
  struct { int node; double t; } stack[STACK_SIZE];
  double inv[3], best = tmax;
  int sp = 0, best_tri = -1, i, k;
  const float *n;
  double s;
  inverse_dir(d, inv);
  if (node_entry(m->nodes, o, inv, best) < 0) return 0;
  stack[sp].node = 0;
  stack[sp++].t = 0;
  while (sp > 0) {
    const d3s_node *node;
    sp--;
    if (stack[sp].t > best) continue;
    node = &m->nodes[stack[sp].node];
    if (node->count > 0) {
      for (i = node->first; i < node->first + node->count; i++) {
        double t = tri_hit(m->tris + (size_t)i * 9, o, d, best);
        if (t > 0) { best = t; best_tri = i; }
      }
    } else {
      /* ближний потомок — первым: дальний чаще всего отсечётся */
      int l = (int)(node - m->nodes) + 1, r = node->first;
      double tl = node_entry(&m->nodes[l], o, inv, best);
      double tr = node_entry(&m->nodes[r], o, inv, best);
      if (tl >= 0 && tr >= 0 && tl <= tr) {
        stack[sp].node = r; stack[sp++].t = tr;
        stack[sp].node = l; stack[sp++].t = tl;
      } else {
        if (tl >= 0) { stack[sp].node = l; stack[sp++].t = tl; }
        if (tr >= 0) { stack[sp].node = r; stack[sp++].t = tr; }
      }
    }
  }
  if (best_tri < 0) return 0;
  n = m->normals + (size_t)best_tri * 3;
  s = n[0] * d[0] + n[1] * d[1] + n[2] * d[2] > 0 ? -1 : 1;   /* навстречу лучу */
  for (k = 0; k < 3; k++) hit->n[k] = n[k] * s;
  hit->t = best;
  hit->surf = m->materials[best_tri];
  hit->solid = -1;
  hit->back = s < 0;
  return 1;
}

typedef struct { double t; int surf, enter; } crossing;

/* Все пересечения ближе limit. out == NULL — выйти на первом. */
static int mesh_segment(const d3s_mesh *m, const double o[3], const double d[3], double limit, crossing *out, int cap) {
  int stack[STACK_SIZE], sp = 0, found = 0, i;
  double inv[3];
  inverse_dir(d, inv);
  stack[sp++] = 0;
  while (sp > 0) {
    int index = stack[--sp];
    const d3s_node *node = &m->nodes[index];
    if (node_entry(node, o, inv, limit) < 0) continue;
    if (node->count > 0) {
      for (i = node->first; i < node->first + node->count; i++) {
        const float *n = m->normals + (size_t)i * 3;
        double t = tri_hit(m->tris + (size_t)i * 9, o, d, limit);
        if (t <= 0) continue;
        if (!out) return 1;
        if (found == cap) return found;
        out[found].t = t;
        out[found].surf = m->materials[i];
        out[found++].enter = n[0] * d[0] + n[1] * d[1] + n[2] * d[2] < 0;
      }
    } else {
      stack[sp++] = index + 1;
      stack[sp++] = node->first;
    }
  }
  return found;
}

int d3s_mesh_blocked(const d3s_mesh *m, const double o[3], const double d[3], double limit) {
  return mesh_segment(m, o, d, limit, NULL, 0);
}

#define SAME_T 1e-4

/* По материалу, затем по t; на одном t входы раньше выходов: стык двух
   сплошных кусков — всё та же стена. */
static int crossing_before(const crossing *a, const crossing *b) {
  if (a->surf != b->surf) return a->surf < b->surf;
  if (fabs(a->t - b->t) < SAME_T) return a->enter > b->enter;
  return a->t < b->t;
}

/*
 * Стена — пара «вошёл и вышел» по одному материалу: приклеенные друг к другу
 * слои считаются порознь. У дома снаружи кирпич, а внутри штукатурка: вход и
 * выход, оставшиеся без пары, складываются в одну стену, даже если материалы
 * разные. Её материал не зависит от того, с какой стороны источник.
 */
int d3s_mesh_crossings(const d3s_mesh *m, const double o[3], const double d[3], double limit, int *out, int cap) {
  crossing c[128];
  struct { double t; int surf, open, shut; } wall[128];
  int n = mesh_segment(m, o, d, limit, c, 128), walls = 0, depth = 0, count = 0, i, j;
  for (i = 1; i < n; i++) {
    crossing x = c[i];
    for (j = i; j > 0 && crossing_before(&x, &c[j - 1]); j--) c[j] = c[j - 1];
    c[j] = x;
  }
  for (i = 0; i < n; i++) {
    int start = 0;
    if (i && c[i].surf != c[i - 1].surf) depth = 0;
    /* диагональ четырёхугольника задета двумя треугольниками сразу */
    else if (i && c[i].enter == c[i - 1].enter && fabs(c[i].t - c[i - 1].t) < SAME_T) continue;
    if (c[i].enter) start = depth++ == 0;
    else if (depth > 0) { if (!--depth) wall[walls - 1].open = 0; }
    else start = 1;                /* отрезок начался внутри стены или это лист без толщины */
    if (!start) continue;
    wall[walls].t = c[i].t;
    wall[walls].surf = c[i].surf;
    wall[walls].open = c[i].enter;
    wall[walls++].shut = !c[i].enter;
  }
  for (i = 0; i < walls; i++) {
    int pair = -1;
    if (!wall[i].shut) continue;
    for (j = 0; j < walls; j++) {
      if (wall[j].open && wall[j].surf >= 0 && wall[j].t < wall[i].t + SAME_T && (pair < 0 || wall[j].t > wall[pair].t)) pair = j;
    }
    if (pair < 0) continue;
    wall[pair].open = 0;
    wall[pair].surf = D3S_MIN(wall[pair].surf, wall[i].surf);
    wall[i].surf = -1;
  }
  for (i = 0; i < walls && count < cap; i++) if (wall[i].surf >= 0) out[count++] = wall[i].surf;
  return count;
}

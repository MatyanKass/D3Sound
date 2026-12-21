/* Треугольная сетка и BVH. Порт src/audio/mesh.js. */
#include "acoustics.h"

#define LEAF_SIZE 4
#define STACK_SIZE 96      /* дерево делится пополам: глубина не больше ~32 */

typedef struct {
  const float *centroids, *bounds;
  int *order;
  d3s_node *nodes;
  int node_count;
} builder;

/* Частичная сортировка (nth_element) по одной оси. */
static void partial_sort(const builder *b, int from, int to, int nth, int axis) {
  int left = from, right = to - 1;
  int *o = b->order;
  const float *c = b->centroids + axis;
  while (left < right) {
    float pivot = c[o[left + (right - left) / 2] * 3];
    int i = left, j = right;
    while (i <= j) {
      while (c[o[i] * 3] < pivot) i++;
      while (c[o[j] * 3] > pivot) j--;
      if (i <= j) { int t = o[i]; o[i] = o[j]; o[j] = t; i++; j--; }
    }
    if (nth <= j) right = j;
    else if (nth >= i) left = i;
    else break;
  }
}

static int build_node(builder *b, int from, int to) {
  int index = b->node_count++, i, k, n = to - from, axis, mid, right;
  d3s_node *node = &b->nodes[index];
  float ex, ey, ez;
  for (k = 0; k < 3; k++) { node->bmin[k] = INFINITY; node->bmax[k] = -INFINITY; }
  for (i = from; i < to; i++) {
    const float *t = b->bounds + (size_t)b->order[i] * 6;
    for (k = 0; k < 3; k++) {
      if (t[k] < node->bmin[k]) node->bmin[k] = t[k];
      if (t[k + 3] > node->bmax[k]) node->bmax[k] = t[k + 3];
    }
  }
  if (n <= LEAF_SIZE) { node->first = from; node->count = n; return index; }
  ex = node->bmax[0] - node->bmin[0];
  ey = node->bmax[1] - node->bmin[1];
  ez = node->bmax[2] - node->bmin[2];
  axis = ex > ey ? (ex > ez ? 0 : 2) : (ey > ez ? 1 : 2);
  mid = from + n / 2;
  partial_sort(b, from, to, mid, axis);
  node->count = 0;
  build_node(b, from, mid);
  right = build_node(b, mid, to);
  b->nodes[index].first = right;
  return index;
}

static void mesh_free(d3s_mesh *m) {
  if (!m) return;
  free(m->tris);
  free(m->normals);
  free(m->materials);
  free(m->nodes);
  free(m);
}

d3s_result d3s_mesh_build(const d3s_mesh_desc *d, int material_count, d3s_mesh **out) {
  const size_t stride = d->vertex_stride ? d->vertex_stride : 12;
  const uint32_t n = d->triangle_count;
  float *src = NULL, *centroids = NULL, *bounds = NULL;
  int *order = NULL;
  d3s_mesh *m = NULL;
  d3s_result result = D3S_ERR_MEMORY;
  builder b;
  uint32_t i;
  int j, k;

  *out = NULL;
  if (!d->positions || !n || n > 0x10000000u || stride < 12) return D3S_ERR_ARGUMENT;
  if (!d->indices && (uint64_t)d->vertex_count < (uint64_t)n * 3) return D3S_ERR_ARGUMENT;

  src = (float *)malloc((size_t)n * 9 * sizeof(float));
  centroids = (float *)malloc((size_t)n * 3 * sizeof(float));
  bounds = (float *)malloc((size_t)n * 6 * sizeof(float));
  order = (int *)malloc((size_t)n * sizeof(int));
  m = (d3s_mesh *)calloc(1, sizeof *m);
  if (!src || !centroids || !bounds || !order || !m) goto done;
  m->tris = (float *)malloc((size_t)n * 9 * sizeof(float));
  m->normals = (float *)malloc((size_t)n * 3 * sizeof(float));
  m->materials = (int *)malloc((size_t)n * sizeof(int));
  m->nodes = (d3s_node *)malloc((size_t)n * 2 * sizeof(d3s_node));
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
      centroids[(size_t)i * 3 + k] = (float)(((double)t[k] + t[k + 3] + t[k + 6]) / 3.0);
      bounds[(size_t)i * 6 + k] = D3S_MIN(t[k], D3S_MIN(t[k + 3], t[k + 6]));
      bounds[(size_t)i * 6 + k + 3] = D3S_MAX(t[k], D3S_MAX(t[k + 3], t[k + 6]));
    }
    order[i] = (int)i;
  }

  b.centroids = centroids;
  b.bounds = bounds;
  b.order = order;
  b.nodes = m->nodes;
  b.node_count = 0;
  build_node(&b, 0, (int)n);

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
  m->node_count = b.node_count;
  m->refs.v = 1;
  *out = m;
  m = NULL;
  result = D3S_OK;

done:
  free(src);
  free(centroids);
  free(bounds);
  free(order);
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
  if (det > -1e-9 && det < 1e-9) return -1;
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
  return t > 1e-4 && t < tmax ? t : -1;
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
  return 1;
}

/* Обход всех пересечений ближе limit. surfaces == NULL — выйти на первом. */
static int mesh_segment(const d3s_mesh *m, const double o[3], const double d[3], double limit,
                        int *surfaces, int cap) {
  int stack[STACK_SIZE], sp = 0, found = 0, i, k;
  double inv[3];
  inverse_dir(d, inv);
  stack[sp++] = 0;
  while (sp > 0) {
    int index = stack[--sp];
    const d3s_node *node = &m->nodes[index];
    if (node_entry(node, o, inv, limit) < 0) continue;
    if (node->count > 0) {
      for (i = node->first; i < node->first + node->count; i++) {
        if (tri_hit(m->tris + (size_t)i * 9, o, d, limit) <= 0) continue;
        if (!surfaces) return 1;
        for (k = 0; k < found; k++) if (surfaces[k] == m->materials[i]) break;
        if (k == found && found < cap) surfaces[found++] = m->materials[i];
      }
    } else {
      stack[sp++] = index + 1;
      stack[sp++] = node->first;
    }
  }
  return found;
}

int d3s_mesh_blocks(const d3s_snapshot *s, const double a[3], const double b[3]) {
  double d[3], l;
  if (!s->mesh) return 0;
  l = d3s_segment(a, b, d);
  return l >= 1e-6 && mesh_segment(s->mesh, a, d, l - 1e-3, NULL, 0);
}

int d3s_blocking_surfaces(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap) {
  double d[3], l;
  if (!s->mesh) return 0;
  l = d3s_segment(a, b, d);
  return l < 1e-6 ? 0 : mesh_segment(s->mesh, a, d, l - 1e-3, out, cap);
}

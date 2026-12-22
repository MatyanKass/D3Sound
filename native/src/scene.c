/*
 * Сцена, снимки и пересечения с комнатой и предметами.
 * Порт src/audio/geometry.js.
 */
#include "acoustics.h"

#define EPS D3S_TOUCH

struct d3s_scene {
  int has_room;
  d3s_room room;
  d3s_mesh *mesh;
  d3s_object *objects;
  unsigned char *alive;
  int object_count, object_cap;
  d3s_opening *openings;
  int opening_count, opening_cap;
  d3s_surface *surfaces;
  int surface_count, surface_cap;
  int structure;                   /* меняется со стенами, материалами и проёмами */
  d3s_snapshot *cache;             /* NULL — сцена менялась */
};

d3s_quat d3s_quat_from_euler(float x_deg, float y_deg, float z_deg) {
  const double k = D3S_PI / 360.0;
  double cx = cos(x_deg * k), sx = sin(x_deg * k);
  double cy = cos(y_deg * k), sy = sin(y_deg * k);
  double cz = cos(z_deg * k), sz = sin(z_deg * k);
  d3s_quat q;                      /* R = Ry · Rx · Rz */
  q.x = (float)(sx * cy * cz + cx * sy * sz);
  q.y = (float)(cx * sy * cz - sx * cy * sz);
  q.z = (float)(cx * cy * sz - sx * sy * cz);
  q.w = (float)(cx * cy * cz + sx * sy * sz);
  return q;
}

/* ---------------- редактируемая сцена ---------------- */

static void invalidate(d3s_scene *s) {
  d3s_snapshot_release(s->cache);
  s->cache = NULL;
}

/* Сменилось то, что не двигается: номер один на все сцены. */
static void rebuilt(d3s_scene *s) {
  static d3s_atomic_int counter;
  s->structure = d3s_add(&counter, 1);
  invalidate(s);
}

/* Место под ещё один элемент. */
static int reserve(void **data, int count, int *cap, size_t size) {
  int next;
  void *p;
  if (count < *cap) return 1;
  next = *cap ? *cap * 2 : 16;
  p = d3s_grow(*data, (size_t)count * size, (size_t)next * size);
  if (!p) return 0;
  *data = p;
  *cap = next;
  return 1;
}

d3s_scene *d3s_scene_create(void) {
  int i;
  d3s_scene *s = (d3s_scene *)d3s_calloc(1, sizeof *s);
  if (!s) return NULL;
  for (i = 0; i < D3S_MAT_BUILTIN_COUNT; i++) {
    if (d3s_scene_add_material(s, d3s_material_builtin(i)) < 0) { d3s_scene_destroy(s); return NULL; }
  }
  return s;
}

void d3s_scene_destroy(d3s_scene *s) {
  if (!s) return;
  invalidate(s);
  d3s_mesh_release(s->mesh);
  d3s_free(s->objects);
  d3s_free(s->alive);
  d3s_free(s->openings);
  d3s_free(s->surfaces);
  d3s_free(s);
}

int d3s_scene_add_material(d3s_scene *s, const d3s_material *m) {
  if (!s || !m || !d3s_material_valid(m)) return D3S_ERR_ARGUMENT;
  if (!reserve((void **)&s->surfaces, s->surface_count, &s->surface_cap, sizeof *s->surfaces)) return D3S_ERR_MEMORY;
  d3s_surface_init(&s->surfaces[s->surface_count], m, s->surface_count);
  rebuilt(s);
  return s->surface_count++;
}

static int material_ok(const d3s_scene *s, int id) { return id >= 0 && id < s->surface_count; }

d3s_result d3s_scene_set_room(d3s_scene *s, const d3s_room *r) {
  if (!s) return D3S_ERR_ARGUMENT;
  if (r) {
    if (!(r->width > 0 && r->depth > 0 && r->height > 0)
        || !isfinite(r->width) || !isfinite(r->depth) || !isfinite(r->height)
        || !material_ok(s, r->walls) || !material_ok(s, r->floor) || !material_ok(s, r->ceiling)) return D3S_ERR_ARGUMENT;
    s->room = *r;
    d3s_mesh_release(s->mesh);
    s->mesh = NULL;
  }
  if (!r) { d3s_mesh_release(s->mesh); s->mesh = NULL; }    /* NULL убирает любую геометрию */
  s->has_room = r != NULL;
  rebuilt(s);
  return D3S_OK;
}

d3s_result d3s_scene_set_mesh(d3s_scene *s, const d3s_mesh_desc *desc) {
  d3s_mesh *m = NULL;
  if (!s) return D3S_ERR_ARGUMENT;
  if (desc) {
    d3s_result r = d3s_mesh_build(desc, s->surface_count, &m);
    if (r != D3S_OK) return r;
  }
  s->has_room = 0;
  d3s_mesh_release(s->mesh);
  s->mesh = m;
  rebuilt(s);
  return D3S_OK;
}

static int vec_ok(d3s_vec3 v) { return isfinite(v.x) && isfinite(v.y) && isfinite(v.z); }

static int object_ok(const d3s_scene *s, const d3s_object *o) {
  if (!o || !material_ok(s, o->material) || !vec_ok(o->position) || !vec_ok(o->size)) return 0;
  if (!isfinite(o->rotation.x) || !isfinite(o->rotation.y) || !isfinite(o->rotation.z) || !isfinite(o->rotation.w)) return 0;
  switch (o->shape) {
    case D3S_SHAPE_BOX: return o->size.x > 0 && o->size.y > 0 && o->size.z > 0;
    case D3S_SHAPE_SPHERE: return o->size.x > 0;
    case D3S_SHAPE_CYLINDER: return o->size.x > 0 && o->size.y > 0;
    default: return 0;
  }
}

int d3s_scene_add_object(d3s_scene *s, const d3s_object *o) {
  int id;
  if (!s || !object_ok(s, o)) return D3S_ERR_ARGUMENT;
  for (id = 0; id < s->object_count; id++) if (!s->alive[id]) break;
  if (id == s->object_count) {
    int cap = s->object_cap;
    if (!reserve((void **)&s->objects, id, &s->object_cap, sizeof *s->objects)) return D3S_ERR_MEMORY;
    if (s->object_cap != cap) {
      unsigned char *a = (unsigned char *)d3s_grow(s->alive, (size_t)id, (size_t)s->object_cap);
      if (!a) { s->object_cap = cap; return D3S_ERR_MEMORY; }
      s->alive = a;
    }
    s->object_count++;
  }
  s->objects[id] = *o;
  s->alive[id] = 1;
  invalidate(s);
  return id;
}

d3s_result d3s_scene_set_object(d3s_scene *s, int id, const d3s_object *o) {
  if (!s || id < 0 || id >= s->object_count || !s->alive[id] || !object_ok(s, o)) return D3S_ERR_ARGUMENT;
  s->objects[id] = *o;
  invalidate(s);
  return D3S_OK;
}

d3s_result d3s_scene_remove_object(d3s_scene *s, int id) {
  if (!s || id < 0 || id >= s->object_count || !s->alive[id]) return D3S_ERR_ARGUMENT;
  s->alive[id] = 0;
  invalidate(s);
  return D3S_OK;
}

d3s_result d3s_scene_add_portal(d3s_scene *s, const d3s_portal *p) {
  d3s_opening *o;
  if (!s || !p || !vec_ok(p->center) || !vec_ok(p->half_width) || !vec_ok(p->half_height)) return D3S_ERR_ARGUMENT;
  if (!reserve((void **)&s->openings, s->opening_count, &s->opening_cap, sizeof *s->openings)) return D3S_ERR_MEMORY;
  o = &s->openings[s->opening_count++];
  o->center[0] = p->center.x; o->center[1] = p->center.y; o->center[2] = p->center.z;
  o->u[0] = p->half_width.x; o->u[1] = p->half_width.y; o->u[2] = p->half_width.z;
  o->v[0] = p->half_height.x; o->v[1] = p->half_height.y; o->v[2] = p->half_height.z;
  rebuilt(s);
  return D3S_OK;
}

void d3s_scene_clear_portals(d3s_scene *s) {
  if (!s) return;
  s->opening_count = 0;
  rebuilt(s);
}

/* ---------------- снимок ---------------- */

void d3s_solid_init(d3s_solid *s, const d3s_object *o, int id) {
  double x = o->rotation.x, y = o->rotation.y, z = o->rotation.z, w = o->rotation.w;
  double l = sqrt(x * x + y * y + z * z + w * w), e[3], ext[3];
  int i;
  if (l > 1e-9) { x /= l; y /= l; z /= l; w /= l; } else { x = y = z = 0; w = 1; }
  s->shape = o->shape;
  s->id = id;
  s->group = o->group;
  s->surf = o->material;
  s->center[0] = o->position.x; s->center[1] = o->position.y; s->center[2] = o->position.z;
  s->half[0] = o->size.x / 2.0; s->half[1] = o->size.y / 2.0; s->half[2] = o->size.z / 2.0;
  s->radius = s->half[0];
  s->half_h = s->half[1];
  if (o->shape == D3S_SHAPE_CYLINDER) s->half[2] = s->half[0];
  s->rot[0] = 1 - 2 * (y * y + z * z); s->rot[1] = 2 * (x * y - w * z); s->rot[2] = 2 * (x * z + w * y);
  s->rot[3] = 2 * (x * y + w * z); s->rot[4] = 1 - 2 * (x * x + z * z); s->rot[5] = 2 * (y * z - w * x);
  s->rot[6] = 2 * (x * z - w * y); s->rot[7] = 2 * (y * z + w * x); s->rot[8] = 1 - 2 * (x * x + y * y);
  for (i = 0; i < 3; i++) ext[i] = s->half[i];
  for (i = 0; i < 3; i++) {
    const double *r = s->rot + i * 3;
    e[i] = o->shape == D3S_SHAPE_SPHERE ? s->radius
         : fabs(r[0]) * ext[0] + fabs(r[1]) * ext[1] + fabs(r[2]) * ext[2];
    s->aabb[i] = s->center[i] - e[i];
    s->aabb[i + 3] = s->center[i] + e[i];
  }
}

static void *copy_array(const void *src, int count, size_t size, int *failed) {
  void *p;
  if (!count) return NULL;
  p = d3s_alloc((size_t)count * size);
  if (p) memcpy(p, src, (size_t)count * size);
  else *failed = 1;
  return p;
}

/* Предметы вместе с деревом над ними. */
static int add_solids(d3s_snapshot *n, const d3s_scene *s) {
  const size_t total = (size_t)s->object_count;
  float *bounds = (float *)d3s_alloc(total * 6 * sizeof(float));
  int *order = (int *)d3s_alloc(total * 2 * sizeof(int)), *ids = order + total;
  int i, k, count = 0, ok = 0;
  n->solids = (d3s_solid *)d3s_alloc(total * sizeof *n->solids);
  n->tree = (d3s_node *)d3s_alloc(total * 2 * sizeof *n->tree);
  n->solid_of = (int *)d3s_alloc(total * sizeof(int));
  if (bounds && order && n->solids && n->tree && n->solid_of) {
    for (i = 0; i < s->object_count; i++) {
      d3s_solid q;
      n->solid_of[i] = -1;
      if (!s->alive[i]) continue;
      d3s_solid_init(&q, &s->objects[i], i);
      /* с запасом: при переводе во float ящик не должен стать теснее */
      for (k = 0; k < 6; k++) {
        double pad = 1e-6 * (1 + fabs(q.aabb[k]));
        bounds[count * 6 + k] = (float)(q.aabb[k] + (k < 3 ? -pad : pad));
      }
      ids[count++] = i;
    }
    d3s_bvh_build(bounds, count, n->tree, order);
    for (i = 0; i < count; i++) {
      const int id = ids[order[i]];
      d3s_solid_init(&n->solids[i], &s->objects[id], id);
      n->solid_of[id] = i;
    }
    n->solid_count = count;
    n->id_count = s->object_count;
    ok = 1;
  }
  d3s_free(bounds);
  d3s_free(order);
  return ok;
}

d3s_snapshot *d3s_snapshot_create(const d3s_scene *s) {
  int failed = 0;
  d3s_snapshot *n = (d3s_snapshot *)d3s_calloc(1, sizeof *n);
  if (!n) return NULL;
  n->refs.v = 1;
  if (!s) return n;
  n->structure = s->structure;
  n->has_room = s->has_room;
  n->hx = s->room.width / 2.0;
  n->hz = s->room.depth / 2.0;
  n->h = s->room.height;
  n->walls = s->room.walls;
  n->floor = s->room.floor;
  n->ceiling = s->room.ceiling;
  n->mesh = s->mesh;
  d3s_mesh_retain(n->mesh);
  n->surfaces = (d3s_surface *)copy_array(s->surfaces, s->surface_count, sizeof *s->surfaces, &failed);
  n->surface_count = s->surface_count;
  n->openings = (d3s_opening *)copy_array(s->openings, s->opening_count, sizeof *s->openings, &failed);
  n->opening_count = s->opening_count;
  if (s->object_count && !add_solids(n, s)) failed = 1;
  if (failed) { d3s_snapshot_release(n); return NULL; }
  return n;
}

void d3s_snapshot_retain(d3s_snapshot *s) { if (s) d3s_add(&s->refs, 1); }

void d3s_snapshot_release(d3s_snapshot *s) {
  if (!s || d3s_add(&s->refs, -1) != 0) return;
  d3s_mesh_release(s->mesh);
  d3s_free(s->solids);
  d3s_free(s->tree);
  d3s_free(s->solid_of);
  d3s_free(s->openings);
  d3s_free(s->surfaces);
  d3s_free(s);
}

d3s_snapshot *d3s_scene_snapshot(d3s_scene *s) {
  if (!s->cache) s->cache = d3s_snapshot_create(s);
  return s->cache;
}

/* ---------------- пересечения ---------------- */

static inline int hits_node(const d3s_node *n, const double o[3], const double inv[3], double tmax) {
  double t0 = 0, t1 = tmax;
  int k;
  for (k = 0; k < 3; k++) {
    double p = (n->bmin[k] - o[k]) * inv[k], q = (n->bmax[k] - o[k]) * inv[k];
    double lo = p < q ? p : q, hi = p < q ? q : p;
    t0 = lo > t0 ? lo : t0;
    t1 = hi < t1 ? hi : t1;
  }
  return t0 <= t1;
}

static void inverse_dir(const double d[3], double inv[3]) {
  int k;
  for (k = 0; k < 3; k++) inv[k] = 1 / (d[k] != 0 ? d[k] : 1e-12);
}

/* Точное пересечение ближе tmax: t и нормаль навстречу лучу или -1. */
static double solid_hit(const d3s_solid *s, const double o[3], const double d[3], double tmax, double n[3]) {
  double c[3], lo[3], ld[3], ln[3] = {0, 0, 0}, best = -1, side = 1;
  const double *r = s->rot;
  int i, k;
  for (i = 0; i < 3; i++) c[i] = o[i] - s->center[i];

  if (s->shape == D3S_SHAPE_SPHERE) {
    double b = c[0] * d[0] + c[1] * d[1] + c[2] * d[2];
    double disc = b * b - (c[0] * c[0] + c[1] * c[1] + c[2] * c[2] - s->radius * s->radius), t;
    if (disc < 0) return -1;
    disc = sqrt(disc);
    t = -b - disc;
    if (t < EPS) { t = -b + disc; side = -1; }     /* изнутри */
    if (t < EPS || t >= tmax) return -1;
    for (i = 0; i < 3; i++) n[i] = side * (c[i] + d[i] * t) / s->radius;
    return t;
  }

  for (i = 0; i < 3; i++) {
    lo[i] = r[i] * c[0] + r[i + 3] * c[1] + r[i + 6] * c[2];
    ld[i] = r[i] * d[0] + r[i + 3] * d[1] + r[i + 6] * d[2];
  }

  if (s->shape == D3S_SHAPE_CYLINDER) {
    double a = ld[0] * ld[0] + ld[2] * ld[2], rad = s->radius;
    if (a > 1e-9) {
      double b = lo[0] * ld[0] + lo[2] * ld[2];
      double disc = b * b - a * (lo[0] * lo[0] + lo[2] * lo[2] - rad * rad);
      if (disc >= 0) {
        disc = sqrt(disc);
        for (k = -1; k <= 1; k += 2) {
          double t = (-b + k * disc) / a, y = lo[1] + ld[1] * t;
          if (t > EPS && t < tmax && (best < 0 || t < best) && fabs(y) <= s->half_h) {
            best = t;
            ln[0] = (lo[0] + ld[0] * t) / rad; ln[1] = 0; ln[2] = (lo[2] + ld[2] * t) / rad;
          }
        }
      }
    }
    if (fabs(ld[1]) > 1e-9) {
      for (k = -1; k <= 1; k += 2) {
        double t = (k * s->half_h - lo[1]) / ld[1];
        double x = lo[0] + ld[0] * t, z = lo[2] + ld[2] * t;
        if (t > EPS && t < tmax && (best < 0 || t < best) && x * x + z * z <= rad * rad) {
          best = t;
          ln[0] = 0; ln[1] = k; ln[2] = 0;
        }
      }
    }
    if (best < 0) return -1;
    if (ln[0] * ld[0] + ln[1] * ld[1] + ln[2] * ld[2] > 0) for (i = 0; i < 3; i++) ln[i] = -ln[i];
  } else {
    double tmin = -INFINITY, tfar = INFINITY, sign_in = 1, sign_out = 1;
    int axis_in = 0, axis_out = 0;
    for (i = 0; i < 3; i++) {
      double h = s->half[i], t1, t2, sg = -1;
      if (fabs(ld[i]) < 1e-9) {
        if (lo[i] < -h || lo[i] > h) return -1;
        continue;
      }
      t1 = (-h - lo[i]) / ld[i];
      t2 = (h - lo[i]) / ld[i];
      if (t1 > t2) { double t = t1; t1 = t2; t2 = t; sg = 1; }
      if (t1 > tmin) { tmin = t1; axis_in = i; sign_in = sg; }
      if (t2 < tfar) { tfar = t2; axis_out = i; sign_out = sg; }
      if (tmin > tfar) return -1;
    }
    /* луч изнутри выходит через дальнюю грань, нормаль — навстречу лучу */
    if (tmin > EPS) { best = tmin; ln[axis_in] = sign_in; }
    else { best = tfar; ln[axis_out] = sign_out; }
    if (best < EPS || best >= tmax) return -1;
  }
  for (i = 0; i < 3; i++) n[i] = r[i * 3] * ln[0] + r[i * 3 + 1] * ln[1] + r[i * 3 + 2] * ln[2];
  return best;
}

#define TREE_STACK 64

static int solid_contains(const d3s_solid *q, const double p[3]) {
  double c[3], l[3];
  int k;
  for (k = 0; k < 3; k++) c[k] = p[k] - q->center[k];
  if (q->shape == D3S_SHAPE_SPHERE) return c[0] * c[0] + c[1] * c[1] + c[2] * c[2] < q->radius * q->radius;
  for (k = 0; k < 3; k++) l[k] = q->rot[k] * c[0] + q->rot[k + 3] * c[1] + q->rot[k + 6] * c[2];
  if (q->shape == D3S_SHAPE_CYLINDER) return fabs(l[1]) < q->half_h && l[0] * l[0] + l[2] * l[2] < q->radius * q->radius;
  return fabs(l[0]) < q->half[0] && fabs(l[1]) < q->half[1] && fabs(l[2]) < q->half[2];
}

void d3s_ignore_init(d3s_ignore *g, const d3s_snapshot *s, const double S[3], const double L[3], int group_s, int group_l) {
  int end;
  g->group[0] = group_s;
  g->group[1] = group_l;
  g->count = 0;
  if (!s->solid_count) return;
  for (end = 0; end < 2; end++) {
    const double *p = end ? L : S;
    int stack[TREE_STACK], sp = 0, i, k;
    stack[sp++] = 0;
    while (sp > 0) {
      const int index = stack[--sp];
      const d3s_node *node = &s->tree[index];
      int inside = 1;
      for (k = 0; k < 3; k++) inside &= p[k] >= node->bmin[k] && p[k] <= node->bmax[k];
      if (!inside) continue;
      if (!node->count) { stack[sp++] = index + 1; stack[sp++] = node->first; continue; }
      for (i = node->first; i < node->first + node->count; i++) {
        if (g->count < D3S_SKIP_MAX && solid_contains(&s->solids[i], p)) g->skip[g->count++] = i;
      }
    }
  }
}

static inline int ignored(const d3s_ignore *g, const d3s_solid *q, int index) {
  int i;
  if (!g) return 0;
  if (q->group && (q->group == g->group[0] || q->group == g->group[1])) return 1;
  for (i = 0; i < g->count; i++) if (g->skip[i] == index) return 1;
  return 0;
}

int d3s_trace(const d3s_snapshot *s, const d3s_ignore *g, const double o[3], const double d[3], d3s_hit *hit) {
  int stack[TREE_STACK], sp = 0, found = 0, i, k;
  double inv[3], n[3];
  hit->t = 1e9;

  if (s->has_room) {
    const double lo[3] = {-s->hx, 0, -s->hz}, hi[3] = {s->hx, s->h, s->hz};
    double best = INFINITY;
    int axis = -1;
    for (k = 0; k < 3; k++) {
      double t;
      if (fabs(d[k]) <= 1e-9) continue;
      t = ((d[k] > 0 ? hi[k] : lo[k]) - o[k]) / d[k];
      if (t > EPS && t < best) { best = t; axis = k; }
    }
    if (axis >= 0) {
      hit->t = best;
      hit->n[0] = hit->n[1] = hit->n[2] = 0;
      hit->n[axis] = d[axis] > 0 ? -1 : 1;
      hit->surf = axis == 1 ? (d[1] > 0 ? s->ceiling : s->floor) : s->walls;
      hit->solid = -1;
      found = 1;
    }
  } else if (s->mesh) {
    found = d3s_mesh_trace(s->mesh, o, d, 1e9, hit);
    if (!found) hit->t = 1e9;
  }

  if (!s->solid_count) return found;
  inverse_dir(d, inv);
  stack[sp++] = 0;
  while (sp > 0) {
    const int index = stack[--sp];
    const d3s_node *node = &s->tree[index];
    if (!hits_node(node, o, inv, hit->t)) continue;
    if (!node->count) { stack[sp++] = index + 1; stack[sp++] = node->first; continue; }
    for (i = node->first; i < node->first + node->count; i++) {
      const d3s_solid *q = &s->solids[i];
      double t;
      if (ignored(g, q, i)) continue;
      t = solid_hit(q, o, d, hit->t, n);
      if (t <= 0) continue;
      hit->t = t;
      for (k = 0; k < 3; k++) hit->n[k] = n[k];
      hit->surf = q->surf;
      hit->solid = i;
      found = 1;
    }
  }
  return found;
}

/* Материалы предметов на отрезке. out == NULL — выйти на первом. */
static int solids_on_segment(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3], int *out, int cap) {
  int stack[TREE_STACK], sp = 0, i, found = 0;
  double d[3], inv[3], n[3], l;
  if (!s->solid_count) return 0;
  l = d3s_segment(a, b, d);
  if (l < 1e-6) return 0;
  l -= 1e-3;
  inverse_dir(d, inv);
  stack[sp++] = 0;
  while (sp > 0) {
    const int index = stack[--sp];
    const d3s_node *node = &s->tree[index];
    if (!hits_node(node, a, inv, l)) continue;
    if (!node->count) { stack[sp++] = index + 1; stack[sp++] = node->first; continue; }
    for (i = node->first; i < node->first + node->count; i++) {
      const d3s_solid *q = &s->solids[i];
      if (ignored(g, q, i) || solid_hit(q, a, d, l, n) <= 0) continue;
      if (!out) return 1;
      if (found < cap) out[found++] = q->surf;
    }
  }
  return found;
}

/* Стены комнаты-коробки: отрезок может войти в неё, выйти или пройти насквозь. */
static int room_crossings(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap) {
  const double lo[3] = {-s->hx, 0, -s->hz}, hi[3] = {s->hx, s->h, s->hz};
  double t0 = -INFINITY, t1 = INFINITY;
  int in = 0, exit = 0, k, n = 0;
  for (k = 0; k < 3; k++) {
    const double d = b[k] - a[k];
    double p, q;
    if (fabs(d) < 1e-12) { if (a[k] < lo[k] || a[k] > hi[k]) return 0; continue; }
    p = (lo[k] - a[k]) / d;
    q = (hi[k] - a[k]) / d;
    if (D3S_MIN(p, q) > t0) { t0 = D3S_MIN(p, q); in = k * 2 + (d < 0); }
    if (D3S_MAX(p, q) < t1) { t1 = D3S_MAX(p, q); exit = k * 2 + (d > 0); }
  }
  if (t0 >= t1) return 0;
  for (k = 0; k < 2; k++) {
    const double t = k ? t1 : t0;
    const int face = k ? exit : in;
    if (t > 1e-6 && t < 1 - 1e-6 && n < cap) out[n++] = face / 2 != 1 ? s->walls : face & 1 ? s->ceiling : s->floor;
  }
  return n;
}

int d3s_walls_block(const d3s_snapshot *s, const double a[3], const double b[3]) {
  double d[3], l;
  int surf;
  if (s->has_room) return room_crossings(s, a, b, &surf, 1);
  if (!s->mesh) return 0;
  l = d3s_segment(a, b, d);
  return l >= 1e-6 && d3s_mesh_blocked(s->mesh, a, d, l - 1e-3);
}

int d3s_wall_surfaces(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap) {
  double d[3], l;
  if (s->has_room) return room_crossings(s, a, b, out, cap);
  if (!s->mesh) return 0;
  l = d3s_segment(a, b, d);
  return l < 1e-6 ? 0 : d3s_mesh_crossings(s->mesh, a, d, l - 1e-3, out, cap);
}

int d3s_solid_surfaces(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3], int *out, int cap) {
  return solids_on_segment(s, g, a, b, out, cap);
}

int d3s_occluded(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3]) {
  return d3s_walls_block(s, a, b) || solids_on_segment(s, g, a, b, NULL, 0);
}

#define BURIED 0.3
#define ON_SURFACE 0.002

void d3s_unbury(const d3s_snapshot *s, const double p[3], double out[3]) {
  int i, k, back = 0;
  double best = BURIED, dir[3] = {0, 0, 0};
  for (k = 0; k < 3; k++) out[k] = p[k];
  if (s->has_room) {
    const double lo[3] = {-s->hx, 0, -s->hz}, hi[3] = {s->hx, s->h, s->hz};
    double q[3], d[3];
    for (k = 0; k < 3; k++) q[k] = d3s_clamp(p[k], lo[k] + 1e-2, hi[k] - 1e-2);
    if (d3s_segment(p, q, d) < BURIED) memcpy(out, q, sizeof q);
    return;
  }
  if (!s->mesh) return;
  /* шаги и попадания лежат ровно на поверхности: отходим на её лицевую сторону */
  for (i = 0; i < 6; i++) {
    double o[3], d[3] = {0, 0, 0};
    d3s_hit h;
    d[i / 2] = i & 1 ? -1 : 1;
    for (k = 0; k < 3; k++) o[k] = p[k] - d[k] * ON_SURFACE;
    if (!d3s_mesh_trace(s->mesh, o, d, 2 * ON_SURFACE, &h)) continue;
    for (k = 0; k < 3; k++) out[k] += h.n[k] * (h.back ? -1 : 1) * 0.01;
    return;
  }
  /* в толще стены и под землёй видна только изнанка; выходим к ближайшей */
  for (i = 0; i < 14; i++) {
    double d[3];
    d3s_hit h;
    if (i < 6) { d[0] = d[1] = d[2] = 0; d[i / 2] = i & 1 ? -1 : 1; }
    else for (k = 0; k < 3; k++) d[k] = ((i - 6) >> k & 1 ? -1 : 1) * 0.5773502691896258;
    if (!d3s_mesh_trace(s->mesh, p, d, 1e9, &h)) continue;
    if (!h.back) return;
    back++;
    if (h.t < best) { best = h.t; memcpy(dir, d, sizeof d); }
  }
  if (back >= 5 && best < BURIED) for (k = 0; k < 3; k++) out[k] = p[k] + dir[k] * (best + 0.02);
}

int d3s_scene_raycast(d3s_scene *s, d3s_vec3 origin, d3s_vec3 direction, float max_distance, d3s_ray_hit *hit) {
  const double zero[3] = {0, 0, 0};
  double o[3], v[3], d[3];
  d3s_snapshot *snap;
  d3s_hit h;
  if (!s || !vec_ok(origin) || !vec_ok(direction)) return 0;
  snap = d3s_scene_snapshot(s);
  o[0] = origin.x; o[1] = origin.y; o[2] = origin.z;
  v[0] = direction.x; v[1] = direction.y; v[2] = direction.z;
  if (!snap || !(d3s_segment(zero, v, d) > 0)) return 0;
  if (!d3s_trace(snap, NULL, o, d, &h) || !(h.t <= max_distance)) return 0;
  if (hit) {
    hit->distance = (float)h.t;
    hit->normal.x = (float)h.n[0]; hit->normal.y = (float)h.n[1]; hit->normal.z = (float)h.n[2];
    hit->material = h.surf;
    hit->object = h.solid >= 0 ? snap->solids[h.solid].id : -1;
  }
  return 1;
}

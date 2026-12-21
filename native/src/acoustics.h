/* Внутренний заголовок: физика — воздух, материалы, геометрия, пути, поле. */
#ifndef D3S_ACOUSTICS_H
#define D3S_ACOUSTICS_H

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "d3sound/d3sound.h"
#include "platform.h"

#define D3S_PI 3.14159265358979323846
#define D3S_MIN(a, b) ((a) < (b) ? (a) : (b))
#define D3S_MAX(a, b) ((a) > (b) ? (a) : (b))

static inline double d3s_clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline double d3s_db_amp(double db) { return pow(10.0, db / 20.0); }

/* Направление a → b (единичное) и длина отрезка. */
static inline double d3s_segment(const double a[3], const double b[3], double d[3]) {
  double l;
  int k;
  for (k = 0; k < 3; k++) d[k] = b[k] - a[k];
  l = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (l > 0) for (k = 0; k < 3; k++) d[k] /= l;
  return l;
}

extern const double d3s_band_hz[D3S_BANDS];
extern const float d3s_shadow_db[D3S_BANDS];   /* тень головы, дальнее ухо */

/* mulberry32 — тот же генератор, что в JS: результаты сверяются с эталоном */
typedef struct { uint32_t a; } d3s_rng;
static inline double d3s_rand(d3s_rng *r) {
  uint32_t t;
  r->a += 0x6d2b79f5u;
  t = (r->a ^ (r->a >> 15)) * (1u | r->a);
  t = (t + (t ^ (t >> 7)) * (61u | t)) ^ t;
  return (double)(t ^ (t >> 14)) / 4294967296.0;
}

/* ---------------- воздух ---------------- */

typedef struct d3s_air {
  double c;                      /* скорость звука, м/с */
  double rho;                    /* плотность, кг/м³ */
  double alpha_db[D3S_BANDS];    /* поглощение, дБ/м */
} d3s_air;

double d3s_sound_speed(double temp_c, double humidity, double kpa);
double d3s_air_density(double temp_c, double humidity, double kpa);
double d3s_air_absorption(double hz, double temp_c, double humidity, double kpa);  /* дБ/м */
void d3s_air_init(d3s_air *a, double temp_c, double humidity, double kpa);

/* ---------------- поверхности ---------------- */

typedef struct d3s_surface {
  /* до 8 элементов — чтобы циклы по полосам ложились в SIMD */
  float reflect[8];              /* 1 - α, не меньше 0.002 */
  float reflect_db[8];           /* потери при отражении, дБ */
  float scatter[8];
  float mirror[8];               /* амплитуда зеркального отражения */
  float through[8];              /* амплитуда прошедшего сквозь */
  int material;
} d3s_surface;

void d3s_surface_init(d3s_surface *s, const d3s_material *m, int id);
int d3s_material_valid(const d3s_material *m);

/* ---------------- сетка и BVH ---------------- */

typedef struct d3s_node {
  float bmin[3], bmax[3];
  int32_t first;                 /* лист: первый треугольник; узел: правый потомок */
  int32_t count;                 /* 0 — внутренний узел, левый потомок следом */
} d3s_node;

typedef struct d3s_mesh {
  d3s_atomic_int refs;
  int count, node_count;
  float *tris;                   /* 9 на треугольник, в порядке обхода дерева */
  float *normals;
  int *materials;
  d3s_node *nodes;
} d3s_mesh;

d3s_result d3s_mesh_build(const d3s_mesh_desc *desc, int material_count, d3s_mesh **out);
void d3s_mesh_retain(d3s_mesh *m);
void d3s_mesh_release(d3s_mesh *m);

/* ---------------- снимок сцены ---------------- */

typedef struct d3s_solid {
  d3s_shape shape;
  int id;
  int surf;
  double center[3], half[3];
  double rot[9];                 /* по строкам: мир = R · локальные */
  double radius, half_h;
  double aabb[6];
} d3s_solid;

typedef struct d3s_opening { double center[3], u[3], v[3]; } d3s_opening;

/* Неизменяемая сцена: её одновременно читают игровой и рабочие потоки. */
typedef struct d3s_snapshot {
  d3s_atomic_int refs;
  int has_room;
  double hx, hz, h;
  int walls, floor, ceiling;
  d3s_mesh *mesh;
  d3s_solid *solids;
  int solid_count;
  d3s_opening *openings;
  int opening_count;
  d3s_surface *surfaces;
  int surface_count;
} d3s_snapshot;

d3s_snapshot *d3s_snapshot_create(const d3s_scene *s);   /* s == NULL — пустая */
d3s_snapshot *d3s_scene_snapshot(d3s_scene *s);          /* кэш сцены; владеет сцена */
void d3s_snapshot_retain(d3s_snapshot *s);
void d3s_snapshot_release(d3s_snapshot *s);
void d3s_solid_init(d3s_solid *s, const d3s_object *o, int id);

typedef struct d3s_hit {
  double t, n[3];
  int surf;
  int solid;                     /* индекс в solids или -1 */
} d3s_hit;

int d3s_trace(const d3s_snapshot *s, const double o[3], const double d[3], d3s_hit *hit);
int d3s_mesh_trace(const d3s_mesh *m, const double o[3], const double d[3], double tmax, d3s_hit *hit);
/* except — индекс предмета, который не считается преградой, или -1 */
int d3s_occluded(const d3s_snapshot *s, const double a[3], const double b[3], int except);
int d3s_mesh_blocks(const d3s_snapshot *s, const double a[3], const double b[3]);
/* Списки преград на отрезке; возвращают число записанных индексов (без повторов). */
int d3s_blocking_solids(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap);
int d3s_blocking_surfaces(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap);

/* ---------------- преграды и пути ---------------- */

double d3s_maekawa(double delta, double hz, double c);

typedef struct d3s_occlusion {
  double gain[D3S_BANDS];
  double extra_delay;
  double loss_db;
  int blocked;
  int detours;
} d3s_occlusion;

void d3s_direct_occlusion(const d3s_snapshot *s, const double S[3], const double L[3],
                          double c, d3s_occlusion *out);

#define D3S_MAX_PATHS 31         /* прямой + 6 + 24 */

typedef struct d3s_path {
  int id;                        /* 0 — прямой, 1..30 — зеркальный источник */
  double dist, delay;
  double dir[3];                 /* от слушателя к источнику */
  double bands[D3S_BANDS];
} d3s_path;

void d3s_direct_path(const d3s_snapshot *s, const d3s_air *air, const double S[3], const double L[3],
                     double min_dist, d3s_path *out, d3s_occlusion *occ);
int d3s_image_paths(const d3s_snapshot *s, const d3s_air *air, const double S[3], const double L[3],
                    double min_dist, int order, d3s_path *out);

/* Базис головы: строки right, up, back. */
typedef struct d3s_head { double pos[3]; double basis[9]; double radius; } d3s_head;
void d3s_head_orient(d3s_head *h, const double forward[3], const double up[3]);

typedef struct d3s_tap {
  int id;
  float delay[2];                /* с, левое и правое ухо */
  float gain[2][3];              /* низ / середина / верх */
  float notch_hz, notch_db;
} d3s_tap;

/* 0 — путь неслышим и отвод не нужен */
int d3s_binaural_tap(const d3s_path *p, const d3s_head *h, double c, d3s_tap *out);
double d3s_woodworth(double x, double y, double z, double radius, double c);  /* ITD, с; + справа */

/* ---------------- поле ---------------- */

typedef struct d3s_sim_params {
  int rays;
  double bin_ms;                 /* 4 */
  double seconds;                /* 2.5 */
  double receiver;               /* 0.5 м */
  int min_order;                 /* с какого отражения собирать энергию */
  double energy_floor;           /* 1e-8 */
  int max_bounces;               /* 600 */
  uint32_t seed;
} d3s_sim_params;

typedef struct d3s_field {
  int bins;
  double bin_sec;
  double *energy;                /* [полоса * bins + бин] */
  double *dir[3];
  double *bin_energy;
  double rt60[D3S_BANDS];
  double receiver;
  long bounces, deposits;
  double avg_bounces, mean_free_path;
} d3s_field;

d3s_sim_params d3s_sim_defaults(void);
/* cancel (может быть NULL): ненулевое значение прерывает расчёт */
d3s_result d3s_simulate(const d3s_snapshot *s, const double S[3], const double L[3], const d3s_air *air,
                        const d3s_sim_params *p, const d3s_atomic_int *cancel, d3s_field *out);
void d3s_field_free(d3s_field *f);

typedef struct d3s_ir { float *left, *right; int length; int empty; float peak; } d3s_ir;
d3s_result d3s_ir_build(const d3s_field *f, const d3s_head *h, double c, double fs,
                        double max_seconds, uint32_t seed, d3s_ir *out);
void d3s_ir_free(d3s_ir *ir);
double d3s_measure_rt60(const float *ir, int n, double fs);   /* < 0 — не определить */

#endif

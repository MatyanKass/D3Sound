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

/* Ближе этого луч не видит поверхность, от которой отразился. */
#define D3S_TOUCH 1e-7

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

/*
 * Дерево ящиков: bounds — по 6 чисел (min, max) на элемент, nodes — место под
 * 2n узлов, order — перестановка элементов. Возвращает число узлов.
 */
int d3s_bvh_build(const float *bounds, int n, d3s_node *nodes, int *order);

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
  int id;                        /* номер, который знает игра */
  int group;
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
  int structure;                 /* у снимков с одним номером различаются только предметы */
  int has_room;
  double hx, hz, h;
  int walls, floor, ceiling;
  d3s_mesh *mesh;
  d3s_solid *solids;             /* в порядке обхода дерева */
  int solid_count;
  d3s_node *tree;
  int *solid_of;                 /* номер у игры → индекс в solids или -1 */
  int id_count;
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
  int back;                      /* только сетка: луч пришёл с изнанки */
} d3s_hit;

/*
 * Предметы, прозрачные для пары «источник — слушатель»: их собственные тела
 * (по группе) и те, внутри которых они стоят. Сплошной ящик вокруг источника —
 * почти всегда его же коллайдер, а не футляр.
 */
#define D3S_SKIP_MAX 8
typedef struct d3s_ignore { int group[2]; int skip[D3S_SKIP_MAX]; int count; } d3s_ignore;
void d3s_ignore_init(d3s_ignore *g, const d3s_snapshot *s, const double S[3], const double L[3], int group_s, int group_l);

/* Во всех запросах g == NULL — учитывать все предметы. */
int d3s_trace(const d3s_snapshot *s, const d3s_ignore *g, const double o[3], const double d[3], d3s_hit *hit);
int d3s_mesh_trace(const d3s_mesh *m, const double o[3], const double d[3], double tmax, d3s_hit *hit);
int d3s_mesh_blocked(const d3s_mesh *m, const double o[3], const double d[3], double limit);
int d3s_occluded(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3]);
/* Закрыт ли отрезок стенами — комнатой или сеткой, без предметов. */
int d3s_walls_block(const d3s_snapshot *s, const double a[3], const double b[3]);
/*
 * Поверхности всех преград на отрезке, каждая столько раз, сколько стен
 * пройдено. Нормали сетки смотрят в воздух: по ним вход в стену отличается от
 * выхода, и стена с двумя сторонами считается одной.
 */
#define D3S_MAX_WALLS 32
int d3s_mesh_crossings(const d3s_mesh *m, const double o[3], const double d[3], double limit, int *out, int cap);
int d3s_wall_surfaces(const d3s_snapshot *s, const double a[3], const double b[3], int *out, int cap);
int d3s_solid_surfaces(const d3s_snapshot *s, const d3s_ignore *g, const double a[3], const double b[3], int *out, int cap);
/* Точка, утопленная в стену или пол не глубже 30 см, выносится на поверхность. */
void d3s_unbury(const d3s_snapshot *s, const double p[3], double out[3]);

/* ---------------- преграды и пути ---------------- */

double d3s_maekawa(double delta, double hz, double c);

/* Место, где звук огибает преграду или проходит в проём. */
typedef struct d3s_bend { double p[3]; double loss[D3S_BANDS]; } d3s_bend;
#define D3S_MAX_BENDS 6
/* Поиск обходов: до сотен лучей, поэтому движок помнит найденное. */
int d3s_find_bends(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3], d3s_bend out[D3S_MAX_BENDS]);

typedef struct d3s_occlusion {
  /* амплитуды относительно свободного звука на том же расстоянии */
  double through[D3S_BANDS];     /* сквозь преграды, по прямой */
  double around[D3S_BANDS];      /* в обход, с учётом лишнего пути */
  double around_dir[3];          /* откуда приходит обход; короче единицы, если с разных сторон */
  double around_dist, emit[3];   /* длина самого громкого обхода и куда ему излучать */
  double loss_db;
  int blocked, detours;
} d3s_occlusion;

int d3s_is_blocked(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3]);
void d3s_occlude(const d3s_snapshot *s, const d3s_ignore *g, const d3s_air *air, const double S[3], const double L[3],
                 double min_dist, const d3s_bend *bends, int count, d3s_occlusion *out);

/* Номера путей голоса постоянны: по ним спатиализатор узнаёт путь от кадра к кадру. */
#define D3S_TAP_DIRECT 0
#define D3S_TAP_AROUND 1
#define D3S_TAP_IMAGE 2          /* 2..25 — зеркальные отражения */
#define D3S_IMAGES 24
#define D3S_TAPS (D3S_TAP_IMAGE + D3S_IMAGES)

typedef struct d3s_path {
  int id;
  double dist, delay;
  double dir[3];                 /* от слушателя к источнику */
  double emit[3];                /* куда звук вышел из источника */
  double bands[D3S_BANDS];
} d3s_path;

/* Прямой путь и обход. Возвращает 1 или 2. */
int d3s_direct_paths(const d3s_air *air, const double S[3], const double L[3], double min_dist, const d3s_occlusion *occ, d3s_path out[2]);
/* Отражения от стен комнаты: 6 первого порядка и 18 второго. */
int d3s_image_paths(const d3s_snapshot *s, const d3s_ignore *g, const d3s_air *air, const double S[3], const double L[3],
                    double min_dist, int order, d3s_path *out);

/* Направленность источника: амплитуда по полосам в сторону emit. */
void d3s_directivity(d3s_directivity_kind kind, const double forward[3], const double emit[3], double out[D3S_BANDS]);
double d3s_directivity_field(d3s_directivity_kind kind);   /* средняя по сфере — для поля */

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
/* Амплитуда у уха расчётной головы. toward — косинус к этому уху, back — назад. */
double d3s_head_shadow(int band, double toward, double back);

/* ---------------- измеренная голова ---------------- */

#define D3S_HEAD_TAPS 192        /* отсчётов отклика самое большее */

/* Где в наборе лежит направление: три точки и их доли. Нулевые доли — головы нет. */
typedef struct d3s_head_pick {
  int node[3];
  float weight[3];
  float delay[2];                /* с, левое и правое ухо относительно середины головы */
} d3s_head_pick;

void d3s_hrtf_keep(d3s_hrtf *h);
int d3s_hrtf_taps(const d3s_hrtf *h);
double d3s_hrtf_rate(const d3s_hrtf *h);
/* dir — единичный, в осях головы: вправо, вверх, назад. */
void d3s_hrtf_pick(const d3s_hrtf *h, const double dir[3], d3s_head_pick *out);
/* Отклик уха, d3s_hrtf_taps отсчётов. */
void d3s_hrtf_mix(const d3s_hrtf *h, const d3s_head_pick *p, int ear, float *D3S_RESTRICT out);
/* То же, что d3s_binaural_tap, но тень и высоту даст отклик, а не усиления. */
int d3s_measured_tap(const d3s_path *p, const d3s_head *h, double c, const d3s_hrtf *head, d3s_head_pick *pick, d3s_tap *out);
double d3s_woodworth(double x, double radius, double c);   /* ITD, с; x — косинус угла к оси ушей, + справа */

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
d3s_result d3s_simulate(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3],
                        const d3s_air *air, const d3s_sim_params *p, const d3s_atomic_int *cancel, d3s_field *out);
void d3s_field_free(d3s_field *f);

typedef struct d3s_ir { float *left, *right; int length; int empty; float peak; } d3s_ir;
d3s_result d3s_ir_build(const d3s_field *f, const d3s_head *h, double c, double fs,
                        double max_seconds, uint32_t seed, d3s_ir *out);
void d3s_ir_free(d3s_ir *ir);
double d3s_measure_rt60(const float *ir, int n, double fs);   /* < 0 — не определить */

#endif

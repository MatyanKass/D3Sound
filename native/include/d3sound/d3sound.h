/*
 * D3Sound — движок пространственного звука, ядро на C11.
 *
 * Потоки:
 *   игровой поток  — все функции, кроме d3s_engine_render. Вызывать из одного
 *                    потока (или под своей блокировкой);
 *   звуковой поток — только d3s_engine_render: без блокировок и без malloc;
 *   рабочие потоки — создаёт сам движок, в них считается звуковое поле.
 *
 * Координаты: метры, X — вправо, Y — вверх, Z — на зрителя (правая тройка,
 * как в OpenGL и three.js). Без поворота слушатель смотрит в -Z.
 *
 * Copyright 2026 MatyanKass. Apache-2.0, см. LICENSE и NOTICE.
 */
#ifndef D3SOUND_H
#define D3SOUND_H

#include <stddef.h>
#include <stdint.h>

#if defined(D3S_SHARED)
#  if defined(_WIN32)
#    if defined(D3S_BUILD)
#      define D3S_API __declspec(dllexport)
#    else
#      define D3S_API __declspec(dllimport)
#    endif
#  else
#    define D3S_API __attribute__((visibility("default")))
#  endif
#else
#  define D3S_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define D3S_VERSION_MAJOR 0
#define D3S_VERSION_MINOR 1
#define D3S_VERSION_PATCH 0

/* Октавные полосы: 125, 250, 500, 1000, 2000, 4000, 8000 Гц. */
#define D3S_BANDS 7

typedef struct d3s_vec3 { float x, y, z; } d3s_vec3;
typedef struct d3s_quat { float x, y, z, w; } d3s_quat;

typedef enum d3s_result {
  D3S_OK = 0,
  D3S_ERR_ARGUMENT = -1,   /* неверный параметр */
  D3S_ERR_MEMORY = -2,     /* не хватило памяти */
  D3S_ERR_THREAD = -3      /* не удалось создать поток */
} d3s_result;

D3S_API const char *d3s_result_string(d3s_result r);
D3S_API const char *d3s_version(void);

/* Повороты Эйлера в градусах, порядок YXZ (как у объектов песочницы). */
D3S_API d3s_quat d3s_quat_from_euler(float x_deg, float y_deg, float z_deg);

/* ------------------------------------------------------------------ */
/*  Материалы                                                          */
/* ------------------------------------------------------------------ */

typedef struct d3s_material {
  float absorption[D3S_BANDS];    /* доля поглощённой энергии, 0..1 */
  float scattering[D3S_BANDS];    /* доля рассеянной энергии, 0..1 */
  float transmission[D3S_BANDS];  /* звукоизоляция, дБ (>= 0) */
} d3s_material;

/* Встроенные материалы; те же данные, что в src/audio/materials.js. */
typedef enum d3s_material_id {
  D3S_MAT_CONCRETE = 0,
  D3S_MAT_CONCRETE_RAW,
  D3S_MAT_BRICK,
  D3S_MAT_PLASTER,
  D3S_MAT_DRYWALL,
  D3S_MAT_GLASS,
  D3S_MAT_GLASS_THICK,
  D3S_MAT_TILE,
  D3S_MAT_METAL,
  D3S_MAT_DOOR_WOOD,
  D3S_MAT_WOOD_FLOOR,
  D3S_MAT_PARQUET,
  D3S_MAT_LAMINATE,
  D3S_MAT_CARPET,
  D3S_MAT_CARPET_THICK,
  D3S_MAT_CEILING_TILE,
  D3S_MAT_ACOUSTIC,
  D3S_MAT_ACOUSTIC_FOAM,
  D3S_MAT_BASS_TRAP,
  D3S_MAT_CURTAIN_HEAVY,
  D3S_MAT_CURTAIN_LIGHT,
  D3S_MAT_WOOD_PANEL,
  D3S_MAT_WOOD_SOLID,
  D3S_MAT_UPHOLSTERY,
  D3S_MAT_MATTRESS,
  D3S_MAT_BOOKSHELF,
  D3S_MAT_PLASTIC,
  D3S_MAT_PLANT,
  D3S_MAT_PERSON,
  D3S_MAT_BUILTIN_COUNT
} d3s_material_id;

D3S_API const d3s_material *d3s_material_builtin(int id);
D3S_API const char *d3s_material_name(int id);     /* ключ, например "brick" */
D3S_API int d3s_material_find(const char *name);   /* id или -1 */

/* ------------------------------------------------------------------ */
/*  Сцена: геометрия, которую слышно                                   */
/* ------------------------------------------------------------------ */

typedef struct d3s_scene d3s_scene;

typedef enum d3s_shape {
  D3S_SHAPE_BOX = 0,     /* size — полные размеры по осям */
  D3S_SHAPE_SPHERE,      /* size.x — диаметр */
  D3S_SHAPE_CYLINDER     /* size.x — диаметр, size.y — высота, ось Y */
} d3s_shape;

typedef struct d3s_object {
  d3s_shape shape;
  d3s_vec3 position;     /* центр */
  d3s_quat rotation;     /* нулевой кватернион считается единичным */
  d3s_vec3 size;
  int material;
} d3s_object;

/* Комната-коробка: центр пола в начале координат. */
typedef struct d3s_room {
  float width, depth, height;   /* по X, Z, Y */
  int walls, floor, ceiling;    /* материалы */
} d3s_room;

/* Треугольники уровня. Данные копируются. */
typedef struct d3s_mesh_desc {
  const float *positions;       /* x,y,z */
  uint32_t vertex_count;
  uint32_t vertex_stride;       /* байт между вершинами; 0 = 12 */
  const uint32_t *indices;      /* по 3 на треугольник; NULL — вершины подряд */
  uint32_t triangle_count;
  const int *materials;         /* по одному на треугольник; NULL — material */
  int material;
} d3s_mesh_desc;

/* Проём (дверь, окно, поворот): через него звук ищет путь за стену. */
typedef struct d3s_portal {
  d3s_vec3 center;
  d3s_vec3 half_width;          /* вектор от центра к боковому краю */
  d3s_vec3 half_height;         /* вектор от центра к верхнему краю */
} d3s_portal;

D3S_API d3s_scene *d3s_scene_create(void);
D3S_API void d3s_scene_destroy(d3s_scene *s);

/* Свой материал. Возвращает id для этой сцены или отрицательный d3s_result. */
D3S_API int d3s_scene_add_material(d3s_scene *s, const d3s_material *m);

/* Комната и сетка взаимно исключают друг друга; NULL убирает геометрию. */
D3S_API d3s_result d3s_scene_set_room(d3s_scene *s, const d3s_room *room);
D3S_API d3s_result d3s_scene_set_mesh(d3s_scene *s, const d3s_mesh_desc *mesh);

/* Подвижные предметы. Возвращает id (>= 0) или отрицательный d3s_result. */
D3S_API int d3s_scene_add_object(d3s_scene *s, const d3s_object *o);
D3S_API d3s_result d3s_scene_set_object(d3s_scene *s, int id, const d3s_object *o);
D3S_API d3s_result d3s_scene_remove_object(d3s_scene *s, int id);
D3S_API d3s_result d3s_scene_add_portal(d3s_scene *s, const d3s_portal *p);
D3S_API void d3s_scene_clear_portals(d3s_scene *s);

typedef struct d3s_ray_hit {
  float distance;
  d3s_vec3 normal;
  int material;
  int object;                   /* id предмета или -1 (стены) */
} d3s_ray_hit;

/* Луч по акустической геометрии. 1 — попал, 0 — нет. */
D3S_API int d3s_scene_raycast(d3s_scene *s, d3s_vec3 origin, d3s_vec3 direction,
                              float max_distance, d3s_ray_hit *hit);

/* ------------------------------------------------------------------ */
/*  Звук: данные PCM                                                   */
/* ------------------------------------------------------------------ */

typedef struct d3s_sound d3s_sound;

/* samples — чередующиеся float [-1, 1], 1 или 2 канала. Данные копируются. */
D3S_API d3s_sound *d3s_sound_create(const float *samples, uint32_t frames,
                                    uint32_t channels, uint32_t sample_rate);
/* Можно вызвать, пока звук играет: память освободится, когда он доиграет. */
D3S_API void d3s_sound_destroy(d3s_sound *s);

/* ------------------------------------------------------------------ */
/*  Движок                                                             */
/* ------------------------------------------------------------------ */

typedef struct d3s_engine d3s_engine;

typedef enum d3s_reverb_mode {
  D3S_REVERB_OFF = 0,
  D3S_REVERB_FDN,            /* дёшево: одна общая сеть задержек */
  D3S_REVERB_CONVOLUTION     /* симуляция поля и свёртка */
} d3s_reverb_mode;

typedef struct d3s_config {
  uint32_t sample_rate;       /* 48000 */
  uint32_t block_size;        /* 256; степень двойки, 64..1024 */
  uint32_t max_voices;        /* 64 */
  uint32_t reflection_voices; /* 16: сколько самых громких голосов получают
                                 точные ранние отражения (только в комнате) */
  uint32_t reflection_order;  /* 2: порядок зеркальных отражений, 0..2 */
  uint32_t field_slots;       /* 8: сколько разных мест источников держат
                                 собственное поле; близкие источники делят слот */
  float field_merge_radius;   /* 1.5 м: насколько близкие источники делят слот */
  float max_path_seconds;     /* 1.5 с: самый длинный путь прямого звука */

  uint32_t worker_threads;    /* 2; 0 — считать поле прямо в update */
  uint32_t sim_rays;          /* 1024 */
  float sim_seconds;          /* 2.5 с: окно импульсной характеристики */
  float sim_interval;         /* 3 с: плановый пересчёт */
  float sim_move_threshold;   /* 0.6 м */
  float sim_budget_ms;        /* 100 мс на прогон; 0 — всегда полное число лучей
                                 (тогда результат не зависит от скорости машины) */

  float head_radius;          /* 0.0875 м */
  float min_distance;         /* 0.3 м: ближе громкость не растёт */
  int doppler;                /* 1 */
} d3s_config;

D3S_API d3s_config d3s_config_default(void);

/* config == NULL — настройки по умолчанию. */
D3S_API d3s_result d3s_engine_create(const d3s_config *config, d3s_engine **out);
/* Перед вызовом остановите звуковой поток. */
D3S_API void d3s_engine_destroy(d3s_engine *e);

/*
 * Звуковой поток: заполнить out чередующимся стерео, frames кадров (любое число).
 */
D3S_API void d3s_engine_render(d3s_engine *e, float *out, uint32_t frames);

/*
 * Игровой поток, раз в кадр: пути звука, преграды, запуск голосов и расчётов.
 * Новые голоса начинают звучать после ближайшего update.
 */
D3S_API void d3s_engine_update(d3s_engine *e, float dt);

/* Передать движку текущее состояние сцены (снимок; сетка не копируется).
 * После изменения сцены вызвать снова. NULL — открытое пространство. */
D3S_API d3s_result d3s_engine_set_scene(d3s_engine *e, d3s_scene *s);

/* forward и up не обязаны быть нормированы. */
D3S_API void d3s_engine_set_listener(d3s_engine *e, d3s_vec3 position,
                                     d3s_vec3 forward, d3s_vec3 up);

/* Воздух: °C, %, кПа. По умолчанию 20 / 45 / 101.325. */
D3S_API void d3s_engine_set_air(d3s_engine *e, float temperature,
                                float humidity, float pressure);

D3S_API void d3s_engine_set_master(d3s_engine *e, float gain);
/* Баланс слоёв; 1.0 — физический уровень. */
D3S_API void d3s_engine_set_mix(d3s_engine *e, float direct, float reflections, float reverb);
D3S_API void d3s_engine_set_reverb(d3s_engine *e, d3s_reverb_mode mode);

/* ---------------- голоса ---------------- */

typedef uint32_t d3s_voice;     /* 0 — нет голоса; старые id безопасны */

/*
 * Потоковый источник. Вызывается в звуковом потоке: записать до frames кадров
 * (чередуя каналы) и вернуть, сколько записано. Меньше frames — конец звука.
 */
typedef uint32_t (*d3s_stream_fn)(void *user, float *out, uint32_t frames);

typedef struct d3s_voice_params {
  d3s_sound *sound;             /* либо sound, либо stream */
  d3s_stream_fn stream;         /* частота — как у движка */
  void *stream_user;
  uint32_t stream_channels;     /* 1 или 2 */

  d3s_vec3 position;
  float gain;                   /* 1 */
  float pitch;                  /* 1; не действует на stream */
  float reverb;                 /* 1: посыл этого голоса в поле */
  int loop;
  int flat;                     /* 1 — без пространства: музыка, интерфейс */
} d3s_voice_params;

D3S_API d3s_voice_params d3s_voice_params_default(void);

/* 0 — нет свободных голосов или неверные параметры. */
D3S_API d3s_voice d3s_voice_play(d3s_engine *e, const d3s_voice_params *p);
/* Источник замолкает, но звук, который уже в пути, долетает. */
D3S_API void d3s_voice_stop(d3s_engine *e, d3s_voice v);
D3S_API void d3s_voice_set_position(d3s_engine *e, d3s_voice v, d3s_vec3 position);
D3S_API void d3s_voice_set_gain(d3s_engine *e, d3s_voice v, float gain);
D3S_API void d3s_voice_set_pitch(d3s_engine *e, d3s_voice v, float pitch);
D3S_API void d3s_voice_set_paused(d3s_engine *e, d3s_voice v, int paused);
/* 1, пока источник сам издаёт звук (без хвоста). */
D3S_API int d3s_voice_is_playing(const d3s_engine *e, d3s_voice v);

typedef struct d3s_voice_info {
  float distance;               /* м */
  float delay;                  /* с, прямой путь */
  float bands[D3S_BANDS];       /* амплитуда прямого звука по полосам */
  float occlusion_db;           /* средние потери на преградах */
  int paths;                    /* прямой + отражения */
  int field_slot;               /* -1 — поле ещё не посчитано */
} d3s_voice_info;

D3S_API d3s_result d3s_voice_get_info(const d3s_engine *e, d3s_voice v, d3s_voice_info *info);

typedef struct d3s_stats {
  uint32_t voices;              /* занятые голоса, включая долетающие */
  uint32_t field_slots;         /* слоты с готовым полем */
  uint32_t sims_done;
  uint32_t sims_running;
  float sim_ms;                 /* последний прогон вместе со сборкой ИХ */
  float sim_ray_scale;          /* доля лучей от sim_rays под бюджет */
  float avg_bounces;
  float rt60[D3S_BANDS];        /* последнее посчитанное поле, с */
  float speed_of_sound;         /* м/с */
} d3s_stats;

D3S_API void d3s_engine_get_stats(const d3s_engine *e, d3s_stats *out);

#ifdef __cplusplus
}
#endif
#endif

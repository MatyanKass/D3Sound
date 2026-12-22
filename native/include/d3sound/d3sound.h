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
#define D3S_VERSION_MINOR 2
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

/*
 * Своя память вместо malloc и free. Вызвать до всех остальных функций; NULL
 * возвращает стандартную. Функции зовут и рабочие потоки, поэтому они обязаны
 * быть потокобезопасными; выравнивание — 16 байт.
 */
typedef void *(*d3s_alloc_fn)(size_t size, void *user);
typedef void (*d3s_free_fn)(void *p, void *user);
D3S_API void d3s_set_allocator(d3s_alloc_fn alloc, d3s_free_fn release, void *user);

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
  int group;             /* 0 — сам по себе. Части одного тела — в одной группе:
                            голос с той же группой своё тело не заслоняет */
} d3s_object;

/* Комната-коробка: центр пола в начале координат. */
typedef struct d3s_room {
  float width, depth, height;   /* по X, Z, Y */
  int walls, floor, ceiling;    /* материалы */
} d3s_room;

/*
 * Треугольники уровня. Данные копируются. Нормали (обход против часовой
 * стрелки) смотрят в воздух: по ним считаются стены на пути звука.
 */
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

/*
 * Измеренная голова: отклики ушей, снятые в тихой камере по кругу. С ней
 * прямой звук самых громких голосов слышен сверху, снизу и сзади так, как его
 * слышит настоящая голова; без неё направление даёт расчётная сфера.
 *
 * data — набор в формате D3HR (big-endian): uint32 0x44334852, версия 1,
 * частота 48000, отсчётов 16..256, направлений 4..10000; дальше на каждое
 * направление float азимут и возвышение в градусах (азимут растёт вправо),
 * отклик левого уха и правого. Данные копируются. Готовые наборы —
 * assets/hrtf. Разбор занимает около 0.2 с; его можно делать
 * в любом потоке. sample_rate — частота движка.
 */
typedef struct d3s_hrtf d3s_hrtf;
D3S_API d3s_result d3s_hrtf_create(const void *data, size_t size, uint32_t sample_rate, d3s_hrtf **out);
/* Можно вызвать сразу после d3s_engine_set_hrtf: движок держит свою ссылку. */
D3S_API void d3s_hrtf_destroy(d3s_hrtf *h);

typedef enum d3s_reverb_mode {
  D3S_REVERB_OFF = 0,
  D3S_REVERB_FDN,            /* дёшево: одна общая сеть задержек */
  D3S_REVERB_CONVOLUTION     /* симуляция поля и свёртка */
} d3s_reverb_mode;

typedef struct d3s_config {
  uint32_t sample_rate;       /* 48000 */
  uint32_t block_size;        /* 256; степень двойки, 64..1024 */
  uint32_t max_voices;        /* 256: сколько звуков можно запустить сразу */
  uint32_t active_voices;     /* 64: сколько самых важных из них считается
                                 полностью. Остальные идут молча и вступают с
                                 нужного места, когда становятся слышнее */
  uint32_t reflection_voices; /* 16: сколько самых громких голосов получают
                                 точные ранние отражения (только в комнате) */
  uint32_t measured_voices;   /* 32: сколько самых громких голосов слышны через
                                 измеренную голову, если она задана */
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
  int doppler;                /* 1; на ходу — d3s_engine_set_propagation */
} d3s_config;

D3S_API d3s_config d3s_config_default(void);

/* config == NULL — настройки по умолчанию. */
D3S_API d3s_result d3s_engine_create(const d3s_config *config, d3s_engine **out);
/* Перед вызовом остановите звуковой поток. */
D3S_API void d3s_engine_destroy(d3s_engine *e);

/*
 * Сменить число потоков, считающих поле, и бюджет одного расчёта на ходу.
 * 0 и 0 — расчёт прямо в update и результат, не зависящий от скорости машины.
 */
D3S_API d3s_result d3s_engine_set_workers(d3s_engine *e, uint32_t threads, float budget_ms);

/*
 * Измеренная голова; NULL — вернуться к расчётной. Менять можно на ходу, без
 * щелчка. Частота набора должна совпадать с частотой движка. Все заданные
 * наборы живут до d3s_engine_destroy.
 */
D3S_API d3s_result d3s_engine_set_hrtf(d3s_engine *e, d3s_hrtf *h);

/*
 * Звуковой поток: заполнить out чередующимся стерео, frames кадров (любое число).
 * out == NULL — прокрутить время без звука: голоса идут и кончаются в те же
 * моменты, но почти ничего не считается. Для игры без звукового устройства.
 */
D3S_API void d3s_engine_render(d3s_engine *e, float *out, uint32_t frames);

/*
 * Игровой поток, раз в кадр: пути звука, преграды, запуск голосов и расчётов.
 * Новые голоса начинают звучать после ближайшего update — все сразу, с одного
 * отсчёта, так что слои одного выстрела не разъедутся.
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
/*
 * delay — звук летит от источника со скоростью звука (0 — слышен сразу);
 * doppler — движение меняет высоту тона. Без delay нет и доплера.
 */
D3S_API void d3s_engine_set_propagation(d3s_engine *e, int delay, int doppler);
/* Тело слушателя: предметы этой группы его не заслоняют. 0 — нет. */
D3S_API void d3s_engine_set_listener_group(d3s_engine *e, int group);

/* Шины: общая громкость и пауза для музыки, речи, эффектов. */
#define D3S_BUSES 16
D3S_API void d3s_engine_set_bus_gain(d3s_engine *e, int bus, float gain);
/* Голоса шины замирают вместе со звуком в пути и продолжают с того же места. */
D3S_API void d3s_engine_set_bus_paused(d3s_engine *e, int bus, int paused);

/* ---------------- голоса ---------------- */

typedef uint32_t d3s_voice;     /* 0 — нет голоса; старые id безопасны */

/*
 * Потоковый источник. Вызывается в звуковом потоке: записать до frames кадров
 * (чередуя каналы) и вернуть, сколько записано. Меньше frames — конец звука.
 */
typedef uint32_t (*d3s_stream_fn)(void *user, float *out, uint32_t frames);

typedef enum d3s_directivity_kind {
  D3S_OMNI = 0,                 /* во все стороны */
  D3S_CARDIOID,                 /* голос, динамик: вперёд громче, сзади глуше */
  D3S_BEAM                      /* рупор: узкий луч */
} d3s_directivity_kind;

/* Начинайте с d3s_voice_params_default(). */
typedef struct d3s_voice_params {
  d3s_sound *sound;             /* либо sound, либо stream */
  d3s_stream_fn stream;
  void *stream_user;
  uint32_t stream_channels;     /* 1 или 2 */
  uint32_t stream_rate;         /* 0 — как у движка */

  d3s_vec3 position;
  float gain;                   /* 1 */
  float pitch;                  /* 1; от 0.01 до 16 */
  float reverb;                 /* 1: посыл этого голоса в поле */
  int loop;
  int flat;                     /* 1 — без пространства: музыка, интерфейс */

  float min_distance;           /* 0 — из настроек движка: ближе громкость не растёт */
  float max_distance;           /* 0 — без предела; иначе последние 20% пути сводят звук к нулю */
  d3s_directivity_kind directivity;
  d3s_vec3 forward;             /* куда направлен источник */
  int group;                    /* группа предметов — собственное тело источника; 0 — нет */
  int bus;                      /* 0..D3S_BUSES-1 */
  int priority;                 /* 128; 0..255, больше — важнее */
  uint64_t user;                /* вернётся в d3s_event */
} d3s_voice_params;

D3S_API d3s_voice_params d3s_voice_params_default(void);

/*
 * 0 — неверные параметры или все голоса заняты более важными. Когда мест нет,
 * уступает самый тихий из наименее важных, если новый важен не меньше; за 10 мс
 * уступить могут не больше 16 голосов, остальным новым вернётся 0.
 */
D3S_API d3s_voice d3s_voice_play(d3s_engine *e, const d3s_voice_params *p);
/* Источник замолкает, но звук, который уже в пути, долетает. */
D3S_API void d3s_voice_stop(d3s_engine *e, d3s_voice v);
/* Свести к нулю у самых ушей за seconds — вместе со звуком в пути. */
D3S_API void d3s_voice_fade_out(d3s_engine *e, d3s_voice v, float seconds);
D3S_API void d3s_voice_set_position(d3s_engine *e, d3s_voice v, d3s_vec3 position);
D3S_API void d3s_voice_set_gain(d3s_engine *e, d3s_voice v, float gain);
D3S_API void d3s_voice_set_pitch(d3s_engine *e, d3s_voice v, float pitch);
D3S_API void d3s_voice_set_reverb(d3s_engine *e, d3s_voice v, float reverb);
D3S_API void d3s_voice_set_direction(d3s_engine *e, d3s_voice v, d3s_vec3 forward);
D3S_API void d3s_voice_set_distances(d3s_engine *e, d3s_voice v, float min_distance, float max_distance);
D3S_API void d3s_voice_set_priority(d3s_engine *e, d3s_voice v, int priority);
D3S_API void d3s_voice_set_paused(d3s_engine *e, d3s_voice v, int paused);
/* 1, пока источник сам издаёт звук (без хвоста). */
D3S_API int d3s_voice_is_playing(const d3s_engine *e, d3s_voice v);

typedef enum d3s_end_reason {
  D3S_END_FINISHED = 0,         /* доиграл сам */
  D3S_END_STOPPED,              /* остановлен игрой */
  D3S_END_STOLEN                /* уступил место другому */
} d3s_end_reason;
typedef struct d3s_event { d3s_voice voice; d3s_end_reason reason; uint64_t user; } d3s_event;
/*
 * Ровно одно событие на голос, когда отзвучало всё, кроме реверберации.
 * Возвращает 1, пока события есть.
 */
D3S_API int d3s_engine_poll_event(d3s_engine *e, d3s_event *out);

typedef struct d3s_voice_info {
  float distance;               /* м */
  float delay;                  /* с, прямой путь */
  float bands[D3S_BANDS];       /* амплитуда прямого звука по полосам */
  float occlusion_db;           /* средние потери на преградах */
  int paths;                    /* прямой + отражения */
  int field_slot;               /* -1 — поле ещё не посчитано */
  int active;                   /* 1 — считается полностью, 0 — идёт молча */
  double played;                /* с, сколько исходного звука уже прочитано */
} d3s_voice_info;

D3S_API d3s_result d3s_voice_get_info(const d3s_engine *e, d3s_voice v, d3s_voice_info *info);

typedef struct d3s_stats {
  uint32_t voices;              /* занятые голоса, включая долетающие */
  uint32_t active_voices;       /* из них считаются полностью */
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

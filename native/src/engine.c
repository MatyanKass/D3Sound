/*
 * Движок: голоса, слоты поля, фоновые расчёты и звуковой поток.
 *
 * Обмен между потоками без блокировок в звуковом:
 *   голос  — параметры через тройной буфер, жизненный цикл через атомик state;
 *   слот   — новая ИХ через атомарный почтовый ящик, старые возвращаются
 *            игровому потоку кольцом (free в звуковом потоке не вызывается);
 *   расчёт — очередь под мьютексом, результат по атомику state задания.
 *
 * Голосов может быть больше, чем успевает посчитать звуковой поток. Полностью
 * считаются active_voices самых важных, остальные спят: у них идёт только
 * позиция в звуке, поэтому проснуться они могут с нужного места.
 */
#include "dsp.h"

#define FADE_SECONDS 0.35           /* переход к новой ИХ */
/* Между двумя update каждый слот отдаёт не больше двух ИХ, слотов до 64 —
   кольцо не переполнится. Степень двойки. */
#define RETIRE_SIZE 256
#define MIN_SIM_GAP 0.6             /* с между расчётами одного слота */
#define EAR_FADE 0.01               /* с: голос засыпает, просыпается, встаёт на паузу */
#define OCCLUSION_SMOOTH 0.05       /* с: звук не обрывается ступенькой на углу дома */
#define SPARE_VOICES 16             /* места, где дозвучивают вытесненные */
#define SEARCHES_FRESH 16           /* поисков обхода за кадр: для только что закрытых */
#define SEARCHES_UPDATE 4           /* и для уточнения старых */
#define SILENT_GAIN 1e-5f
#define DRIFT_URGENT 0.05           /* доля сферы, закрытая сдвинувшимся предметом: считать сразу */
#define DRIFT_WORTH 0.003           /* и та, ради которой стоит планового пересчёта */
#define STREAM_FRAMES 1024
#define INDEX_BITS 13
#define MAX_VOICES 4096

/* ------------------------------------------------------------------ */
/*  Звуковые данные                                                    */
/* ------------------------------------------------------------------ */

struct d3s_sound {
  d3s_atomic_int refs;
  int frames, channels, rate;
  float *data[3];                   /* левый, правый, моно-сведение */
};

d3s_sound *d3s_sound_create(const float *samples, uint32_t frames, uint32_t channels, uint32_t rate) {
  d3s_sound *s;
  uint32_t i;
  if (!samples || !frames || frames > 0x3fffffffu || channels < 1 || channels > 2 || rate < 1000 || rate > 768000) return NULL;
  s = (d3s_sound *)d3s_calloc(1, sizeof *s);
  if (!s) return NULL;
  s->data[0] = (float *)d3s_alloc((size_t)frames * (channels == 2 ? 3 : 1) * sizeof(float));
  if (!s->data[0]) { d3s_free(s); return NULL; }
  s->data[1] = channels == 2 ? s->data[0] + frames : s->data[0];
  s->data[2] = channels == 2 ? s->data[1] + frames : s->data[0];
  for (i = 0; i < frames * channels; i++) {
    float v = isfinite(samples[i]) ? samples[i] : 0;
    s->data[i % channels][i / channels] = v;
  }
  if (channels == 2) for (i = 0; i < frames; i++) s->data[2][i] = 0.5f * (s->data[0][i] + s->data[1][i]);
  s->refs.v = 1;
  s->frames = (int)frames;
  s->channels = (int)channels;
  s->rate = (int)rate;
  return s;
}

void d3s_sound_destroy(d3s_sound *s) {
  if (!s || d3s_add(&s->refs, -1) != 0) return;
  d3s_free(s->data[0]);
  d3s_free(s);
}

/* ------------------------------------------------------------------ */
/*  Структуры                                                          */
/* ------------------------------------------------------------------ */

enum {
  VOICE_FREE = 0,
  VOICE_NEW,                        /* игра: создан, ждёт update */
  VOICE_START,                      /* игра → звук: можно начинать */
  VOICE_PLAY,                       /* звук: источник звучит */
  VOICE_DRAIN,                      /* звук: источник молчит, долетают пути */
  VOICE_DONE                        /* звук → игра: можно освободить */
};

/* То, что игровой поток сообщает звуковому о голосе каждый кадр. */
typedef struct voice_msg {
  d3s_tap taps[D3S_TAPS];
  const d3s_hrtf *head;             /* NULL — расчётная голова */
  d3s_head_pick pick[D3S_TAP_IMAGE];
  int count;
  int active;                       /* 0 — спать */
  int slot;                         /* -1 — поля нет */
  float gain, field_gain, fdn_gain;
  float tail;                       /* с, сколько спящему голосу долетать */
  double pitch;
  double time;                      /* игровые часы */
} voice_msg;

typedef struct voice {
  d3s_atomic_int state, stop, paused;
  d3s_atomic_int cut;               /* биты float: за сколько секунд свести к нулю; < 0 — не надо */
  d3s_atomic_int played;            /* звук → игра: кадров источника прочитано */
  d3s_atomic_int box;               /* тройной буфер: индекс | 4, если новое */
  voice_msg msg[3];

  /* игровой поток */
  uint32_t generation, birth;
  int back;
  d3s_voice_params p;
  d3s_voice_info info;
  d3s_end_reason reason;
  int leaving;                      /* вытеснен: в счёт голосов не идёт */
  int active, heard;                /* считать полностью; уже считался */
  int slot;                         /* слот, к которому голос приписан */
  int send;                         /* слот, в который звучит: его поле уже готово */
  uint32_t send_generation;
  float loud;
  int chunks;                       /* сколько памяти нужно его линии задержки */
  double forward[3];
  double at[3], raw[3];             /* место после выноса из стены и до него */
  int at_structure;
  d3s_ignore ignore;
  double frozen;                    /* задержка прямого звука без доплера; < 0 — ещё нет */
  /* преграды: сглаженное состояние и найденные обходы */
  d3s_occlusion occ;
  d3s_bend bends[D3S_MAX_BENDS];
  int bend_count, bend_known, bend_asked, bend_granted, bend_scene;
  double bend_S[3], bend_L[3];

  /* игра пишет до START, потом звук только читает */
  int batch;

  /* звуковой поток */
  int front;
  double cursor;
  float level, field_level, fdn_level;   /* текущие усиления — для плавности */
  float ear, cut_gain, cut_step, cut_seen;   /* множители у самых ушей */
  double pitch, consumed;           /* consumed — кадров источника прочитано */
  int audio_slot, asleep, drain, held;
  float *stream;                    /* запас потокового источника для смены частоты */
  int stream_have, stream_end;
  d3s_spatializer spat;
} voice;

typedef struct job {
  d3s_atomic_int state;             /* 0 — свободно, 1 — в работе, 2 — готово */
  d3s_atomic_int cancel;
  uint32_t slot_generation;
  d3s_snapshot *scene;
  d3s_ignore ignore;
  double S[3];
  d3s_head head;
  d3s_air air;
  d3s_sim_params sim;
  uint32_t noise_seed;
  d3s_kernel *kernel;
  double rt60[D3S_BANDS], ms, avg_bounces;
  int ok;
  struct job *next;
} job;

typedef struct slot {
  /* игровой поток */
  uint32_t generation;              /* растёт, когда слот переезжает к другому источнику */
  int owner;                        /* голос, за которым едет слот; -1 — ничей */
  int used, ready;                  /* ready — поле посчитано для этого места */
  int simulated, sim_air;
  d3s_snapshot *sim_scene;          /* с какой сценой считалось последнее поле */
  int seq, first_seq;               /* номер последней ИХ и первой для этого места */
  double pos[3], sim_pos[3], sim_head[3], sim_forward[3], sim_at;
  float loud;
  double drift;                     /* насколько с тех пор сдвинулись предметы */
  job job;
  /* игра → звук */
  d3s_atomic_ptr inbox;
  /* звук → игра */
  d3s_atomic_int audible_seq, idle; /* какая ИХ звучит в полную силу; свёртка пуста */
  /* звуковой поток */
  d3s_convolver conv;
  float *input;
  int has_input;
} slot;

typedef struct bus {
  d3s_atomic_int gain, paused;
  float wanted;                     /* игровой поток: та же громкость числом */
  float from, to;                   /* звуковой: в начале и в конце блока */
  int hold;
} bus;

typedef struct { int priority; float loud; int index; } rank;

struct d3s_engine {
  d3s_config cfg;
  double fs;
  int block;

  /* игровой поток */
  d3s_air air;
  int air_version;
  d3s_hrtf *hrtf, **hrtfs;          /* нынешняя голова и все, что были: их может дочитывать звук */
  int hrtf_count;
  double listener[3];               /* как задано игрой; head.pos — вынесенное из стены */
  int listener_group;
  d3s_head head;
  d3s_snapshot *scene;
  int scene_version;
  float mix_direct, mix_reflections;
  d3s_reverb_mode reverb;
  int delay_on, doppler_on;
  double time, rt60[D3S_BANDS];
  int sims_done;
  double sim_ms, ray_scale, avg_bounces;
  uint32_t sim_seed, births;
  int batch, search_from, fresh_left, drift_slot;
  rank *order;
  d3s_event *events;                /* кольцо: по событию на голос */
  int event_r, event_count, event_cap;

  voice *voices;
  int voice_count;                  /* вместе с запасными местами */
  slot *slots;
  int slot_count;
  d3s_conv_plan plan;
  d3s_pool pool;

  /* рабочие потоки */
  d3s_thread *threads;
  int thread_count, quit;
  d3s_mutex lock;
  d3s_cond wake;
  int lock_ready;
  job *queue_head, *queue_tail;

  /* звук → игра: отслужившие ИХ */
  d3s_kernel *retired[RETIRE_SIZE];
  d3s_atomic_int retire_w, retire_r;

  /* игра → звук */
  bus buses[D3S_BUSES];
  d3s_atomic_int commit;            /* голоса этой и прежних партий могут начинать */
  d3s_atomic_int master, mix_reverb;   /* биты float */
  struct { double delays[D3S_FDN_LINES], rt60, predelay; } fdn_msg[3];
  int fdn_scene, fdn_measured;     /* для какой сцены и места измерено помещение */
  double fdn_at[3];
  float fdn_kept;
  d3s_atomic_int fdn_box;
  int fdn_back;

  /* звуковой поток */
  int commit_seen;
  int fdn_front;
  d3s_fdn fdn;
  d3s_limiter limiter;
  float master_level, reverb_level;
  int fdn_tail;                     /* сколько ещё блоков хвосту звучать */
  float *left, *right, *mono, *side, *ear_l, *ear_r, *fdn_in, *stream;
  int ready;                        /* отсчётов осталось в left/right */
};

static int32_t float_bits(float v) { int32_t i; memcpy(&i, &v, 4); return i; }
static float bits_float(int32_t i) { float v; memcpy(&v, &i, 4); return v; }
static void to_array(d3s_vec3 v, double out[3]) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }
static int finite3(d3s_vec3 v) { return isfinite(v.x) && isfinite(v.y) && isfinite(v.z); }
static float finite_gain(float g) { return isfinite(g) && g > 0 ? D3S_MIN(g, 1000.0f) : 0; }

static double dist2(const double a[3], const double b[3]) {
  double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
  return x * x + y * y + z * z;
}

/* ------------------------------------------------------------------ */
/*  Расчёт поля                                                        */
/* ------------------------------------------------------------------ */

static void job_run(d3s_engine *e, job *j) {
  d3s_field field;
  d3s_ir ir;
  double t = d3s_now_ms();
  j->ok = 0;
  j->kernel = NULL;
  if (d3s_simulate(j->scene, &j->ignore, j->S, j->head.pos, &j->air, &j->sim, &j->cancel, &field) == D3S_OK) {
    if (!d3s_load(&j->cancel)
        && d3s_ir_build(&field, &j->head, j->air.c, e->fs, j->sim.seconds, j->noise_seed, &ir) == D3S_OK) {
      j->kernel = d3s_kernel_create(&e->plan, ir.left, ir.right, ir.empty ? 0 : ir.length);
      j->ok = j->kernel != NULL;
      d3s_ir_free(&ir);
    }
    memcpy(j->rt60, field.rt60, sizeof j->rt60);
    j->avg_bounces = field.avg_bounces;
    d3s_field_free(&field);
  }
  j->ms = d3s_now_ms() - t;
  d3s_store(&j->state, 2);
}

static void worker(void *arg) {
  d3s_engine *e = (d3s_engine *)arg;
  for (;;) {
    job *j;
    d3s_mutex_lock(&e->lock);
    while (!e->quit && !e->queue_head) d3s_cond_wait(&e->wake, &e->lock);
    if (e->quit) { d3s_mutex_unlock(&e->lock); return; }
    j = e->queue_head;
    e->queue_head = j->next;
    if (!e->queue_head) e->queue_tail = NULL;
    d3s_mutex_unlock(&e->lock);
    job_run(e, j);
  }
}

static void job_submit(d3s_engine *e, job *j) {
  d3s_store(&j->state, 1);
  if (!e->thread_count) { job_run(e, j); return; }
  d3s_mutex_lock(&e->lock);
  j->next = NULL;
  if (e->queue_tail) e->queue_tail->next = j;
  else e->queue_head = j;
  e->queue_tail = j;
  d3s_mutex_unlock(&e->lock);
  d3s_cond_signal(&e->wake);
}

/* Рабочие доделывают начатое; что осталось в очереди, ждёт новых рабочих. */
static void stop_workers(d3s_engine *e) {
  int i;
  if (!e->threads) return;
  d3s_mutex_lock(&e->lock);
  e->quit = 1;
  d3s_mutex_unlock(&e->lock);
  d3s_cond_broadcast(&e->wake);
  for (i = 0; i < e->thread_count; i++) d3s_thread_join(&e->threads[i]);
  d3s_free(e->threads);
  e->threads = NULL;
  e->thread_count = e->quit = 0;
}

d3s_result d3s_engine_set_workers(d3s_engine *e, uint32_t threads, float budget_ms) {
  d3s_result result = D3S_OK;
  if (!e || threads > 64 || !(budget_ms >= 0) || !isfinite(budget_ms)) return D3S_ERR_ARGUMENT;
  stop_workers(e);
  e->cfg.sim_budget_ms = budget_ms;
  if (budget_ms == 0) e->ray_scale = 1;
  if (threads && e->slot_count) {
    if (!e->lock_ready) {
      if (d3s_mutex_init(&e->lock)) return D3S_ERR_THREAD;
      if (d3s_cond_init(&e->wake)) { d3s_mutex_destroy(&e->lock); return D3S_ERR_THREAD; }
      e->lock_ready = 1;
    }
    e->threads = (d3s_thread *)d3s_calloc(threads, sizeof *e->threads);
    if (!e->threads) result = D3S_ERR_MEMORY;
    while (result == D3S_OK && e->thread_count < (int)threads) {
      if (d3s_thread_start(&e->threads[e->thread_count], worker, e)) result = D3S_ERR_THREAD;
      else e->thread_count++;
    }
    if (result != D3S_OK) stop_workers(e);
  }
  if (!e->thread_count) {                     /* без рабочих очередь разбирать некому */
    job *j = e->queue_head;
    e->queue_head = e->queue_tail = NULL;
    while (j) { job *next = j->next; job_run(e, j); j = next; }
  }
  return result;
}

/* Забрать готовые расчёты и отдать ИХ звуковому потоку. */
static void collect_jobs(d3s_engine *e) {
  int i;
  for (i = 0; i < e->slot_count; i++) {
    slot *s = &e->slots[i];
    job *j = &s->job;
    if (d3s_load(&j->state) != 2) continue;
    d3s_snapshot_release(j->scene);
    j->scene = NULL;
    if (j->ok && j->slot_generation == s->generation) {
      j->kernel->seq = ++s->seq;
      if (!s->ready) s->first_seq = s->seq;
      /* если звуковой поток не успел забрать прошлую ИХ — она уже не нужна */
      d3s_kernel_free((d3s_kernel *)d3s_swap_ptr(&s->inbox, j->kernel));
      s->ready = 1;
      memcpy(e->rt60, j->rt60, sizeof e->rt60);
      e->avg_bounces = j->avg_bounces;
      e->sim_ms = j->ms;
      e->sims_done++;
      if (e->cfg.sim_budget_ms > 0 && j->ms > 0) {
        double want = d3s_clamp(e->ray_scale * e->cfg.sim_budget_ms / j->ms, 0.15, 1);
        e->ray_scale += (want - e->ray_scale) * 0.5;
      }
    } else {
      d3s_kernel_free(j->kernel);
      if (!j->ok) s->simulated = 0;       /* не вышло — попробуем снова */
    }
    j->kernel = NULL;
    d3s_store(&j->state, 0);
  }
}

static void free_retired(d3s_engine *e) {
  int r = d3s_load(&e->retire_r), w = d3s_load(&e->retire_w);
  for (; r != w; r = (r + 1) & (RETIRE_SIZE - 1)) d3s_kernel_free(e->retired[r]);
  d3s_store(&e->retire_r, r);
}

/* ------------------------------------------------------------------ */
/*  Создание                                                           */
/* ------------------------------------------------------------------ */

const char *d3s_version(void) { return "0.2.0"; }

const char *d3s_result_string(d3s_result r) {
  switch (r) {
    case D3S_OK: return "ok";
    case D3S_ERR_ARGUMENT: return "invalid argument";
    case D3S_ERR_MEMORY: return "out of memory";
    case D3S_ERR_THREAD: return "cannot start thread";
    default: return "unknown error";
  }
}

d3s_config d3s_config_default(void) {
  d3s_config c;
  memset(&c, 0, sizeof c);
  c.sample_rate = 48000;
  c.block_size = 256;
  c.max_voices = 256;
  c.active_voices = 64;
  c.reflection_voices = 16;
  c.measured_voices = 32;
  c.reflection_order = 2;
  c.field_slots = 8;
  c.field_merge_radius = 1.5f;
  c.max_path_seconds = 1.5f;
  c.worker_threads = 2;
  c.sim_rays = 1024;
  c.sim_seconds = 2.5f;
  c.sim_interval = 3;
  c.sim_move_threshold = 0.6f;
  c.sim_budget_ms = 100;
  c.head_radius = 0.0875f;
  c.min_distance = 0.3f;
  c.doppler = 1;
  return c;
}

/* Проверки записаны как !(…), чтобы NaN тоже отсеивался. */
static int config_ok(const d3s_config *c) {
  if (c->sample_rate < 8000 || c->sample_rate > 192000) return 0;
  if (c->block_size < 64 || c->block_size > D3S_MAX_BLOCK || (c->block_size & (c->block_size - 1))) return 0;
  if (c->max_voices < 1 || c->max_voices > MAX_VOICES || c->active_voices < 1) return 0;
  if (c->field_slots > 64 || c->worker_threads > 64) return 0;
  if (c->sim_rays < 16 || c->sim_rays > 1000000 || c->reflection_order > 2) return 0;
  if (!(c->sim_seconds >= 0.1f && c->sim_seconds <= 20) || !(c->max_path_seconds >= 0.05f && c->max_path_seconds <= 20)) return 0;
  if (!(c->head_radius >= 0.03f && c->head_radius <= 1) || !(c->min_distance >= 0.01f && c->min_distance <= 100)) return 0;
  if (!(c->field_merge_radius >= 0) || !(c->sim_interval >= 0) || !(c->sim_move_threshold >= 0) || !(c->sim_budget_ms >= 0)) return 0;
  return 1;
}

d3s_result d3s_engine_create(const d3s_config *config, d3s_engine **out) {
  const double fwd[3] = {0, 0, -1}, up[3] = {0, 1, 0};
  d3s_config c = config ? *config : d3s_config_default();
  d3s_engine *e;
  int i, b, fade, total, lines;
  if (!out) return D3S_ERR_ARGUMENT;
  *out = NULL;
  if (!config_ok(&c)) return D3S_ERR_ARGUMENT;
  c.active_voices = D3S_MIN(c.active_voices, c.max_voices);
  e = (d3s_engine *)d3s_calloc(1, sizeof *e);
  if (!e) return D3S_ERR_MEMORY;
  e->cfg = c;
  e->fs = c.sample_rate;
  e->block = b = (int)c.block_size;
  e->mix_direct = e->mix_reflections = 1;
  e->reverb = D3S_REVERB_CONVOLUTION;
  e->delay_on = 1;
  e->doppler_on = c.doppler != 0;
  e->ray_scale = 1;
  d3s_store(&e->master, float_bits(1));
  d3s_store(&e->mix_reverb, float_bits(1));
  e->master_level = e->reverb_level = 1;
  d3s_store(&e->fdn_box, 1);
  e->fdn_back = 2;
  for (i = 0; i < D3S_BUSES; i++) {
    e->buses[i].wanted = e->buses[i].from = e->buses[i].to = 1;
    d3s_store(&e->buses[i].gain, float_bits(1));
  }
  e->head.radius = c.head_radius;
  d3s_head_orient(&e->head, fwd, up);
  d3s_air_init(&e->air, 20, 45, 101.325);
  d3s_sinc_init();
  d3s_limiter_init(&e->limiter, e->fs);

  total = (int)c.max_voices + SPARE_VOICES;
  e->event_cap = total * 4;
  e->scene = d3s_snapshot_create(NULL);
  e->voices = (voice *)d3s_calloc((size_t)total, sizeof *e->voices);
  e->order = (rank *)d3s_alloc((size_t)total * sizeof *e->order);
  e->events = (d3s_event *)d3s_alloc((size_t)e->event_cap * sizeof *e->events);
  e->slots = (slot *)d3s_calloc(D3S_MAX(1u, c.field_slots), sizeof *e->slots);
  e->left = (float *)d3s_calloc((size_t)b * 9, sizeof(float));
  if (!e->scene || !e->voices || !e->order || !e->events || !e->slots || !e->left) goto no_memory;
  e->right = e->left + b;
  e->mono = e->right + b;
  e->side = e->mono + b;
  e->ear_l = e->side + b;
  e->ear_r = e->ear_l + b;
  e->fdn_in = e->ear_r + b;
  e->stream = e->fdn_in + b;                /* два канала */
  if (!d3s_fdn_init(&e->fdn, e->fs)) goto no_memory;
  if (!d3s_conv_plan_init(&e->plan, b, (int)ceil(c.sim_seconds * e->fs))) goto no_memory;

  /* кроме считаемых голосов линии держат и те, что в этот миг затихают */
  lines = D3S_MIN(total, (int)c.active_voices * 2 + SPARE_VOICES);
  if (!d3s_pool_init(&e->pool, lines * (d3s_spat_chunks(e->fs, c.max_path_seconds, b) + D3S_TAP_IMAGE))) goto no_memory;
  for (i = 0; i < total; i++) {
    e->voice_count = i + 1;
    if (!d3s_spat_init(&e->voices[i].spat, &e->pool, e->fs, c.max_path_seconds)) goto no_memory;
  }
  fade = (int)(FADE_SECONDS * e->fs / (b * D3S_TAIL_RATIO) + 0.5);
  for (i = 0; i < (int)c.field_slots; i++) {
    e->slot_count = i + 1;
    e->slots[i].owner = -1;
    /* слоты начинают период вразнобой, чтобы их БПФ не совпадали */
    if (!d3s_conv_init(&e->slots[i].conv, &e->plan, i * 5, fade)) goto no_memory;
    d3s_store(&e->slots[i].idle, 1);
    e->slots[i].input = (float *)d3s_calloc((size_t)b, sizeof(float));
    if (!e->slots[i].input) goto no_memory;
  }

  if (c.worker_threads) {
    const d3s_result r = d3s_engine_set_workers(e, c.worker_threads, c.sim_budget_ms);
    if (r != D3S_OK) { d3s_engine_destroy(e); return r; }
  }
  *out = e;
  return D3S_OK;

no_memory:
  d3s_engine_destroy(e);
  return D3S_ERR_MEMORY;
}

void d3s_engine_destroy(d3s_engine *e) {
  int i;
  if (!e) return;
  for (i = 0; i < e->slot_count; i++) d3s_store(&e->slots[i].job.cancel, 1);
  stop_workers(e);
  if (e->lock_ready) {
    d3s_cond_destroy(&e->wake);
    d3s_mutex_destroy(&e->lock);
  }
  for (i = 0; i < e->slot_count; i++) {
    slot *s = &e->slots[i];
    d3s_snapshot_release(s->job.scene);
    d3s_snapshot_release(s->sim_scene);
    d3s_kernel_free(s->job.kernel);
    d3s_kernel_free((d3s_kernel *)d3s_swap_ptr(&s->inbox, NULL));
    d3s_conv_free(&s->conv);
    d3s_free(s->input);
  }
  free_retired(e);
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    if (d3s_load(&v->state) != VOICE_FREE) d3s_sound_destroy(v->p.sound);
    d3s_free(v->stream);
    d3s_spat_free(&v->spat);
  }
  for (i = 0; i < e->hrtf_count; i++) d3s_hrtf_destroy(e->hrtfs[i]);
  d3s_free(e->hrtfs);
  d3s_pool_free(&e->pool);
  d3s_conv_plan_free(&e->plan);
  d3s_fdn_free(&e->fdn);
  d3s_snapshot_release(e->scene);
  d3s_free(e->voices);
  d3s_free(e->order);
  d3s_free(e->events);
  d3s_free(e->slots);
  d3s_free(e->left);
  d3s_free(e);
}

/* ------------------------------------------------------------------ */
/*  Настройки                                                          */
/* ------------------------------------------------------------------ */

d3s_result d3s_engine_set_hrtf(d3s_engine *e, d3s_hrtf *h) {
  int i;
  if (!e || (h && d3s_hrtf_rate(h) != e->fs)) return D3S_ERR_ARGUMENT;
  for (i = 0; h && i < e->hrtf_count && e->hrtfs[i] != h; i++) {}
  if (h && i == e->hrtf_count) {
    d3s_hrtf **list = (d3s_hrtf **)d3s_alloc((size_t)(i + 1) * sizeof *list);
    if (!list) return D3S_ERR_MEMORY;
    if (i) memcpy(list, e->hrtfs, (size_t)i * sizeof *list);
    d3s_free(e->hrtfs);
    d3s_hrtf_keep(h);
    list[i] = h;
    e->hrtfs = list;
    e->hrtf_count = i + 1;
  }
  e->hrtf = h;
  return D3S_OK;
}

d3s_result d3s_engine_set_scene(d3s_engine *e, d3s_scene *s) {
  d3s_snapshot *n;
  if (!e) return D3S_ERR_ARGUMENT;
  if (s) { n = d3s_scene_snapshot(s); d3s_snapshot_retain(n); }
  else n = d3s_snapshot_create(NULL);
  if (!n) return D3S_ERR_MEMORY;
  if (n == e->scene) { d3s_snapshot_release(n); return D3S_OK; }   /* ничего не менялось */
  d3s_snapshot_release(e->scene);
  e->scene = n;
  e->scene_version++;
  return D3S_OK;
}

void d3s_engine_set_listener(d3s_engine *e, d3s_vec3 position, d3s_vec3 forward, d3s_vec3 up) {
  double f[3], u[3];
  if (!e || !finite3(position) || !finite3(forward) || !finite3(up)) return;
  to_array(position, e->listener);
  to_array(forward, f);
  to_array(up, u);
  d3s_head_orient(&e->head, f, u);
}

void d3s_engine_set_listener_group(d3s_engine *e, int group) { if (e) e->listener_group = group; }

void d3s_engine_set_air(d3s_engine *e, float temperature, float humidity, float pressure) {
  if (!e || !isfinite(temperature) || !isfinite(humidity) || !isfinite(pressure)) return;
  d3s_air_init(&e->air, temperature, humidity, pressure);
  e->air_version++;                  /* поле тоже изменилось */
}

void d3s_engine_set_master(d3s_engine *e, float gain) {
  if (e) d3s_store(&e->master, float_bits(finite_gain(gain)));
}

void d3s_engine_set_mix(d3s_engine *e, float direct, float reflections, float reverb) {
  if (!e) return;
  e->mix_direct = finite_gain(direct);
  e->mix_reflections = finite_gain(reflections);
  d3s_store(&e->mix_reverb, float_bits(finite_gain(reverb)));
}

void d3s_engine_set_reverb(d3s_engine *e, d3s_reverb_mode mode) { if (e) e->reverb = mode; }

void d3s_engine_set_propagation(d3s_engine *e, int delay, int doppler) {
  if (!e) return;
  e->delay_on = delay != 0;
  e->doppler_on = doppler != 0;
}

void d3s_engine_set_bus_gain(d3s_engine *e, int index, float gain) {
  if (!e || index < 0 || index >= D3S_BUSES) return;
  e->buses[index].wanted = finite_gain(gain);
  d3s_store(&e->buses[index].gain, float_bits(e->buses[index].wanted));
}

void d3s_engine_set_bus_paused(d3s_engine *e, int index, int paused) {
  if (e && index >= 0 && index < D3S_BUSES) d3s_store(&e->buses[index].paused, paused != 0);
}

/* ------------------------------------------------------------------ */
/*  Голоса                                                             */
/* ------------------------------------------------------------------ */

static d3s_voice voice_id(const d3s_engine *e, const voice *v) {
  return (v->generation << INDEX_BITS) | (uint32_t)(v - e->voices);
}

static voice *voice_get(const d3s_engine *e, d3s_voice id) {
  uint32_t index = id & ((1u << INDEX_BITS) - 1), generation = id >> INDEX_BITS;
  voice *v;
  if (!e || !generation || index >= (uint32_t)e->voice_count) return NULL;
  v = &e->voices[index];
  return v->generation == generation && d3s_load(&v->state) != VOICE_FREE ? v : NULL;
}

d3s_voice_params d3s_voice_params_default(void) {
  d3s_voice_params p;
  memset(&p, 0, sizeof p);
  p.gain = p.pitch = p.reverb = 1;
  p.stream_channels = 1;
  p.forward.z = -1;
  p.priority = 128;
  return p;
}

static float clamp_pitch(float p) { return isfinite(p) ? (float)d3s_clamp(p, 0.01, 16) : 1; }
static float clamp_distance(float d) { return isfinite(d) && d > 0 ? d : 0; }

static void set_forward(voice *v, d3s_vec3 forward) {
  const double zero[3] = {0, 0, 0};
  double f[3], u[3];
  if (!finite3(forward)) return;
  to_array(forward, f);
  if (d3s_segment(zero, f, u) > 1e-9) memcpy(v->forward, u, sizeof u);
}

/* Спад громкости у max_distance: последние 20% пути. */
static double rolloff(const voice *v, double distance) {
  const double limit = v->p.max_distance;
  double t;
  if (limit <= 0) return 1;
  t = d3s_clamp((limit - distance) / (limit * 0.2), 0, 1);
  return t * t * (3 - 2 * t);
}

static double min_distance(const d3s_engine *e, const voice *v) {
  return v->p.min_distance > 0 ? v->p.min_distance : e->cfg.min_distance;
}

static float loudness(const d3s_engine *e, const voice *v) {
  const float gain = v->p.gain * e->buses[v->p.bus].wanted;
  double p[3], d;
  if (v->p.flat) return gain;
  to_array(v->p.position, p);
  d = sqrt(dist2(p, e->listener));
  return (float)(gain * rolloff(v, d) / D3S_MAX(min_distance(e, v), d));
}

/* Освободить место и сообщить игре. */
static void voice_finish(d3s_engine *e, voice *v) {
  d3s_event *q = &e->events[(e->event_r + e->event_count) % e->event_cap];
  q->voice = voice_id(e, v);
  q->reason = v->reason;
  q->user = v->p.user;
  if (e->event_count < e->event_cap) e->event_count++;
  else e->event_r = (e->event_r + 1) % e->event_cap;    /* игра не читает: старые теряются */
  d3s_sound_destroy(v->p.sound);
  v->p.sound = NULL;
  d3s_free(v->stream);
  v->stream = NULL;
  d3s_store(&v->state, VOICE_FREE);
}

static void voice_leave(d3s_engine *e, voice *v, d3s_end_reason reason, float seconds) {
  if (d3s_load(&v->state) == VOICE_NEW) { v->reason = reason; voice_finish(e, v); return; }
  if (d3s_load(&v->state) <= VOICE_PLAY && !d3s_load(&v->stop)) v->reason = reason;
  d3s_store(&v->cut, float_bits(seconds));
}

d3s_voice d3s_voice_play(d3s_engine *e, const d3s_voice_params *p) {
  voice *v = NULL, *victim = NULL;
  int i, used = 0;
  if (!e || !p || (!p->sound) == (!p->stream) || !finite3(p->position)) return 0;
  if (p->stream && (p->stream_channels < 1 || p->stream_channels > 2)) return 0;
  if (p->stream && p->stream_rate && (p->stream_rate < 1000 || p->stream_rate > 768000)) return 0;
  if (p->bus < 0 || p->bus >= D3S_BUSES || (unsigned)p->directivity > D3S_BEAM) return 0;
  for (i = 0; i < e->voice_count; i++) {
    voice *q = &e->voices[i];
    if (d3s_load(&q->state) == VOICE_DONE) voice_finish(e, q);   /* отзвучал после последнего update */
    if (d3s_load(&q->state) == VOICE_FREE) { if (!v) v = q; continue; }
    if (q->leaving) continue;
    used++;
    q->loud = loudness(e, q);
    if (!victim || q->p.priority < victim->p.priority || (q->p.priority == victim->p.priority
        && (q->loud < victim->loud || (q->loud == victim->loud && (int32_t)(q->birth - victim->birth) < 0)))) victim = q;
  }
  if (used >= (int)e->cfg.max_voices) {
    if (!victim || victim->p.priority > (int)d3s_clamp(p->priority, 0, 255)) return 0;
    if (!v && d3s_load(&victim->state) != VOICE_NEW) return 0;    /* запасные места ещё дозвучивают */
    if (!v) v = victim;
    victim->leaving = 1;
    voice_leave(e, victim, D3S_END_STOLEN, EAR_FADE);
  }
  if (!v) return 0;

  v->stream = NULL;
  if (p->stream) {
    v->stream = (float *)d3s_calloc((size_t)STREAM_FRAMES * p->stream_channels, sizeof(float));
    if (!v->stream) return 0;
  }
  v->generation = (v->generation + 1) & ((1u << (32 - INDEX_BITS)) - 1);
  if (!v->generation) v->generation = 1;
  v->birth = ++e->births;
  v->p = *p;
  v->p.gain = finite_gain(p->gain);
  v->p.reverb = finite_gain(p->reverb);
  v->p.pitch = clamp_pitch(p->pitch);
  v->p.min_distance = clamp_distance(p->min_distance);
  v->p.max_distance = clamp_distance(p->max_distance);
  v->p.priority = (int)d3s_clamp(p->priority, 0, 255);
  if (p->sound) d3s_add(&p->sound->refs, 1);
  v->forward[0] = v->forward[1] = 0;
  v->forward[2] = -1;
  set_forward(v, p->forward);
  v->slot = v->send = -1;
  v->reason = D3S_END_FINISHED;
  v->leaving = v->active = v->heard = 0;
  v->chunks = 0;
  v->at_structure = -1;
  v->frozen = -1;
  v->bend_count = v->bend_known = v->bend_asked = v->bend_granted = 0;
  memset(&v->occ, 0, sizeof v->occ);
  memset(&v->info, 0, sizeof v->info);
  v->info.field_slot = -1;
  d3s_store(&v->box, 1);             /* звуковой поток голос ещё не трогает */
  v->back = 0;
  v->front = 2;
  d3s_store(&v->stop, 0);
  d3s_store(&v->paused, 0);
  d3s_store(&v->cut, float_bits(-1));
  d3s_store(&v->played, 0);
  d3s_store(&v->state, VOICE_NEW);
  return voice_id(e, v);
}

void d3s_voice_stop(d3s_engine *e, d3s_voice id) {
  voice *v = voice_get(e, id);
  if (!v) return;
  if (d3s_load(&v->state) == VOICE_NEW) { voice_leave(e, v, D3S_END_STOPPED, 0); return; }   /* ещё не звучал */
  if (d3s_voice_is_playing(e, id)) v->reason = D3S_END_STOPPED;
  d3s_store(&v->stop, 1);
}

void d3s_voice_fade_out(d3s_engine *e, d3s_voice id, float seconds) {
  voice *v = voice_get(e, id);
  if (v && !v->leaving) voice_leave(e, v, D3S_END_STOPPED, isfinite(seconds) && seconds > 0 ? D3S_MIN(seconds, 600.0f) : 0);
}

void d3s_voice_set_position(d3s_engine *e, d3s_voice id, d3s_vec3 position) {
  voice *v = voice_get(e, id);
  if (v && finite3(position)) v->p.position = position;
}

void d3s_voice_set_direction(d3s_engine *e, d3s_voice id, d3s_vec3 forward) {
  voice *v = voice_get(e, id);
  if (v) set_forward(v, forward);
}

void d3s_voice_set_gain(d3s_engine *e, d3s_voice id, float gain) {
  voice *v = voice_get(e, id);
  if (v) v->p.gain = finite_gain(gain);
}

void d3s_voice_set_pitch(d3s_engine *e, d3s_voice id, float pitch) {
  voice *v = voice_get(e, id);
  if (v) v->p.pitch = clamp_pitch(pitch);
}

void d3s_voice_set_reverb(d3s_engine *e, d3s_voice id, float reverb) {
  voice *v = voice_get(e, id);
  if (v) v->p.reverb = finite_gain(reverb);
}

void d3s_voice_set_distances(d3s_engine *e, d3s_voice id, float nearest, float farthest) {
  voice *v = voice_get(e, id);
  if (!v) return;
  v->p.min_distance = clamp_distance(nearest);
  v->p.max_distance = clamp_distance(farthest);
}

void d3s_voice_set_priority(d3s_engine *e, d3s_voice id, int priority) {
  voice *v = voice_get(e, id);
  if (v) v->p.priority = (int)d3s_clamp(priority, 0, 255);
}

void d3s_voice_set_paused(d3s_engine *e, d3s_voice id, int paused) {
  voice *v = voice_get(e, id);
  if (v) d3s_store(&v->paused, paused != 0);
}

int d3s_voice_is_playing(const d3s_engine *e, d3s_voice id) {
  voice *v = voice_get(e, id);
  return v && !d3s_load(&v->stop) && bits_float(d3s_load(&v->cut)) < 0 && d3s_load(&v->state) <= VOICE_PLAY;
}

d3s_result d3s_voice_get_info(const d3s_engine *e, d3s_voice id, d3s_voice_info *info) {
  voice *v = voice_get(e, id);
  if (!v || !info) return D3S_ERR_ARGUMENT;
  *info = v->info;
  info->active = v->active;
  info->played = (double)d3s_load(&v->played) / (v->p.sound ? (double)v->p.sound->rate : v->p.stream_rate ? v->p.stream_rate : e->fs);
  return D3S_OK;
}

int d3s_engine_poll_event(d3s_engine *e, d3s_event *out) {
  int i;
  if (!e || !out) return 0;
  /* отзвучавшие после последнего update */
  for (i = 0; i < e->voice_count && !e->event_count; i++) {
    if (d3s_load(&e->voices[i].state) == VOICE_DONE) voice_finish(e, &e->voices[i]);
  }
  if (!e->event_count) return 0;
  *out = e->events[e->event_r];
  e->event_r = (e->event_r + 1) % e->event_cap;
  e->event_count--;
  return 1;
}

void d3s_engine_get_stats(const d3s_engine *e, d3s_stats *out) {
  int i;
  if (!e || !out) return;
  memset(out, 0, sizeof *out);
  for (i = 0; i < e->voice_count; i++) {
    const int live = d3s_load(&e->voices[i].state) != VOICE_FREE;
    out->voices += live;
    out->active_voices += live && e->voices[i].active;
  }
  for (i = 0; i < e->slot_count; i++) {
    out->field_slots += e->slots[i].ready != 0;
    out->sims_running += d3s_load(&e->slots[i].job.state) == 1;
  }
  out->sims_done = (uint32_t)e->sims_done;
  out->sim_ms = (float)e->sim_ms;
  out->sim_ray_scale = (float)e->ray_scale;
  out->avg_bounces = (float)e->avg_bounces;
  for (i = 0; i < D3S_BANDS; i++) out->rt60[i] = (float)e->rt60[i];
  out->speed_of_sound = (float)e->air.c;
}

/* ------------------------------------------------------------------ */
/*  Кадр игры                                                          */
/* ------------------------------------------------------------------ */

static int by_rank(const void *a, const void *b) {
  const rank *x = (const rank *)a, *y = (const rank *)b;
  if (x->priority != y->priority) return x->priority > y->priority ? -1 : 1;
  if (x->loud != y->loud) return x->loud > y->loud ? -1 : 1;
  return x->index < y->index ? -1 : 1;
}

/* Освободить отзвучавшие голоса, остальные расставить по важности и решить,
   какие считать полностью. Возвращает, сколько голосов в e->order. */
static int rank_voices(d3s_engine *e) {
  int i, n = 0, room = (int)e->cfg.active_voices;
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    const int state = d3s_load(&v->state);
    if (state == VOICE_FREE) continue;
    if (state == VOICE_DONE) { voice_finish(e, v); continue; }
    if (v->leaving) continue;            /* дозвучит с тем, что есть */
    v->loud = loudness(e, v);
    e->order[n].priority = v->p.priority;
    /* уже звучащий голос уступает место не сразу: иначе равные менялись бы каждый кадр */
    e->order[n].loud = v->active ? v->loud * 1.2f : v->loud;
    e->order[n++].index = i;
  }
  qsort(e->order, (size_t)n, sizeof *e->order, by_rank);
  for (i = 0; i < n; i++) {
    voice *v = &e->voices[e->order[i].index];
    if (v->p.flat) v->active = 1;        /* без пространства голос почти ничего не стоит */
    else {
      v->active = room > 0 && v->loud > SILENT_GAIN;
      room -= v->active;
    }
  }
  return n;
}

/* Место голоса: точка, утопленная в стену, выносится наружу. */
static void place_voice(d3s_engine *e, voice *v) {
  double p[3];
  to_array(v->p.position, p);
  if (v->at_structure == e->scene->structure && dist2(p, v->raw) == 0) return;
  memcpy(v->raw, p, sizeof p);
  v->at_structure = e->scene->structure;
  d3s_unbury(e->scene, p, v->at);
}

static void take_slot(d3s_engine *e, int index, int owner, const double p[3], int fresh) {
  slot *s = &e->slots[index];
  if (fresh) {                      /* прежнее поле к новому месту не относится */
    s->generation++;
    s->ready = s->simulated = 0;
    d3s_store(&s->job.cancel, 1);
  }
  s->owner = owner;
  s->used = 1;
  memcpy(s->pos, p, 3 * sizeof(double));
}

/*
 * Раздать голосам слоты поля; голоса идут от важных к неважным.
 *
 * Слот 0 всегда стоит у слушателя: рядом с ним рождается большинство коротких
 * звуков (шаги, выстрелы), и поле для них должно быть готово заранее.
 * У остальных слотов есть голос-владелец, за которым слот едет. Близкие голоса
 * делят слот, если между ними нет стены: за стеной другое помещение. Когда
 * слотов не хватает, заметно более громкий голос отбирает слот у самого
 * тихого, а остальные звучат в ближайший.
 */
static void assign_slots(d3s_engine *e, int count) {
  const double merge2 = (double)e->cfg.field_merge_radius * e->cfg.field_merge_radius;
  const double join2 = merge2 * 0.64;          /* гистерезис: сойтись ближе, чем разойтись */
  int i, j;
  if (!e->slot_count) return;
  take_slot(e, 0, -1, e->head.pos, 0);
  for (j = 1; j < e->slot_count; j++) {
    slot *s = &e->slots[j];
    const voice *v = s->owner >= 0 ? &e->voices[s->owner] : NULL;
    if (v && (d3s_load(&v->state) == VOICE_FREE || v->slot != j || !v->active)) s->owner = -1;
    s->loud = s->owner >= 0 ? v->loud : 0;
  }

  for (i = 0; i < count; i++) {
    const int id = e->order[i].index;
    voice *v = &e->voices[id];
    const double *p = v->at;
    double nearest2 = INFINITY;
    int nearest = -1, spare = -1, spare_fits = 0, quiet = -1, owner;
    if (!v->active || v->p.flat || v->p.reverb <= 0) { v->slot = -1; continue; }
    owner = v->slot > 0 && e->slots[v->slot].owner == id;

    for (j = 0; j < e->slot_count; j++) {
      const slot *s = &e->slots[j];
      const double d = s->used ? dist2(s->pos, p) : INFINITY;
      if (j == 0 || s->owner >= 0) {
        if (d < nearest2 && !(owner && (j == v->slot || (j && s->loud <= v->loud))) && !d3s_walls_block(e->scene, s->pos, p)) {
          nearest2 = d;
          nearest = j;
        }
        if (j && (quiet < 0 || s->loud < e->slots[quiet].loud)) quiet = j;
      } else if (!spare_fits) {
        /* лучше всего свободный слот с готовым полем этого же места, потом — самый старый */
        if (s->ready && d <= join2 && !d3s_walls_block(e->scene, s->pos, p)) { spare = j; spare_fits = 1; }
        else if (spare < 0 || (e->slots[spare].used && (!s->used || s->sim_at < e->slots[spare].sim_at))) spare = j;
      }
    }

    if (owner) {
      if (nearest2 > join2) { take_slot(e, v->slot, id, p, 0); continue; }
      e->slots[v->slot].owner = -1;            /* подошёл к чужому слоту — делим его */
      v->slot = nearest;
      continue;
    }
    if (v->slot >= 0 && (v->slot == 0 || e->slots[v->slot].owner >= 0)
        && dist2(e->slots[v->slot].pos, p) <= merge2 && !d3s_walls_block(e->scene, e->slots[v->slot].pos, p)) continue;
    if (nearest2 <= join2) { v->slot = nearest; continue; }
    if (spare >= 0) {
      take_slot(e, spare, id, p, !spare_fits);
      v->slot = spare;
    } else if (quiet >= 0 && v->loud > e->slots[quiet].loud * 1.5f) {
      take_slot(e, quiet, id, p, 1);
      v->slot = quiet;
    } else {
      v->slot = nearest;
      continue;
    }
    e->slots[v->slot].loud = v->loud;
  }
}

/* Поле этого места посчитано и звучит в полную силу. Слот, отобранный у другого
   голоса, ещё доигрывает чужой хвост и вводит новую ИХ плавно — его надо
   переждать. Пустая свёртка меняет ИХ сразу. */
static int slot_audible(const slot *s) {
  if (!s->ready) return 0;
  return d3s_load(&s->idle) || d3s_load(&s->audible_seq) >= s->first_seq;
}

/* Слот с готовым полем, куда голосу звучать сейчас. */
static int choose_send(const d3s_engine *e, const voice *v) {
  double best = INFINITY;
  int j, pick = -1;
  if (v->slot >= 0 && slot_audible(&e->slots[v->slot])) return v->slot;
  /* своё поле ещё считается или вводится: остаёмся в прежнем */
  if (v->send >= 0 && e->slots[v->send].ready && e->slots[v->send].generation == v->send_generation) return v->send;
  /* или берём ближайшее готовое — но не через стену: там другое помещение */
  for (j = 0; j < e->slot_count; j++) {
    const double d = dist2(e->slots[j].pos, v->at);
    if (d < best && slot_audible(&e->slots[j]) && !d3s_walls_block(e->scene, e->slots[j].pos, v->at)) { best = d; pick = j; }
  }
  /* больше некуда — в свой, хоть его поле ещё только нарастает */
  if (pick < 0 && v->slot >= 0 && e->slots[v->slot].ready) pick = v->slot;
  return pick;
}

/* Доля сферы, которую предмет закрывает от ближнего из двух концов. */
static double solid_view(const d3s_solid *q, const double S[3], const double L[3]) {
  double a = q->aabb[3] - q->aabb[0], b = q->aabb[4] - q->aabb[1], c = q->aabb[5] - q->aabb[2];
  const double shadow = (a * b + b * c + c * a) / 2;      /* средняя тень выпуклого тела */
  const double r2 = D3S_MIN(dist2(q->center, S), dist2(q->center, L));
  return shadow / (4 * D3S_PI * D3S_MAX(r2, shadow));
}

/* Насколько сдвинулся предмет, в долях собственного размера; 1 — целиком. */
static double solid_shift(const d3s_solid *a, const d3s_solid *b) {
  const double size = a->half[0] + a->half[1] + a->half[2] + a->radius + a->half_h + 1e-6;
  double turn = 0, grown = 0, move;
  int k;
  if (a->shape != b->shape || a->surf != b->surf) return 1;
  for (k = 0; k < 9; k++) turn += (a->rot[k] - b->rot[k]) * (a->rot[k] - b->rot[k]);
  for (k = 0; k < 3; k++) grown += fabs(a->half[k] - b->half[k]);
  move = sqrt(dist2(a->center, b->center)) / size;
  return D3S_MIN(1.0, move + 0.5 * sqrt(turn) + (grown + fabs(a->radius - b->radius) + fabs(a->half_h - b->half_h)) / size);
}

/* Насколько поле слота устарело из-за сдвинувшихся предметов. */
static double slot_drift(const d3s_engine *e, const slot *s) {
  const d3s_snapshot *was = s->sim_scene, *now = e->scene;
  double sum = 0;
  int id;
  if (!was || was == now) return 0;
  for (id = 0; id < D3S_MAX(was->id_count, now->id_count); id++) {
    const int a = id < was->id_count ? was->solid_of[id] : -1, b = id < now->id_count ? now->solid_of[id] : -1;
    const d3s_solid *p = a >= 0 ? &was->solids[a] : NULL, *q = b >= 0 ? &now->solids[b] : NULL;
    if (!p && !q) continue;
    if (!p || !q) sum += solid_view(p ? p : q, s->pos, e->head.pos);
    else {
      const double shift = solid_shift(p, q);
      if (shift > 1e-4) sum += shift * D3S_MAX(solid_view(p, s->pos, e->head.pos), solid_view(q, s->pos, e->head.pos));
    }
  }
  return sum;
}

/* Насколько слоту нужен пересчёт; 0 — не нужен. */
static double sim_need(const d3s_engine *e, const slot *s) {
  const double age = e->time - s->sim_at, move2 = (double)e->cfg.sim_move_threshold * e->cfg.sim_move_threshold;
  const double *m = e->head.basis;
  const int listener = s == e->slots;
  double turn, moved;
  if ((!listener && s->owner < 0) || d3s_load(&s->job.state) != 0) return 0;
  if (!s->simulated) return listener ? 1e9 : 1e6 + s->loud;
  if (age < MIN_SIM_GAP) return 0;
  if (s->sim_scene->structure != e->scene->structure || s->sim_air != e->air_version) return 1e5 + age;
  if (s->drift > DRIFT_URGENT) return 1e4 + age;
  turn = -(m[6] * s->sim_forward[0] + m[7] * s->sim_forward[1] + m[8] * s->sim_forward[2]);
  moved = D3S_MAX(dist2(s->pos, s->sim_pos), dist2(e->head.pos, s->sim_head));
  if (moved > move2 || turn < 0.819) return 1e2 + age;        /* 35° */
  /* плановое уточнение — если что-то хоть немного сдвинулось */
  return age > e->cfg.sim_interval && (moved > 0.0025 || turn < 0.996 || s->drift > DRIFT_WORTH) ? age : 0;
}

static void start_sims(d3s_engine *e) {
  int running = 0, limit = D3S_MAX(1, e->thread_count), i, k;
  if (!e->slot_count) return;
  /* сравнение сцен — по одному слоту за кадр */
  e->drift_slot = (e->drift_slot + 1) % e->slot_count;
  if (e->slots[e->drift_slot].simulated) e->slots[e->drift_slot].drift = slot_drift(e, &e->slots[e->drift_slot]);
  for (i = 0; i < e->slot_count; i++) running += d3s_load(&e->slots[i].job.state) == 1;
  /* не больше заданий, чем потоков: в очереди они бы устаревали */
  for (; running < limit; running++) {
    double best = 0;
    slot *s = NULL;
    job *j;
    for (i = 0; i < e->slot_count; i++) {
      double need = sim_need(e, &e->slots[i]);
      if (need > best) { best = need; s = &e->slots[i]; }
    }
    if (!s) return;
    j = &s->job;
    j->slot_generation = s->generation;
    d3s_store(&j->cancel, 0);
    j->scene = e->scene;
    d3s_snapshot_retain(j->scene);
    memcpy(j->S, s->pos, sizeof j->S);
    d3s_ignore_init(&j->ignore, j->scene, j->S, e->head.pos, s->owner >= 0 ? e->voices[s->owner].p.group : 0, e->listener_group);
    j->head = e->head;
    j->air = e->air;
    j->sim = d3s_sim_defaults();
    j->sim.rays = D3S_MAX(96, (int)(e->cfg.sim_rays * e->ray_scale));
    j->sim.seconds = e->cfg.sim_seconds;
    /* в комнате первые отражения идут точными путями, поле начинается после них;
       на уровне их нет — симуляция считает всё и берёт бины мельче */
    j->sim.min_order = e->scene->has_room && e->cfg.reflection_voices ? (int)e->cfg.reflection_order + 1 : 1;
    j->sim.bin_ms = e->scene->has_room ? 4 : 3;
    j->sim.seed = ++e->sim_seed;
    /* шум у слота постоянный: при подмене ИХ меняется огибающая, а не узор */
    j->noise_seed = 991u + (uint32_t)(s - e->slots) * 7919u;
    s->simulated = 1;
    d3s_snapshot_release(s->sim_scene);
    s->sim_scene = e->scene;
    d3s_snapshot_retain(s->sim_scene);
    s->sim_air = e->air_version;
    s->sim_at = e->time;
    s->drift = 0;
    memcpy(s->sim_pos, s->pos, sizeof s->pos);
    memcpy(s->sim_head, e->head.pos, sizeof s->sim_head);
    for (k = 0; k < 3; k++) s->sim_forward[k] = -e->head.basis[6 + k];
    job_submit(e, j);
  }
}

/* Уровень посыла и длины линий FDN из объёма и площади помещения. */
static float update_fdn(d3s_engine *e) {
  static const double ratio[D3S_FDN_LINES] = {1.0, 1.21, 1.47, 1.73, 2.03, 2.29, 2.61, 2.93};
  const d3s_snapshot *s = e->scene;
  double V, S, A, mfp, rt, level;
  int i;
  if (s->has_room) {
    double w = s->hx * 2, d = s->hz * 2, h = s->h;
    V = w * d * h;
    S = 2 * (w * d + w * h + d * h);
    A = (1 - s->surfaces[s->walls].reflect[2]) * 2 * (w * h + d * h)
      + (2 - s->surfaces[s->floor].reflect[2] - s->surfaces[s->ceiling].reflect[2]) * w * d;
    rt = 0.161 * V / D3S_MAX(1e-3, A);
  } else if (s->mesh || s->solid_count) {
    if (e->fdn_measured && e->scene_version == e->fdn_scene && dist2(e->head.pos, e->fdn_at) < 0.01) return e->fdn_kept;
    /* уровень: средний пробег и поглощение — пробными лучами из головы */
    double sum = 0, loss = 0;
    int hits = 0;
    d3s_ignore own;
    d3s_ignore_init(&own, s, e->head.pos, e->head.pos, e->listener_group, 0);
    for (i = 0; i < 64; i++) {
      double y = 1 - (2 * i + 1) / 64.0, r = sqrt(1 - y * y), a = i * 2.399963229728653, dir[3];
      d3s_hit hit;
      dir[0] = r * cos(a); dir[1] = y; dir[2] = r * sin(a);
      if (!d3s_trace(s, &own, e->head.pos, dir, &hit)) continue;
      hits++;
      sum += hit.t;
      loss += 1 - s->surfaces[hit.surf].reflect[2];
    }
    e->fdn_scene = e->scene_version;
    e->fdn_measured = 1;
    memcpy(e->fdn_at, e->head.pos, sizeof e->fdn_at);
    e->fdn_kept = 0;
    if (hits < 8) return 0;
    mfp = sum / hits * 1.1;          /* расстояние до стен → средний пробег */
    /* открытые направления — это полное поглощение */
    loss = (loss + (64 - hits)) / 64;
    rt = 0.0403 * mfp / D3S_MAX(1e-3, loss);
    S = 6 * 2.25 * mfp * mfp;        /* куб с тем же пробегом: 4V/S = 2a/3 */
    A = S * loss;
    V = mfp * S / 4;
  } else return 0;

  mfp = 4 * V / S;
  level = d3s_clamp(sqrt(4 * D3S_MAX(0.02, 1 - A / S) / D3S_MAX(1e-3, A)) * 1.6, 0.02, 1.2);
  for (i = 0; i < D3S_FDN_LINES; i++) {
    e->fdn_msg[e->fdn_back].delays[i] = floor(D3S_MAX(0.004, mfp / e->air.c) * e->fs * ratio[i] + 0.5) + i * 7 + 11;
  }
  e->fdn_msg[e->fdn_back].rt60 = d3s_clamp(rt, 0.06, 12);
  e->fdn_msg[e->fdn_back].predelay = D3S_MAX(1.0, mfp / e->air.c * 0.5 * e->fs);
  e->fdn_back = d3s_swap(&e->fdn_box, e->fdn_back | 4) & 3;
  return e->fdn_kept = (float)level;
}

/* ---------------- преграды одного голоса ---------------- */

/* Кому уточнить обходы в этом кадре: по очереди, чтобы нагрузка была ровной. */
static void grant_searches(d3s_engine *e) {
  int i, left = SEARCHES_UPDATE;
  e->fresh_left = SEARCHES_FRESH;
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    v->bend_granted = 0;
  }
  for (i = 0; i < e->voice_count && left; i++) {
    const int at = (e->search_from + i) % e->voice_count;
    voice *v = &e->voices[at];
    if (d3s_load(&v->state) == VOICE_FREE || !v->active || !v->bend_asked) continue;
    v->bend_granted = 1;
    if (!--left) e->search_from = (at + 1) % e->voice_count;
  }
}

static void approach(double *v, double to, double k) { *v += (to - *v) * k; }

static void occlude_voice(d3s_engine *e, voice *v, double dt) {
  const double *S = v->at, *L = e->head.pos;
  d3s_occlusion now;
  int b;
  v->bend_asked = 0;
  if (!d3s_is_blocked(e->scene, &v->ignore, S, L)) v->bend_known = v->bend_count = 0;
  else if (!v->bend_known || v->bend_scene != e->scene_version || dist2(S, v->bend_S) > 0.01 || dist2(L, v->bend_L) > 0.01) {
    if (v->bend_granted || (!v->bend_known && e->fresh_left > 0)) {
      if (!v->bend_granted) e->fresh_left--;
      v->bend_count = d3s_find_bends(e->scene, &v->ignore, S, L, v->bends);
      v->bend_known = 1;
      v->bend_scene = e->scene_version;
      memcpy(v->bend_S, S, sizeof v->bend_S);
      memcpy(v->bend_L, L, sizeof v->bend_L);
    } else {
      v->bend_asked = 1;
      if (!v->bend_known && v->heard) return;     /* обходы ещё не найдены: пусть звучит как звучал */
    }
  }
  d3s_occlude(e->scene, &v->ignore, &e->air, S, L, min_distance(e, v), v->bends, v->bend_count, &now);
  v->info.occlusion_db = (float)now.loss_db;
  if (!v->heard) { v->occ = now; return; }

  /* угол дома не рубит звук: переход занимает доли секунды */
  {
    const double k = 1 - exp(-dt / OCCLUSION_SMOOTH);
    const int appears = v->occ.around_dist <= 0;
    double rest = 0;
    for (b = 0; b < D3S_BANDS; b++) {
      approach(&v->occ.through[b], now.through[b], k);
      approach(&v->occ.around[b], now.around[b], k);
      rest += v->occ.around[b];
    }
    if (now.around_dist > 0) {
      for (b = 0; b < 3; b++) approach(&v->occ.around_dir[b], now.around_dir[b], appears ? 1 : k);
      v->occ.around_dist = now.around_dist;
      memcpy(v->occ.emit, now.emit, sizeof now.emit);
    } else if (rest < 1e-3) v->occ.around_dist = 0;
  }
}

/* ---------------- сообщение звуковому потоку ---------------- */

/* Сдвиг всех задержек голоса — общий, чтобы отражения не разъехались с прямым звуком. */
static double delay_shift(const d3s_engine *e, voice *v, double direct) {
  if (!e->delay_on) return -direct;
  if (e->doppler_on) { v->frozen = -1; return 0; }
  if (v->frozen < 0) v->frozen = direct;
  return v->frozen - direct;
}

static void update_voice(d3s_engine *e, voice *v, int reflections, int measured, float fdn_level, double dt) {
  voice_msg *m = &v->msg[v->back];
  double longest = 0;
  m->count = 0;
  m->slot = -1;
  m->active = v->active;
  m->gain = v->p.gain;
  m->pitch = v->p.pitch;
  m->field_gain = 0;
  m->fdn_gain = 0;
  m->head = measured ? e->hrtf : NULL;
  memset(m->pick, 0, sizeof m->pick);
  m->time = e->time;

  if (!v->p.flat) {
    const double distance = sqrt(dist2(v->at, e->head.pos)), direct = distance / e->air.c;
    const double fade = rolloff(v, distance), shift = delay_shift(e, v, direct);
    v->info.distance = (float)distance;
    v->info.delay = (float)(direct + shift);
    longest = direct + shift + 0.005;
    if (v->active) {
      d3s_path paths[D3S_TAPS];
      const float send = (float)(v->p.reverb * d3s_directivity_field(v->p.directivity) * fade);
      int n, i, b, g;
      d3s_ignore_init(&v->ignore, e->scene, v->at, e->head.pos, v->p.group, e->listener_group);
      occlude_voice(e, v, dt);
      n = d3s_direct_paths(&e->air, v->at, e->head.pos, min_distance(e, v), &v->occ, paths);
      if (reflections) {
        n += d3s_image_paths(e->scene, &v->ignore, &e->air, v->at, e->head.pos, min_distance(e, v), (int)e->cfg.reflection_order, paths + n);
      }
      for (b = 0; b < D3S_BANDS; b++) {
        const double around = paths[1].id == D3S_TAP_AROUND && n > 1 ? paths[1].bands[b] : 0;
        v->info.bands[b] = (float)(fade * sqrt(paths[0].bands[b] * paths[0].bands[b] + around * around));
      }
      for (i = 0; i < n; i++) {
        d3s_tap *t = &m->taps[m->count];
        const float k = (float)(fade * (paths[i].id >= D3S_TAP_IMAGE ? e->mix_reflections : e->mix_direct));
        if (v->p.directivity != D3S_OMNI) {
          double beam[D3S_BANDS];
          d3s_directivity(v->p.directivity, v->forward, paths[i].emit, beam);
          for (b = 0; b < D3S_BANDS; b++) paths[i].bands[b] *= beam[b];
        }
        if (m->head && paths[i].id < D3S_TAP_IMAGE) {
          if (!d3s_measured_tap(&paths[i], &e->head, e->air.c, m->head, &m->pick[paths[i].id], t)) continue;
        } else if (!d3s_binaural_tap(&paths[i], &e->head, e->air.c, t)) continue;
        for (b = 0; b < 2; b++) {
          t->delay[b] += (float)shift;
          longest = D3S_MAX(longest, t->delay[b]);
          for (g = 0; g < 3; g++) t->gain[b][g] *= k;
        }
        m->count++;
      }
      v->info.paths = m->count;
      if (e->reverb == D3S_REVERB_CONVOLUTION && send > 0) {
        v->send = choose_send(e, v);
        if (v->send >= 0) {
          v->send_generation = e->slots[v->send].generation;
          m->slot = v->send;
          m->field_gain = send;
        }
      }
      if (e->reverb == D3S_REVERB_FDN) m->fdn_gain = send * fdn_level;
    } else {
      v->info.paths = 0;
      v->send = -1;
      v->bend_known = v->bend_asked = 0;
    }
    v->heard = v->active;
    v->info.field_slot = m->slot;
    longest = D3S_MIN(longest, (double)e->cfg.max_path_seconds);
    /* линия отпускает прошлое не сразу: запас убывает по куску за кадр */
    v->chunks = D3S_MAX(v->active ? d3s_spat_chunks(e->fs, longest, e->block) + (m->head ? D3S_TAP_IMAGE : 0) : 0, v->chunks - 1);
  }
  m->tail = (float)longest;
}

static void send_voice(d3s_engine *e, voice *v) {
  v->back = d3s_swap(&v->box, v->back | 4) & 3;
  if (d3s_load(&v->state) == VOICE_NEW) {
    v->batch = e->batch;
    d3s_store(&v->state, VOICE_START);
  }
}

void d3s_engine_update(d3s_engine *e, float dt) {
  float fdn_level = 0;
  int count, i, chunks = 0, reflecting = 0, hearing = 0;
  if (!e) return;
  if (!(isfinite(dt) && dt > 0)) dt = 0;
  e->time += dt;
  free_retired(e);
  collect_jobs(e);
  d3s_unbury(e->scene, e->listener, e->head.pos);
  count = rank_voices(e);
  for (i = 0; i < count; i++) place_voice(e, &e->voices[e->order[i].index]);
  if (e->reverb == D3S_REVERB_CONVOLUTION) {
    assign_slots(e, count);
    start_sims(e);
    if (!e->thread_count) collect_jobs(e);     /* расчёт уже прошёл на месте */
  } else if (e->reverb == D3S_REVERB_FDN) fdn_level = update_fdn(e);

  grant_searches(e);
  e->batch = (int)((uint32_t)e->batch + 1u);
  for (i = 0; i < count; i++) {
    voice *v = &e->voices[e->order[i].index];
    const int reflections = !v->p.flat && v->active && reflecting < (int)e->cfg.reflection_voices;
    const int measured = e->hrtf && !v->p.flat && v->active && hearing < (int)e->cfg.measured_voices;
    reflecting += reflections;
    hearing += measured;
    update_voice(e, v, reflections, measured, fdn_level, dt);
    chunks += v->chunks;
  }
  for (i = 0; i < e->voice_count; i++) {
    if (e->voices[i].leaving && d3s_load(&e->voices[i].state) != VOICE_FREE) chunks += e->voices[i].chunks;
  }
  /* память — раньше сообщений, которым она понадобится; не хватило — далёкий звук станет тише */
  d3s_pool_reserve(&e->pool, chunks);
  for (i = 0; i < count; i++) send_voice(e, &e->voices[e->order[i].index]);
  d3s_store(&e->commit, e->batch);
}

/* ------------------------------------------------------------------ */
/*  Звуковой поток                                                     */
/* ------------------------------------------------------------------ */

/* 32 отсчёта вокруг at — с учётом краёв и петли. */
static const float *sound_window(const d3s_sound *s, const float *data, int at, int loop, float *tmp) {
  int i, from = at - (D3S_SINC_TAPS / 2 - 1);
  if (from >= 0 && from + D3S_SINC_TAPS <= s->frames) return data + from;
  for (i = 0; i < D3S_SINC_TAPS; i++) {
    int k = from + i;
    if (loop) { k %= s->frames; if (k < 0) k += s->frames; tmp[i] = data[k]; }
    else tmp[i] = k >= 0 && k < s->frames ? data[k] : 0;
  }
  return tmp;
}

/* Блок из памяти. a == NULL — только продвинуть позицию; она всегда считается
   одинаково, поэтому молчащий голос кончается в тот же миг, что и звучащий. */
static int read_sound(const d3s_engine *e, voice *v, double r0, double r1, float *a, float *b) {
  const d3s_sound *s = v->p.sound;
  const int n = e->block;
  const double bend = (r1 - r0) / n, step = r0 * n + bend * 0.5 * n * (n - 1.0), start = v->cursor;
  const float *da = b ? s->data[0] : s->data[2];
  int i;
  if (a && r0 == 1 && r1 == 1 && start == floor(start)) {      /* без пересчёта частоты */
    int at = (int)start;
    for (i = 0; i < n; i++, at++) {
      if (at >= s->frames) {
        if (!v->p.loop) { a[i] = 0; if (b) b[i] = 0; continue; }
        at = 0;
      }
      a[i] = da[at];
      if (b) b[i] = s->data[1][at];
    }
  } else if (a) {
    for (i = 0; i < n; i++) {
      float tmp[D3S_SINC_TAPS];
      const double r = r0 + bend * i;
      double p = start + r0 * i + bend * 0.5 * i * (i - 1.0);
      int at;
      if (p >= s->frames) {
        if (!v->p.loop) { a[i] = 0; if (b) b[i] = 0; continue; }
        p = fmod(p, s->frames);
      }
      at = (int)p;
      a[i] = d3s_sinc_read(sound_window(s, da, at, v->p.loop, tmp), p - at, r);
      if (b) b[i] = d3s_sinc_read(sound_window(s, s->data[1], at, v->p.loop, tmp), p - at, r);
    }
  }
  v->cursor = start + step;
  if (!v->p.loop) {
    v->consumed = D3S_MIN(v->cursor, (double)s->frames);
    return v->cursor < s->frames;
  }
  v->consumed += step;
  if (v->cursor >= s->frames) v->cursor = fmod(v->cursor, s->frames);
  return 1;
}

/* Попросить у игры ещё frames кадров, не больше блока; каналы — в два ряда. */
static int pull_stream(d3s_engine *e, voice *v, float *a, float *b, int frames) {
  const int ch = (int)v->p.stream_channels;
  const uint32_t given = v->p.stream(v->p.stream_user, e->stream, (uint32_t)frames);
  const int got = given < (uint32_t)frames ? (int)given : frames;
  int i;
  for (i = 0; i < got; i++) {
    a[i] = e->stream[i * ch];
    if (b) b[i] = e->stream[i * ch + ch - 1];
  }
  if (got < frames) {
    memset(a + got, 0, (size_t)(frames - got) * sizeof(float));
    if (b) memset(b + got, 0, (size_t)(frames - got) * sizeof(float));
  }
  return got;
}

static int read_stream(d3s_engine *e, voice *v, double r0, double r1, float *a, float *b) {
  const int n = e->block, stereo = v->p.stream_channels == 2, half = D3S_SINC_TAPS / 2;
  float *lane[2];
  int i;
  lane[0] = v->stream;
  lane[1] = stereo ? v->stream + STREAM_FRAMES : v->stream;
  if (r0 == 1 && r1 == 1 && !v->stream_have) {                  /* частота та же: без запаса и задержки */
    float *x = a ? a : e->ear_l, *y = b ? b : e->ear_r;
    const int got = pull_stream(e, v, x, y, n);
    /* высоту могут сменить на ходу: ресемплеру понадобится прошлое */
    memcpy(lane[0], x + n - (half - 1), (size_t)(half - 1) * sizeof(float));
    if (stereo) memcpy(lane[1], y + n - (half - 1), (size_t)(half - 1) * sizeof(float));
    if (a && !b && stereo) for (i = 0; i < n; i++) a[i] = 0.5f * (x[i] + y[i]);
    v->consumed += got;
    return got == n;
  }
  if (!v->stream_have) {                                        /* перед первым отсчётом — тишина или то, что уже прозвучало */
    v->stream_have = half - 1;
    v->cursor = half - 1;
  }
  for (i = 0; i < n; i++) {
    const double r = r0 + (r1 - r0) * i / n;
    int at = (int)v->cursor;
    while (at + half >= v->stream_have && !v->stream_end) {
      const int from = D3S_MIN(at - (half - 1), v->stream_have), keep = v->stream_have - from;
      int room, got;
      if (from > 0) {
        memmove(lane[0], lane[0] + from, (size_t)keep * sizeof(float));
        if (stereo) memmove(lane[1], lane[1] + from, (size_t)keep * sizeof(float));
        v->stream_have = keep;
        v->cursor -= from;
        at -= from;
      }
      room = D3S_MIN(STREAM_FRAMES - v->stream_have, D3S_MIN(n, 256));
      got = pull_stream(e, v, lane[0] + v->stream_have, stereo ? lane[1] + v->stream_have : NULL, room);
      v->stream_have += got;
      v->consumed += got;
      if (got < room) v->stream_end = 1;
    }
    if (v->stream_end && at >= v->stream_have) {
      if (a) for (; i < n; i++) { a[i] = 0; if (b) b[i] = 0; }
      return 0;
    }
    if (a) {
      float tmp[2][D3S_SINC_TAPS];
      const float *w[2];
      int c, k;
      for (c = 0; c < 2; c++) {
        w[c] = lane[c] + at - (half - 1);
        if (at + half < v->stream_have) continue;
        for (k = 0; k < D3S_SINC_TAPS; k++) tmp[c][k] = at - (half - 1) + k < v->stream_have ? w[c][k] : 0;
        w[c] = tmp[c];
      }
      a[i] = d3s_sinc_read(w[0], v->cursor - at, r);
      if (stereo || b) {
        const float y = stereo ? d3s_sinc_read(w[1], v->cursor - at, r) : a[i];
        if (b) b[i] = y;
        else a[i] = 0.5f * (a[i] + y);
      }
    }
    v->cursor += r;
  }
  return 1;
}

/* Блок исходного сигнала. Возвращает 0, когда звук кончился. b == NULL — моно,
   a == NULL — читать молча. */
static int voice_read(d3s_engine *e, voice *v, double pitch, float *a, float *b) {
  const double rate = v->p.sound ? v->p.sound->rate : v->p.stream_rate ? v->p.stream_rate : e->fs;
  const double r0 = v->pitch * rate / e->fs, r1 = pitch * rate / e->fs;
  int more;
  v->pitch = pitch;
  more = v->p.stream ? read_stream(e, v, r0, r1, a, b) : read_sound(e, v, r0, r1, a, b);
  d3s_store(&v->played, (int)D3S_MIN(v->consumed, 2147483000.0));
  return more;
}

static void ramp(float *x, int n, float from, float to) {
  const float step = (to - from) / (float)n;
  int i;
  if (from == 1 && to == 1) return;
  for (i = 0; i < n; i++) x[i] *= from + step * (float)(i + 1);
}

static void add_ramp(float *D3S_RESTRICT out, const float *D3S_RESTRICT in, int n, float from, float to) {
  const float step = (to - from) / (float)n;
  int i;
  for (i = 0; i < n; i++) out[i] += in[i] * (from + step * (float)(i + 1));
}

static void slot_send(d3s_engine *e, int index, const float *in, float from, float to) {
  slot *s;
  if (index < 0 || (from == 0 && to == 0)) return;
  s = &e->slots[index];
  if (!s->has_input) { memset(s->input, 0, (size_t)e->block * sizeof(float)); s->has_input = 1; }
  add_ramp(s->input, in, e->block, from, to);
}

static void voice_done(voice *v) {
  d3s_spat_reset(&v->spat);          /* куски — обратно в запас */
  d3s_store(&v->state, VOICE_DONE);
}

/* Подвести множитель к цели за EAR_FADE. */
static float glide(const d3s_engine *e, float from, float to) {
  const float step = (float)(e->block / (EAR_FADE * e->fs));
  return from < to ? D3S_MIN(to, from + step) : D3S_MAX(to, from - step);
}

/* 1 — голос звучал в FDN. dry — время идёт, а звук не нужен. */
static int render_voice(d3s_engine *e, voice *v, int commit, int dry) {
  const int n = e->block;
  const bus *u;
  const voice_msg *m;
  const float cut = bits_float(d3s_load(&v->cut));
  const int stopping = d3s_load(&v->stop);
  int state = d3s_load(&v->state), hold, silent, alive = 1, fdn = 0;
  float k0, k1, *l = e->left, *r = e->right, *in = NULL;
  if (state < VOICE_START || state > VOICE_DRAIN) return 0;
  u = &e->buses[v->p.bus];                    /* параметры видны только после состояния */
  hold = d3s_load(&v->paused) || u->hold;

  if (state == VOICE_START) {
    if ((int32_t)((uint32_t)v->batch - (uint32_t)commit) > 0) return 0;
    if (stopping || cut >= 0) { voice_done(v); return 0; }
    if (hold) return 0;                       /* начнётся целиком, когда отпустят */
    v->front = d3s_swap(&v->box, v->front) & 3;
    m = &v->msg[v->front];
    d3s_spat_reset(&v->spat);
    d3s_spat_set_head(&v->spat, m->head, m->pick);
    d3s_spat_set_taps(&v->spat, m->taps, m->count, m->time);
    v->cursor = v->consumed = 0;
    v->stream_have = v->stream_end = 0;
    v->pitch = m->pitch;
    /* атака не сглаживается: первый отсчёт щелчка или удара должен дойти целым */
    v->level = m->gain;
    v->audio_slot = m->slot;
    v->field_level = m->field_gain;
    v->fdn_level = m->fdn_gain;
    v->ear = v->cut_gain = 1;
    v->cut_seen = -1;
    v->asleep = !m->active;
    v->drain = v->held = 0;
    state = VOICE_PLAY;
    d3s_store(&v->state, state);
  } else {
    if (hold && v->ear <= 0) {                /* замер вместе со звуком в пути */
      v->held = 1;
      if (stopping || cut >= 0) voice_done(v);
      return 0;
    }
    if (d3s_load(&v->box) & 4) {
      v->front = d3s_swap(&v->box, v->front) & 3;
      m = &v->msg[v->front];
      if (m->active && v->asleep) {           /* проснулся: начинает с тишины */
        v->asleep = 0;
        v->ear = 1;
        v->level = v->field_level = v->fdn_level = 0;
        v->audio_slot = m->slot;
        d3s_spat_reset(&v->spat);
      }
      if (m->active) {
        d3s_spat_set_head(&v->spat, m->head, m->pick);
        d3s_spat_set_taps(&v->spat, m->taps, m->count, m->time);
      }
    }
    if (v->held) {                            /* за паузу всё могло сдвинуться */
      v->held = 0;
      d3s_spat_settle(&v->spat);
    }
  }
  m = &v->msg[v->front];

  k0 = v->ear * v->cut_gain * u->from;
  v->ear = glide(e, v->ear, hold || !m->active ? 0.0f : 1.0f);
  if (cut >= 0) {
    if (cut != v->cut_seen) { v->cut_seen = cut; v->cut_step = v->cut_gain * (float)(n / D3S_MAX((double)n, cut * e->fs)); }
    v->cut_gain = D3S_MAX(0.0f, v->cut_gain - v->cut_step);
    if (v->cut_gain < 1e-6f) v->cut_gain = 0;
  }
  k1 = v->ear * v->cut_gain * u->to;
  if (v->asleep) k0 = k1 = 0;
  silent = dry || v->asleep || (k0 == 0 && k1 == 0);

  if (state == VOICE_PLAY) {
    const float target = stopping ? 0 : m->gain;
    const int heard = !silent && (v->level > 0 || target > 0);
    int more;
    if (heard) in = e->mono;
    more = voice_read(e, v, m->pitch, in, heard && v->p.flat ? e->side : NULL);
    if (heard) {
      ramp(e->mono, n, v->level, target);
      if (v->p.flat) ramp(e->side, n, v->level, target);
    }
    v->level = target;
    if (!more || stopping) {
      d3s_store(&v->state, VOICE_DRAIN);
      v->drain = (int)(m->tail * e->fs) + n;
      if (v->p.flat) alive = 0;
    }
  }

  if (v->p.flat) {
    if (in) { add_ramp(l, e->mono, n, k0, k1); add_ramp(r, e->side, n, k0, k1); }
  } else if (v->asleep) {
    if (state == VOICE_DRAIN) alive = (v->drain -= n) > 0;
  } else {
    const int whole = k0 == 1 && k1 == 1, last = state == VOICE_DRAIN;
    if (silent) alive = d3s_spat_process(&v->spat, NULL, NULL, NULL, n, last);
    else if (whole) alive = d3s_spat_process(&v->spat, in, l, r, n, last);
    else {
      memset(e->ear_l, 0, (size_t)n * sizeof(float));
      memset(e->ear_r, 0, (size_t)n * sizeof(float));
      alive = d3s_spat_process(&v->spat, in, e->ear_l, e->ear_r, n, last);
      add_ramp(l, e->ear_l, n, k0, k1);
      add_ramp(r, e->ear_r, n, k0, k1);
    }
    if (in) {
      if (m->slot == v->audio_slot) slot_send(e, m->slot, in, v->field_level * k0, m->field_gain * k1);
      else {
        slot_send(e, v->audio_slot, in, v->field_level * k0, 0);
        slot_send(e, m->slot, in, 0, m->field_gain * k1);
      }
      if (v->fdn_level > 0 || m->fdn_gain > 0) {
        add_ramp(e->fdn_in, in, n, v->fdn_level * k0, m->fdn_gain * k1);
        fdn = 1;
      }
    }
    v->audio_slot = m->slot;
    v->field_level = m->field_gain;
    v->fdn_level = m->fdn_gain;
    if (!m->active && v->ear <= 0) {          /* заснул: линия больше не нужна */
      v->asleep = 1;
      v->drain = (int)(m->tail * e->fs) + n;
      d3s_spat_reset(&v->spat);
    }
  }
  if (!alive || (cut >= 0 && v->cut_gain <= 0)) voice_done(v);
  return fdn;
}

static void render_block(d3s_engine *e, int dry) {
  const int n = e->block, commit = d3s_load(&e->commit);
  float *l = e->left, *r = e->right;
  const float master = bits_float(d3s_load(&e->master)), reverb = bits_float(d3s_load(&e->mix_reverb));
  int i, fdn = 0;
  d3s_pool_sync(&e->pool);
  memset(l, 0, (size_t)n * sizeof(float));
  memset(r, 0, (size_t)n * sizeof(float));
  memset(e->fdn_in, 0, (size_t)n * sizeof(float));
  for (i = 0; i < D3S_BUSES; i++) {
    bus *u = &e->buses[i];
    u->from = u->to;
    u->to = bits_float(d3s_load(&u->gain));
    u->hold = d3s_load(&u->paused);
  }
  for (i = 0; i < e->slot_count; i++) e->slots[i].has_input = 0;
  for (i = 0; i < e->voice_count; i++) fdn |= render_voice(e, &e->voices[i], commit, dry);

  for (i = 0; i < e->slot_count; i++) {
    slot *s = &e->slots[i];
    int w = d3s_load(&e->retire_w), next = (w + 1) & (RETIRE_SIZE - 1);
    d3s_kernel *old;
    if (d3s_conv_can_accept(&s->conv) && d3s_load_ptr(&s->inbox) && next != d3s_load(&e->retire_r)) {
      d3s_conv_accept(&s->conv, (d3s_kernel *)d3s_swap_ptr(&s->inbox, NULL));
    }
    old = d3s_conv_process(&s->conv, s->has_input ? s->input : NULL, l, r, e->reverb_level, reverb);
    if (old) { e->retired[w] = old; d3s_store(&e->retire_w, next); }
    /* порядок важен: «не пуста» видно только вместе с номером звучащей ИХ */
    if (s->conv.kernel) d3s_store(&s->audible_seq, s->conv.kernel->seq);
    d3s_store(&s->idle, d3s_conv_idle(&s->conv));
  }

  if (d3s_load(&e->fdn_box) & 4) {
    e->fdn_front = d3s_swap(&e->fdn_box, e->fdn_front) & 3;
    d3s_fdn_set(&e->fdn, e->fdn_msg[e->fdn_front].delays, e->fdn_msg[e->fdn_front].rt60, 0.51, e->fdn_msg[e->fdn_front].predelay);
  }
  if (fdn) e->fdn_tail = (int)((e->fdn.rt60 * 1.5 + 1) * e->fs / n);
  if (e->fdn_tail > 0) {
    float *wl = e->ear_l, *wr = e->ear_r;
    e->fdn_tail--;
    memset(wl, 0, (size_t)n * sizeof(float));
    memset(wr, 0, (size_t)n * sizeof(float));
    d3s_fdn_process(&e->fdn, e->fdn_in, wl, wr, n);
    add_ramp(l, wl, n, e->reverb_level, reverb);
    add_ramp(r, wr, n, e->reverb_level, reverb);
  }
  e->reverb_level = reverb;

  ramp(l, n, e->master_level, master);
  ramp(r, n, e->master_level, master);
  e->master_level = master;
  if (dry) d3s_limiter_init(&e->limiter, e->fs);               /* хвосты выше дозвучали молча */
  else d3s_limiter_process(&e->limiter, l, r, n);
}

void d3s_engine_render(d3s_engine *e, float *out, uint32_t frames) {
  uint32_t ftz;
  if (!e) { if (out) memset(out, 0, (size_t)frames * 2 * sizeof(float)); return; }
  ftz = d3s_ftz_enter();
  while (frames) {
    int at, take, i;
    if (!e->ready) { render_block(e, !out); e->ready = e->block; }
    at = e->block - e->ready;
    take = (int)D3S_MIN(frames, (uint32_t)e->ready);
    if (out) for (i = 0; i < take; i++) { *out++ = e->left[at + i]; *out++ = e->right[at + i]; }
    e->ready -= take;
    frames -= (uint32_t)take;
  }
  d3s_ftz_leave(ftz);
}

/*
 * Движок: голоса, слоты поля, фоновые расчёты и звуковой поток.
 *
 * Обмен между потоками без блокировок в звуковом:
 *   голос  — параметры через тройной буфер, жизненный цикл через атомик state;
 *   слот   — новая ИХ через атомарный почтовый ящик, старые возвращаются
 *            игровому потоку кольцом (free в звуковом потоке не вызывается);
 *   расчёт — очередь под мьютексом, результат по атомику state задания.
 */
#include "dsp.h"

#define FADE_SECONDS 0.35
/* Между двумя update каждый слот отдаёт не больше двух ИХ, слотов до 64 —
   кольцо не переполнится. Степень двойки. */
#define RETIRE_SIZE 256
#define MIN_SIM_GAP 0.6             /* с между расчётами одного слота */
#define DRAIN_EXTRA 0.1             /* с сверх самого длинного пути */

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
  s = (d3s_sound *)calloc(1, sizeof *s);
  if (!s) return NULL;
  s->data[0] = (float *)malloc((size_t)frames * (channels == 2 ? 3 : 1) * sizeof(float));
  if (!s->data[0]) { free(s); return NULL; }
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
  free(s->data[0]);
  free(s);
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
  d3s_tap taps[D3S_MAX_PATHS];
  int count;
  int slot;                         /* -1 — поля нет */
  float gain, field_gain, fdn_gain;
  double pitch;
} voice_msg;

typedef struct voice {
  d3s_atomic_int state, stop, paused;
  d3s_atomic_int box;               /* тройной буфер: индекс | 4, если новое */
  voice_msg msg[3];

  /* игровой поток */
  uint32_t generation;
  int back;
  d3s_voice_params p;
  d3s_voice_info info;
  int slot;                         /* слот, к которому голос приписан */
  int send;                         /* слот, в который звучит: его поле уже готово */
  uint32_t send_generation;
  float loud;

  /* звуковой поток */
  int front;
  double cursor;
  float level, field_level, fdn_level;   /* текущие усиления — для плавности */
  double pitch;
  int audio_slot, drain;
  d3s_spatializer spat;
} voice;

typedef struct job {
  d3s_atomic_int state;             /* 0 — свободно, 1 — в работе, 2 — готово */
  d3s_atomic_int cancel;
  int slot;
  uint32_t slot_generation;
  d3s_snapshot *scene;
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
  int simulated, sim_scene;
  int seq, first_seq;               /* номер последней ИХ и первой для этого места */
  double pos[3], sim_pos[3], sim_head[3], sim_forward[3], sim_at;
  float loud;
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

struct d3s_engine {
  d3s_config cfg;
  double fs;
  int block;

  /* игровой поток */
  d3s_air air;
  d3s_head head;
  d3s_snapshot *scene;
  int scene_version;
  float mix_direct, mix_reflections;
  d3s_reverb_mode reverb;
  double time, rt60[D3S_BANDS];
  int sims_done;
  double sim_ms, ray_scale, avg_bounces;
  uint32_t sim_seed;
  int *order;

  voice *voices;
  int voice_count;
  slot *slots;
  int slot_count;
  d3s_conv_plan plan;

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
  d3s_atomic_int master, mix_reverb;   /* биты float */
  struct { double delays[D3S_FDN_LINES], rt60, predelay; } fdn_msg[3];
  d3s_atomic_int fdn_box;
  int fdn_back;

  /* звуковой поток */
  int fdn_front;
  d3s_fdn fdn;
  d3s_limiter limiter;
  float master_level, reverb_level;
  int fdn_tail;                     /* сколько ещё блоков хвосту звучать */
  float *left, *right, *mono, *fdn_in, *stream;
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
  if (d3s_simulate(j->scene, j->S, j->head.pos, &j->air, &j->sim, &j->cancel, &field) == D3S_OK) {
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

const char *d3s_version(void) { return "0.1.0"; }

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
  c.max_voices = 64;
  c.reflection_voices = 16;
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
  if (c->max_voices < 1 || c->max_voices > 4096 || c->field_slots > 64 || c->worker_threads > 64) return 0;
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
  int i, b, fade;
  if (!out) return D3S_ERR_ARGUMENT;
  *out = NULL;
  if (!config_ok(&c)) return D3S_ERR_ARGUMENT;
  e = (d3s_engine *)calloc(1, sizeof *e);
  if (!e) return D3S_ERR_MEMORY;
  e->cfg = c;
  e->fs = c.sample_rate;
  e->block = b = (int)c.block_size;
  e->mix_direct = e->mix_reflections = 1;
  e->reverb = D3S_REVERB_CONVOLUTION;
  e->ray_scale = 1;
  e->master.v = e->mix_reverb.v = float_bits(1);
  e->master_level = e->reverb_level = 1;
  e->fdn_box.v = 1;
  e->fdn_back = 2;
  e->head.radius = c.head_radius;
  d3s_head_orient(&e->head, fwd, up);
  d3s_air_init(&e->air, 20, 45, 101.325);
  d3s_sinc_init();
  d3s_limiter_init(&e->limiter, e->fs);

  e->scene = d3s_snapshot_create(NULL);
  e->voices = (voice *)calloc(c.max_voices, sizeof *e->voices);
  e->order = (int *)malloc(c.max_voices * sizeof(int));
  e->slots = (slot *)calloc(D3S_MAX(1u, c.field_slots), sizeof *e->slots);
  e->left = (float *)calloc((size_t)b * 6 + D3S_SINC_TAPS, sizeof(float));
  if (!e->scene || !e->voices || !e->order || !e->slots || !e->left) goto no_memory;
  e->right = e->left + b;
  e->mono = e->right + b;
  e->fdn_in = e->mono + b;
  e->stream = e->fdn_in + b;
  if (!d3s_fdn_init(&e->fdn, e->fs)) goto no_memory;
  if (!d3s_conv_plan_init(&e->plan, b, (int)ceil(c.sim_seconds * e->fs))) goto no_memory;

  for (i = 0; i < (int)c.max_voices; i++) {
    e->voice_count = i + 1;
    if (!d3s_spat_init(&e->voices[i].spat, e->fs, c.max_path_seconds, b)) goto no_memory;
    e->voices[i].spat.fast_delay = !c.doppler;
  }
  fade = (int)(FADE_SECONDS * e->fs / (b * D3S_TAIL_RATIO) + 0.5);
  for (i = 0; i < (int)c.field_slots; i++) {
    e->slot_count = i + 1;
    e->slots[i].owner = -1;
    /* слоты начинают период вразнобой, чтобы их БПФ не совпадали */
    if (!d3s_conv_init(&e->slots[i].conv, &e->plan, i * 5, fade)) goto no_memory;
    d3s_store(&e->slots[i].idle, 1);
    e->slots[i].input = (float *)calloc((size_t)b, sizeof(float));
    if (!e->slots[i].input) goto no_memory;
  }

  if (c.worker_threads && c.field_slots) {
    if (d3s_mutex_init(&e->lock) || d3s_cond_init(&e->wake)) { d3s_engine_destroy(e); return D3S_ERR_THREAD; }
    e->lock_ready = 1;
    e->threads = (d3s_thread *)calloc(c.worker_threads, sizeof *e->threads);
    if (!e->threads) goto no_memory;
    for (i = 0; i < (int)c.worker_threads; i++) {
      if (d3s_thread_start(&e->threads[i], worker, e)) { d3s_engine_destroy(e); return D3S_ERR_THREAD; }
      e->thread_count = i + 1;
    }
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
  if (e->lock_ready) {
    d3s_mutex_lock(&e->lock);
    e->quit = 1;
    d3s_mutex_unlock(&e->lock);
    d3s_cond_broadcast(&e->wake);
    for (i = 0; i < e->thread_count; i++) d3s_thread_join(&e->threads[i]);
    d3s_cond_destroy(&e->wake);
    d3s_mutex_destroy(&e->lock);
  }
  free(e->threads);
  for (i = 0; i < e->slot_count; i++) {
    slot *s = &e->slots[i];
    d3s_snapshot_release(s->job.scene);
    d3s_kernel_free(s->job.kernel);
    d3s_kernel_free((d3s_kernel *)d3s_swap_ptr(&s->inbox, NULL));
    d3s_conv_free(&s->conv);
    free(s->input);
  }
  free_retired(e);
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    if (d3s_load(&v->state) != VOICE_FREE) d3s_sound_destroy(v->p.sound);
    d3s_spat_free(&v->spat);
  }
  d3s_conv_plan_free(&e->plan);
  d3s_fdn_free(&e->fdn);
  d3s_snapshot_release(e->scene);
  free(e->voices);
  free(e->order);
  free(e->slots);
  free(e->left);
  free(e);
}

/* ------------------------------------------------------------------ */
/*  Настройки                                                          */
/* ------------------------------------------------------------------ */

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
  to_array(position, e->head.pos);
  to_array(forward, f);
  to_array(up, u);
  d3s_head_orient(&e->head, f, u);
}

void d3s_engine_set_air(d3s_engine *e, float temperature, float humidity, float pressure) {
  if (!e || !isfinite(temperature) || !isfinite(humidity) || !isfinite(pressure)) return;
  d3s_air_init(&e->air, temperature, humidity, pressure);
  e->scene_version++;                /* поле тоже изменилось */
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

/* ------------------------------------------------------------------ */
/*  Голоса                                                             */
/* ------------------------------------------------------------------ */

#define INDEX_BITS 12               /* до 4096 голосов */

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
  return p;
}

static float clamp_pitch(float p) { return isfinite(p) ? (float)d3s_clamp(p, 0.01, 16) : 1; }

d3s_voice d3s_voice_play(d3s_engine *e, const d3s_voice_params *p) {
  int i;
  if (!e || !p || (!p->sound) == (!p->stream) || !finite3(p->position)) return 0;
  if (p->stream && (p->stream_channels < 1 || p->stream_channels > 2)) return 0;
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    if (d3s_load(&v->state) != VOICE_FREE) continue;
    v->generation = (v->generation + 1) & ((1u << (32 - INDEX_BITS)) - 1);
    if (!v->generation) v->generation = 1;
    v->p = *p;
    v->p.gain = finite_gain(p->gain);
    v->p.reverb = finite_gain(p->reverb);
    v->p.pitch = clamp_pitch(p->pitch);
    if (p->sound) d3s_add(&p->sound->refs, 1);
    v->slot = v->send = -1;
    memset(&v->info, 0, sizeof v->info);
    v->info.field_slot = -1;
    v->box.v = 1;                    /* звуковой поток голос ещё не трогает */
    v->back = 0;
    v->front = 2;
    d3s_store(&v->stop, 0);
    d3s_store(&v->paused, 0);
    d3s_store(&v->state, VOICE_NEW);
    return (v->generation << INDEX_BITS) | (uint32_t)i;
  }
  return 0;
}

void d3s_voice_stop(d3s_engine *e, d3s_voice id) {
  voice *v = voice_get(e, id);
  if (!v) return;
  if (d3s_load(&v->state) == VOICE_NEW) {   /* ещё не звучал */
    d3s_sound_destroy(v->p.sound);
    d3s_store(&v->state, VOICE_FREE);
  } else d3s_store(&v->stop, 1);
}

void d3s_voice_set_position(d3s_engine *e, d3s_voice id, d3s_vec3 position) {
  voice *v = voice_get(e, id);
  if (v && finite3(position)) v->p.position = position;
}

void d3s_voice_set_gain(d3s_engine *e, d3s_voice id, float gain) {
  voice *v = voice_get(e, id);
  if (v) v->p.gain = finite_gain(gain);
}

void d3s_voice_set_pitch(d3s_engine *e, d3s_voice id, float pitch) {
  voice *v = voice_get(e, id);
  if (v) v->p.pitch = clamp_pitch(pitch);
}

void d3s_voice_set_paused(d3s_engine *e, d3s_voice id, int paused) {
  voice *v = voice_get(e, id);
  if (v) d3s_store(&v->paused, paused != 0);
}

int d3s_voice_is_playing(const d3s_engine *e, d3s_voice id) {
  voice *v = voice_get(e, id);
  return v && !d3s_load(&v->stop) && d3s_load(&v->state) <= VOICE_PLAY;
}

d3s_result d3s_voice_get_info(const d3s_engine *e, d3s_voice id, d3s_voice_info *info) {
  voice *v = voice_get(e, id);
  if (!v || !info) return D3S_ERR_ARGUMENT;
  *info = v->info;
  return D3S_OK;
}

void d3s_engine_get_stats(const d3s_engine *e, d3s_stats *out) {
  int i;
  if (!e || !out) return;
  memset(out, 0, sizeof *out);
  for (i = 0; i < e->voice_count; i++) out->voices += d3s_load(&e->voices[i].state) != VOICE_FREE;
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
/*  Кадр                                                               */
/* ------------------------------------------------------------------ */

/* Голоса по убыванию громкости у слушателя (вставками: порядок почти не меняется). */
static int sort_voices(d3s_engine *e) {
  int i, j, n = 0;
  for (i = 0; i < e->voice_count; i++) {
    voice *v = &e->voices[i];
    int state = d3s_load(&v->state);
    double p[3], d;
    if (state == VOICE_FREE) continue;
    if (state == VOICE_DONE) {
      d3s_sound_destroy(v->p.sound);
      d3s_store(&v->state, VOICE_FREE);
      continue;
    }
    to_array(v->p.position, p);
    d = sqrt(dist2(p, e->head.pos));
    v->loud = v->p.flat ? 0 : v->p.gain / (float)D3S_MAX((double)e->cfg.min_distance, d);
    for (j = n++; j > 0 && e->voices[e->order[j - 1]].loud < v->loud; j--) e->order[j] = e->order[j - 1];
    e->order[j] = i;
  }
  return n;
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
 * Раздать голосам слоты поля; голоса идут от громких к тихим.
 *
 * Слот 0 всегда стоит у слушателя: рядом с ним рождается большинство коротких
 * звуков (шаги, выстрелы), и поле для них должно быть готово заранее.
 * У остальных слотов есть голос-владелец, за которым слот едет. Близкие голоса
 * делят слот. Когда слотов не хватает, заметно более громкий голос отбирает
 * слот у самого тихого, а остальные звучат в ближайший.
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
    if (v && (d3s_load(&v->state) == VOICE_FREE || v->slot != j)) s->owner = -1;
    s->loud = s->owner >= 0 ? v->loud : 0;
  }

  for (i = 0; i < count; i++) {
    const int id = e->order[i];
    voice *v = &e->voices[id];
    double p[3], nearest2 = INFINITY;
    int nearest = -1, spare = -1, quiet = -1, owner;
    if (v->p.flat || v->p.reverb <= 0) { v->slot = -1; continue; }
    to_array(v->p.position, p);
    owner = v->slot > 0 && e->slots[v->slot].owner == id;

    for (j = 0; j < e->slot_count; j++) {
      const slot *s = &e->slots[j];
      double d = s->used ? dist2(s->pos, p) : INFINITY;
      if (j == 0 || s->owner >= 0) {
        if (d < nearest2 && !(owner && (j == v->slot || (j && s->loud <= v->loud)))) { nearest2 = d; nearest = j; }
        if (j && (quiet < 0 || s->loud < e->slots[quiet].loud)) quiet = j;
      } else if (spare < 0 || (d <= join2 && s->ready) || !s->used
                 || (e->slots[spare].used && s->sim_at < e->slots[spare].sim_at)) {
        /* лучше всего свободный слот с готовым полем этого же места */
        const slot *b = spare < 0 ? NULL : &e->slots[spare];
        if (!b || !(b->ready && b->used && dist2(b->pos, p) <= join2)) spare = j;
      }
    }

    if (owner) {
      if (nearest2 > join2) { take_slot(e, v->slot, id, p, 0); continue; }
      e->slots[v->slot].owner = -1;            /* подошёл к чужому слоту — делим его */
      v->slot = nearest;
      continue;
    }
    if (v->slot >= 0 && (v->slot == 0 || e->slots[v->slot].owner >= 0)
        && dist2(e->slots[v->slot].pos, p) <= merge2) continue;
    if (nearest2 <= join2) { v->slot = nearest; continue; }
    if (spare >= 0) {
      take_slot(e, spare, id, p, !(e->slots[spare].ready && dist2(e->slots[spare].pos, p) <= join2));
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

/* Слот с готовым полем, куда голосу звучать сейчас. blocked — источник за преградой. */
static int choose_send(const d3s_engine *e, const voice *v, int blocked) {
  double best = INFINITY, p[3];
  int j, pick = -1;
  if (v->slot >= 0 && slot_audible(&e->slots[v->slot])) return v->slot;
  /* своё поле ещё считается или вводится: остаёмся в прежнем */
  if (v->send >= 0 && e->slots[v->send].ready && e->slots[v->send].generation == v->send_generation) return v->send;
  /* или берём ближайшее готовое — но не через стену: там другое помещение */
  to_array(v->p.position, p);
  for (j = 0; j < e->slot_count && !blocked; j++) {
    double d = dist2(e->slots[j].pos, p);
    if (slot_audible(&e->slots[j]) && d < best) { best = d; pick = j; }
  }
  /* больше некуда — в свой, хоть его поле ещё только нарастает */
  if (pick < 0 && v->slot >= 0 && e->slots[v->slot].ready) pick = v->slot;
  return pick;
}

/* Насколько слоту нужен пересчёт; 0 — не нужен. */
static double sim_need(const d3s_engine *e, const slot *s) {
  double age = e->time - s->sim_at, move2 = (double)e->cfg.sim_move_threshold * e->cfg.sim_move_threshold;
  const double *m = e->head.basis;
  const int listener = s == e->slots;
  double turn, moved;
  if ((!listener && s->owner < 0) || d3s_load(&s->job.state) != 0) return 0;
  if (!s->simulated) return listener ? 1e9 : 1e6 + s->loud;
  if (age < MIN_SIM_GAP) return 0;
  turn = -(m[6] * s->sim_forward[0] + m[7] * s->sim_forward[1] + m[8] * s->sim_forward[2]);
  if (s->sim_scene != e->scene_version) return 1e4 + age;
  moved = D3S_MAX(dist2(s->pos, s->sim_pos), dist2(e->head.pos, s->sim_head));
  if (moved > move2 || turn < 0.819) return 1e2 + age;        /* 35° */
  /* плановое уточнение — если что-то хоть немного сдвинулось */
  return age > e->cfg.sim_interval && (moved > 0.0025 || turn < 0.996) ? age : 0;
}

static void start_sims(d3s_engine *e) {
  int running = 0, limit = D3S_MAX(1, e->thread_count), i, k;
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
    s->sim_scene = e->scene_version;
    s->sim_at = e->time;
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
  } else if (s->mesh) {
    /* сетка: средний пробег и поглощение — пробными лучами из головы */
    double sum = 0, loss = 0;
    int hits = 0;
    for (i = 0; i < 64; i++) {
      double y = 1 - (2 * i + 1) / 64.0, r = sqrt(1 - y * y), a = i * 2.399963229728653, dir[3];
      d3s_hit hit;
      dir[0] = r * cos(a); dir[1] = y; dir[2] = r * sin(a);
      if (!d3s_trace(s, e->head.pos, dir, &hit)) continue;
      hits++;
      sum += hit.t;
      loss += 1 - s->surfaces[hit.surf].reflect[2];
    }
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
  return (float)level;
}

static void update_voice(d3s_engine *e, voice *v, int reflections, float fdn_level) {
  voice_msg *m = &v->msg[v->back];
  m->count = 0;
  m->slot = -1;
  m->gain = v->p.gain;
  m->pitch = v->p.pitch;
  m->field_gain = 0;
  m->fdn_gain = 0;

  if (!v->p.flat) {
    d3s_path paths[D3S_MAX_PATHS];
    d3s_occlusion occ;
    double S[3];
    int n = 1, i, b, g;
    to_array(v->p.position, S);
    d3s_direct_path(e->scene, &e->air, S, e->head.pos, e->cfg.min_distance, &paths[0], &occ);
    v->info.distance = (float)paths[0].dist;
    v->info.delay = (float)paths[0].delay;
    v->info.occlusion_db = (float)occ.loss_db;
    for (b = 0; b < D3S_BANDS; b++) v->info.bands[b] = (float)paths[0].bands[b];
    if (reflections) {
      n += d3s_image_paths(e->scene, &e->air, S, e->head.pos, e->cfg.min_distance, (int)e->cfg.reflection_order, paths + 1);
    }
    for (i = 0; i < n; i++) {
      d3s_tap *t = &m->taps[m->count];
      float k = paths[i].id ? e->mix_reflections : e->mix_direct;
      if (!d3s_binaural_tap(&paths[i], &e->head, e->air.c, t)) continue;
      for (b = 0; b < 2; b++) for (g = 0; g < 3; g++) t->gain[b][g] *= k;
      m->count++;
    }
    v->info.paths = m->count;
    if (e->reverb == D3S_REVERB_CONVOLUTION && v->p.reverb > 0) {
      v->send = choose_send(e, v, occ.blocked);
      if (v->send >= 0) {
        v->send_generation = e->slots[v->send].generation;
        m->slot = v->send;
        m->field_gain = v->p.reverb;
      }
    }
    if (e->reverb == D3S_REVERB_FDN) m->fdn_gain = v->p.reverb * fdn_level;
    v->info.field_slot = m->slot;
  }
  v->back = d3s_swap(&v->box, v->back | 4) & 3;
  if (d3s_load(&v->state) == VOICE_NEW) d3s_store(&v->state, VOICE_START);
}

void d3s_engine_update(d3s_engine *e, float dt) {
  float fdn_level = 0;
  int count, i;
  if (!e) return;
  if (isfinite(dt) && dt > 0) e->time += dt;
  free_retired(e);
  collect_jobs(e);
  count = sort_voices(e);
  if (e->reverb == D3S_REVERB_CONVOLUTION) {
    assign_slots(e, count);
    start_sims(e);
    if (!e->thread_count) collect_jobs(e);     /* расчёт уже прошёл на месте */
  } else if (e->reverb == D3S_REVERB_FDN) fdn_level = update_fdn(e);
  for (i = 0; i < count; i++) {
    update_voice(e, &e->voices[e->order[i]], i < (int)e->cfg.reflection_voices, fdn_level);
  }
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

/* Блок исходного сигнала. Возвращает 0, когда звук кончился. b == NULL — моно. */
static int voice_read(d3s_engine *e, voice *v, double pitch, float *a, float *b) {
  const int n = e->block;
  int i;
  if (v->p.stream) {
    int ch = (int)v->p.stream_channels;
    uint32_t count = v->p.stream(v->p.stream_user, e->stream, (uint32_t)n);
    int got = (int)D3S_MIN((uint32_t)n, count);
    for (i = 0; i < n; i++) {
      float x = i < got ? e->stream[i * ch] : 0, y = i < got ? e->stream[i * ch + ch - 1] : 0;
      if (b) { a[i] = x; b[i] = y; }
      else a[i] = ch == 2 ? 0.5f * (x + y) : x;
    }
    return got == n;
  } else {
    const d3s_sound *s = v->p.sound;
    const double base = s->rate / e->fs, r0 = v->pitch * base, r1 = pitch * base;
    const float *da = b ? s->data[0] : s->data[2];
    v->pitch = pitch;
    if (r0 == 1 && r1 == 1 && v->cursor == floor(v->cursor)) {   /* без пересчёта частоты */
      int at = (int)v->cursor;
      for (i = 0; i < n; i++, at++) {
        if (at >= s->frames) {
          if (!v->p.loop) { a[i] = 0; if (b) b[i] = 0; continue; }
          at = 0;
        }
        a[i] = da[at];
        if (b) b[i] = s->data[1][at];
      }
      v->cursor = at;
      return v->p.loop || at < s->frames;
    }
    for (i = 0; i < n; i++) {
      float tmp[D3S_SINC_TAPS];
      double r = r0 + (r1 - r0) * i / n;
      int at = (int)v->cursor;
      if (at >= s->frames) {
        if (!v->p.loop) { a[i] = 0; if (b) b[i] = 0; continue; }
        v->cursor = fmod(v->cursor, s->frames);
        at = (int)v->cursor;
      }
      a[i] = d3s_sinc_read(sound_window(s, da, at, v->p.loop, tmp), v->cursor - at, r);
      if (b) b[i] = d3s_sinc_read(sound_window(s, s->data[1], at, v->p.loop, tmp), v->cursor - at, r);
      v->cursor += r;
    }
    return v->p.loop || v->cursor < s->frames;
  }
}

static void ramp(float *x, int n, float from, float to) {
  float step = (to - from) / (float)n;
  int i;
  for (i = 0; i < n; i++) x[i] *= from + step * (float)(i + 1);
}

static void add_ramp(float *D3S_RESTRICT out, const float *D3S_RESTRICT in, int n, float from, float to) {
  float step = (to - from) / (float)n;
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

static int render_voice(d3s_engine *e, voice *v, float *l, float *r) {
  const int n = e->block;
  const voice_msg *m;
  float target, side[D3S_MAX_BLOCK];
  int state = d3s_load(&v->state), stopping, paused, fdn = 0;
  if (state < VOICE_START || state > VOICE_DRAIN) return 0;

  if (d3s_load(&v->box) & 4) {
    v->front = d3s_swap(&v->box, v->front) & 3;
    m = &v->msg[v->front];
    if (state == VOICE_START) {
      /* атака не сглаживается: первый отсчёт щелчка или удара должен дойти целым */
      d3s_spat_reset(&v->spat);
      v->cursor = 0;
      v->pitch = m->pitch;
      v->level = m->gain;
      v->audio_slot = m->slot;
      v->field_level = m->field_gain;
      v->fdn_level = m->fdn_gain;
      d3s_spat_set_taps(&v->spat, m->taps, m->count);
      state = VOICE_PLAY;
      d3s_store(&v->state, state);
    } else d3s_spat_set_taps(&v->spat, m->taps, m->count);
  }
  m = &v->msg[v->front];

  stopping = d3s_load(&v->stop);
  paused = d3s_load(&v->paused);
  target = stopping || paused ? 0 : m->gain;
  if (state == VOICE_PLAY) {
    int more = 1;
    if (v->level > 0 || !(stopping || paused)) {
      more = voice_read(e, v, m->pitch, e->mono, v->p.flat ? side : NULL);
      ramp(e->mono, n, v->level, target);
      if (v->p.flat) ramp(side, n, v->level, target);
    } else {
      memset(e->mono, 0, (size_t)n * sizeof(float));
      memset(side, 0, (size_t)n * sizeof(float));
    }
    v->level = target;
    if (!more || stopping) {
      state = VOICE_DRAIN;
      v->drain = v->p.flat ? 0 : (int)((e->cfg.max_path_seconds + DRAIN_EXTRA) * e->fs / n) + 1;
      d3s_store(&v->state, state);
    }
  } else {
    memset(e->mono, 0, (size_t)n * sizeof(float));
    memset(side, 0, (size_t)n * sizeof(float));
  }

  if (v->p.flat) {
    int i;
    for (i = 0; i < n; i++) { l[i] += e->mono[i]; r[i] += side[i]; }
  } else {
    d3s_spat_process(&v->spat, e->mono, l, r, n);
    if (m->slot == v->audio_slot) slot_send(e, m->slot, e->mono, v->field_level, m->field_gain);
    else {
      slot_send(e, v->audio_slot, e->mono, v->field_level, 0);
      slot_send(e, m->slot, e->mono, 0, m->field_gain);
      v->audio_slot = m->slot;
    }
    v->field_level = m->field_gain;
    if (v->fdn_level > 0 || m->fdn_gain > 0) {
      add_ramp(e->fdn_in, e->mono, n, v->fdn_level, m->fdn_gain);
      v->fdn_level = m->fdn_gain;
      fdn = 1;
    }
  }
  if (state == VOICE_DRAIN && --v->drain <= 0) d3s_store(&v->state, VOICE_DONE);
  return fdn;
}

static void render_block(d3s_engine *e) {
  const int n = e->block;
  float *l = e->left, *r = e->right;
  float master = bits_float(d3s_load(&e->master)), reverb = bits_float(d3s_load(&e->mix_reverb));
  int i, fdn = 0;
  memset(l, 0, (size_t)n * sizeof(float));
  memset(r, 0, (size_t)n * sizeof(float));
  memset(e->fdn_in, 0, (size_t)n * sizeof(float));
  for (i = 0; i < e->slot_count; i++) e->slots[i].has_input = 0;
  for (i = 0; i < e->voice_count; i++) fdn |= render_voice(e, &e->voices[i], l, r);

  for (i = 0; i < e->slot_count; i++) {
    slot *s = &e->slots[i];
    int w = d3s_load(&e->retire_w), next = (w + 1) & (RETIRE_SIZE - 1);
    d3s_kernel *old;
    if (d3s_conv_can_accept(&s->conv) && d3s_load_ptr(&s->inbox)) {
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
    float *wl = e->mono, *wr = e->stream;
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
  d3s_limiter_process(&e->limiter, l, r, n);
}

void d3s_engine_render(d3s_engine *e, float *out, uint32_t frames) {
  uint32_t ftz;
  if (!out) return;
  if (!e) { memset(out, 0, (size_t)frames * 2 * sizeof(float)); return; }
  ftz = d3s_ftz_enter();
  while (frames) {
    int at, take, i;
    if (!e->ready) { render_block(e); e->ready = e->block; }
    at = e->block - e->ready;
    take = (int)D3S_MIN(frames, (uint32_t)e->ready);
    for (i = 0; i < take; i++) { *out++ = e->left[at + i]; *out++ = e->right[at + i]; }
    e->ready -= take;
    frames -= (uint32_t)take;
  }
  d3s_ftz_leave(ftz);
}

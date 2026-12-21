/* Внутренний заголовок: обработка сигнала в звуковом потоке. Без malloc и блокировок. */
#ifndef D3S_DSP_H
#define D3S_DSP_H

#include "acoustics.h"

#define D3S_MAX_BLOCK 1024

/* ---------------- БПФ ---------------- */

/*
 * Комплексное БПФ с раздельными re/im. Прямое отдаёт спектр в бит-реверсном
 * порядке, обратное его же принимает: для свёртки порядок не важен, и
 * перестановка не нужна.
 */
typedef struct d3s_fft { int n; float *cosv, *sinv; } d3s_fft;
int d3s_fft_init(d3s_fft *f, int n);
void d3s_fft_free(d3s_fft *f);
void d3s_fft_forward(const d3s_fft *f, float *D3S_RESTRICT re, float *D3S_RESTRICT im);
void d3s_fft_inverse(const d3s_fft *f, float *D3S_RESTRICT re, float *D3S_RESTRICT im);   /* без деления на n */

/* ---------------- спатиализатор ---------------- */

typedef struct d3s_tap_state {
  int active, moving;            /* moving — ждёт тишины, чтобы сменить задержку скачком */
  double delay[2], target_delay[2];
  float gain[2][3], target[2][3];
} d3s_tap_state;

typedef struct d3s_biquad { double x1, x2, y1, y2; } d3s_biquad;

/*
 * Один источник: сигнал делится на три полосы, и каждый путь читает их
 * из кольца со своей задержкой на каждое ухо.
 */
typedef struct d3s_spatializer {
  double fs;
  int ring, guard, w;
  float *buf[3];
  float low, mid;                /* состояния однополюсников */
  d3s_tap_state taps[D3S_MAX_PATHS];
  double notch_hz, notch_db, target_hz, target_db;
  d3s_biquad notch[2];
  int fast_delay;                /* доплер выключен: задержки догоняют быстрее */
} d3s_spatializer;

/* Память под кольцо выделяется один раз. */
int d3s_spat_init(d3s_spatializer *s, double fs, double max_seconds, int max_block);
void d3s_spat_free(d3s_spatializer *s);
void d3s_spat_reset(d3s_spatializer *s);
void d3s_spat_set_taps(d3s_spatializer *s, const d3s_tap *taps, int count);
/* Прибавляет к l и r; n <= max_block */
void d3s_spat_process(d3s_spatializer *s, const float *in, float *l, float *r, int n);

/* ---------------- FDN ---------------- */

#define D3S_FDN_LINES 8
typedef struct d3s_fdn {
  double fs;
  int line_size, pre_size, pre_w;
  struct { float *buf; int w; double len, target, g, lp, phase; } line[D3S_FDN_LINES];
  struct { float *buf; int size, len, w; } ap[4];
  float *pre, *memory;
  size_t memory_size;
  double pre_len, target_pre, rt60, damp, target_damp;
} d3s_fdn;
int d3s_fdn_init(d3s_fdn *f, double fs);
void d3s_fdn_free(d3s_fdn *f);
void d3s_fdn_set(d3s_fdn *f, const double delays[D3S_FDN_LINES], double rt60, double damp, double predelay);
void d3s_fdn_process(d3s_fdn *f, const float *in, float *l, float *r, int n);   /* прибавляет */

/* ---------------- свёртка ---------------- */

/*
 * Свёртка без добавленной задержки, разделы двух размеров: начало ИХ режется
 * на куски по B отсчётов, остальное — по 8B. Работа над длинными разделами
 * размазана на 8 блоков, поэтому нагрузка ровная.
 */
#define D3S_TAIL_RATIO 8
#define D3S_HEAD_PARTS (2 * D3S_TAIL_RATIO)

typedef struct d3s_conv_plan { int block, tail_parts; d3s_fft head, tail; } d3s_conv_plan;
int d3s_conv_plan_init(d3s_conv_plan *p, int block, int max_ir);
void d3s_conv_plan_free(d3s_conv_plan *p);

/* Спектры ИХ: левое ухо — вещественная часть, правое — мнимая. */
typedef struct d3s_kernel { int seq, head, tail; float *hr, *hi, *tr, *ti; } d3s_kernel;
d3s_kernel *d3s_kernel_create(const d3s_conv_plan *p, const float *l, const float *r, int n);
void d3s_kernel_free(d3s_kernel *k);

typedef struct d3s_convolver {
  const d3s_conv_plan *plan;
  float *memory;
  float *head_re, *head_im, *tail_re, *tail_im;   /* спектры прошлого входа */
  float *input;                  /* два последних длинных раздела */
  float *acc_re[2], *acc_im[2];  /* накопители длинных разделов: текущая и новая ИХ */
  float *ready[2][2];            /* [ИХ][ухо]: готовый хвост на текущий период */
  float *tmp_re, *tmp_im;
  int head_pos, tail_pos, phase, quiet, fade_total;
  int fade;                      /* -1 — нет, 0 — подготовка, 1.. — номер периода перехода */
  d3s_kernel *kernel, *next;
} d3s_convolver;

int d3s_conv_init(d3s_convolver *c, const d3s_conv_plan *p, int phase, int fade_periods);
void d3s_conv_free(d3s_convolver *c);     /* вместе с ИХ */
int d3s_conv_idle(const d3s_convolver *c);   /* вся память — нули */
int d3s_conv_can_accept(const d3s_convolver *c);
/* Начать переход к новой ИХ; владение переходит свёртке. */
void d3s_conv_accept(d3s_convolver *c, d3s_kernel *k);
/* in == NULL — тишина. Прибавляет блок к l и r. Возвращает отслужившую ИХ или NULL. */
d3s_kernel *d3s_conv_process(d3s_convolver *c, const float *in, float *l, float *r, float gain0, float gain1);

/* ---------------- ресемплер ---------------- */

#define D3S_SINC_TAPS 32
void d3s_sinc_init(void);        /* таблицы общие; вызывать до звукового потока */
/* 32 отсчёта вокруг позиции: p[15] — целая часть, frac — дробная. */
float d3s_sinc_read(const float *p, double frac, double ratio);

/* ---------------- лимитер ---------------- */

#define D3S_LIMIT_LOOKAHEAD 64
typedef struct d3s_limiter {
  float delay[2][D3S_LIMIT_LOOKAHEAD];
  float want[D3S_LIMIT_LOOKAHEAD], held[D3S_LIMIT_LOOKAHEAD];
  int pos;
  double sum;
  float env, release;
} d3s_limiter;
void d3s_limiter_init(d3s_limiter *m, double fs);
void d3s_limiter_process(d3s_limiter *m, float *l, float *r, int n);

#endif

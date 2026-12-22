#include "dsp.h"

int d3s_conv_plan_init(d3s_conv_plan *p, int block, int max_ir) {
  int t = block * D3S_TAIL_RATIO;
  memset(p, 0, sizeof *p);
  p->block = block;
  p->tail_parts = D3S_MAX(0, (max_ir - 2 * t + t - 1) / t);
  return d3s_fft_init(&p->head, block * 2) && d3s_fft_init(&p->tail, t * 2);
}

void d3s_conv_plan_free(d3s_conv_plan *p) {
  d3s_fft_free(&p->head);
  d3s_fft_free(&p->tail);
}

/* Спектры кусков ИХ длиной part, начиная с from. */
static void kernel_parts(const d3s_fft *f, const float *l, const float *r, int n, int from, int parts, float *re, float *im) {
  int part = f->n / 2, i, k;
  float norm = 1.0f / (float)f->n;
  for (k = 0; k < parts; k++, re += f->n, im += f->n) {
    int at = from + k * part, len = D3S_MIN(part, n - at);
    for (i = 0; i < len; i++) { re[i] = l[at + i] * norm; im[i] = r[at + i] * norm; }
    d3s_fft_forward(f, re, im);
  }
}

d3s_kernel *d3s_kernel_create(const d3s_conv_plan *p, const float *l, const float *r, int n) {
  int b = p->block, t = b * D3S_TAIL_RATIO;
  size_t hs, ts;
  d3s_kernel *k = (d3s_kernel *)d3s_calloc(1, sizeof *k);
  if (!k) return NULL;
  if (n <= 0) return k;            /* пустая ИХ: тишина */
  n = D3S_MIN(n, (p->tail_parts + 2) * t);
  k->head = D3S_MIN(D3S_HEAD_PARTS, (n + b - 1) / b);
  k->tail = D3S_MAX(0, (n - 2 * t + t - 1) / t);
  hs = (size_t)k->head * 2 * b;
  ts = (size_t)k->tail * 2 * t;
  k->hr = (float *)d3s_calloc((hs + ts) * 2, sizeof(float));
  if (!k->hr) { d3s_free(k); return NULL; }
  k->hi = k->hr + hs;
  k->tr = k->hi + hs;
  k->ti = k->tr + ts;
  kernel_parts(&p->head, l, r, n, 0, k->head, k->hr, k->hi);
  kernel_parts(&p->tail, l, r, n, 2 * t, k->tail, k->tr, k->ti);
  return k;
}

void d3s_kernel_free(d3s_kernel *k) {
  if (!k) return;
  d3s_free(k->hr);
  d3s_free(k);
}

/* Через столько блоков тишины вся память свёртки — нули. */
static int memory_blocks(const d3s_conv_plan *p) { return (p->tail_parts + 4) * D3S_TAIL_RATIO; }

int d3s_conv_init(d3s_convolver *c, const d3s_conv_plan *p, int phase, int fade_periods) {
  size_t h = (size_t)p->block * 2, t = h * D3S_TAIL_RATIO;
  size_t total = h * D3S_HEAD_PARTS * 2 + t * p->tail_parts * 2 + t + t * 4 + t * 2 + t * 2;
  float *m;
  int i;
  memset(c, 0, sizeof *c);
  m = c->memory = (float *)d3s_calloc(total, sizeof(float));
  if (!m) return 0;
  c->plan = p;
  c->head_re = m; m += h * D3S_HEAD_PARTS;
  c->head_im = m; m += h * D3S_HEAD_PARTS;
  c->tail_re = m; m += t * p->tail_parts;
  c->tail_im = m; m += t * p->tail_parts;
  c->input = m; m += t;
  for (i = 0; i < 2; i++) {
    c->acc_re[i] = m; m += t;
    c->acc_im[i] = m; m += t;
    c->ready[i][0] = m; m += t / 2;
    c->ready[i][1] = m; m += t / 2;
  }
  c->tmp_re = m; m += t;
  c->tmp_im = m;
  c->phase = phase % D3S_TAIL_RATIO;
  c->fade = -1;
  c->quiet = memory_blocks(p);     /* память пуста — свёртка «спит» с рождения */
  c->fade_total = D3S_MAX(1, fade_periods);
  return 1;
}

void d3s_conv_free(d3s_convolver *c) {
  d3s_kernel_free(c->kernel);
  d3s_kernel_free(c->next);
  d3s_free(c->memory);
  memset(c, 0, sizeof *c);
}

int d3s_conv_idle(const d3s_convolver *c) { return c->quiet >= memory_blocks(c->plan); }
int d3s_conv_can_accept(const d3s_convolver *c) { return !c->next; }
void d3s_conv_accept(d3s_convolver *c, d3s_kernel *k) { c->next = k; }

static void mac(float *D3S_RESTRICT yr, float *D3S_RESTRICT yi, const float *D3S_RESTRICT xr, const float *D3S_RESTRICT xi,
                const float *D3S_RESTRICT hr, const float *D3S_RESTRICT hi, int n) {
  int i;
  for (i = 0; i < n; i++) {
    yr[i] += xr[i] * hr[i] - xi[i] * hi[i];
    yi[i] += xr[i] * hi[i] + xi[i] * hr[i];
  }
}

/* Доля длинных разделов, которую надо посчитать в текущем блоке. */
static void tail_work(d3s_convolver *c, const d3s_kernel *k, int slot) {
  int n = c->plan->tail.n, parts = c->plan->tail_parts, i, from, to;
  if (!k || !k->tail) return;
  from = k->tail * c->phase / D3S_TAIL_RATIO;
  to = k->tail * (c->phase + 1) / D3S_TAIL_RATIO;
  for (i = from; i < to; i++) {
    int at = c->tail_pos - i;
    size_t x;
    if (at < 0) at += parts;
    x = (size_t)at * n;
    mac(c->acc_re[slot], c->acc_im[slot], c->tail_re + x, c->tail_im + x, k->tr + (size_t)i * n, k->ti + (size_t)i * n, n);
  }
}

static void tail_finish(d3s_convolver *c, const d3s_kernel *k, int slot) {
  int n = c->plan->tail.n;
  size_t half = (size_t)(n / 2) * sizeof(float);
  if (!k || !k->tail) {
    memset(c->ready[slot][0], 0, half);
    memset(c->ready[slot][1], 0, half);
    return;
  }
  d3s_fft_inverse(&c->plan->tail, c->acc_re[slot], c->acc_im[slot]);
  memcpy(c->ready[slot][0], c->acc_re[slot] + n / 2, half);
  memcpy(c->ready[slot][1], c->acc_im[slot] + n / 2, half);
  memset(c->acc_re[slot], 0, half * 2);
  memset(c->acc_im[slot], 0, half * 2);
}

static void head_output(d3s_convolver *c, const d3s_kernel *k) {
  int n = c->plan->head.n, i;
  memset(c->tmp_re, 0, (size_t)n * sizeof(float));
  memset(c->tmp_im, 0, (size_t)n * sizeof(float));
  if (!k || !k->head) return;
  for (i = 0; i < k->head; i++) {
    size_t x = (size_t)((c->head_pos - i) & (D3S_HEAD_PARTS - 1)) * n;
    mac(c->tmp_re, c->tmp_im, c->head_re + x, c->head_im + x, k->hr + (size_t)i * n, k->hi + (size_t)i * n, n);
  }
  d3s_fft_inverse(&c->plan->head, c->tmp_re, c->tmp_im);
}

d3s_kernel *d3s_conv_process(d3s_convolver *c, const float *in, float *l, float *r, float gain0, float gain1) {
  const d3s_conv_plan *p = c->plan;
  const int b = p->block, t = b * D3S_TAIL_RATIO;
  d3s_kernel *done = NULL;
  size_t x;
  int i, slot;

  /* Память пуста — переходить не с чего, ИХ меняется сразу, до входа: иначе
     начало звука попало бы в плавный ввод и потеряло хвост. */
  if (d3s_conv_idle(c)) {
    if (c->next) { done = c->kernel; c->kernel = c->next; c->next = NULL; }
    c->fade = -1;
  }
  if (in) c->quiet = 0;
  else if (!d3s_conv_idle(c)) c->quiet++;
  if (d3s_conv_idle(c)) return done;

  if (c->phase == 0) {
    if (c->fade >= c->fade_total) {      /* переход закончен */
      done = c->kernel;
      c->kernel = c->next;
      c->next = NULL;
      c->fade = -1;
      memcpy(c->ready[0][0], c->ready[1][0], (size_t)t * sizeof(float));
      memcpy(c->ready[0][1], c->ready[1][1], (size_t)t * sizeof(float));
    } else if (c->next) {
      c->fade++;                         /* -1 → 0: первый период только копим хвост */
    }
    if (p->tail_parts) {
      c->tail_pos = c->tail_pos + 1 == p->tail_parts ? 0 : c->tail_pos + 1;
      x = (size_t)c->tail_pos * p->tail.n;
      memcpy(c->tail_re + x, c->input, (size_t)p->tail.n * sizeof(float));
      memset(c->tail_im + x, 0, (size_t)p->tail.n * sizeof(float));
      d3s_fft_forward(&p->tail, c->tail_re + x, c->tail_im + x);
    }
    memcpy(c->input, c->input + t, (size_t)t * sizeof(float));
  }

  /* вход: окно из прошлого и нового блока */
  c->head_pos = (c->head_pos + 1) & (D3S_HEAD_PARTS - 1);
  x = (size_t)c->head_pos * p->head.n;
  {
    float *now = c->input + t + c->phase * b;
    if (in) memcpy(now, in, (size_t)b * sizeof(float));
    else memset(now, 0, (size_t)b * sizeof(float));
    memcpy(c->head_re + x, now - b, (size_t)b * 2 * sizeof(float));
  }
  memset(c->head_im + x, 0, (size_t)p->head.n * sizeof(float));
  d3s_fft_forward(&p->head, c->head_re + x, c->head_im + x);

  for (slot = 0; slot < (c->fade >= 1 ? 2 : 1); slot++) {
    const float *tl = c->ready[slot][0] + c->phase * b, *tr = c->ready[slot][1] + c->phase * b;
    const float *hl, *hr;
    float w0 = 1, w1 = 1, g0, step;
    if (c->fade >= 1) {
      float at = (float)((c->fade - 1) * D3S_TAIL_RATIO + c->phase), all = (float)(c->fade_total * D3S_TAIL_RATIO);
      w0 = at / all;
      w1 = (at + 1) / all;
      if (!slot) { w0 = 1 - w0; w1 = 1 - w1; }
    }
    head_output(c, slot ? c->next : c->kernel);
    hl = c->tmp_re + b;
    hr = c->tmp_im + b;
    g0 = gain0 * w0;
    step = (gain1 * w1 - g0) / (float)b;
    for (i = 0; i < b; i++) {
      float g = g0 + step * (float)(i + 1);
      l[i] += (hl[i] + tl[i]) * g;
      r[i] += (hr[i] + tr[i]) * g;
    }
  }

  tail_work(c, c->kernel, 0);
  if (c->fade >= 0) tail_work(c, c->next, 1);
  if (c->phase == D3S_TAIL_RATIO - 1) {
    tail_finish(c, c->kernel, 0);
    if (c->fade >= 0) tail_finish(c, c->next, 1);
  }
  c->phase = (c->phase + 1) % D3S_TAIL_RATIO;
  return done;
}

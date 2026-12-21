/*
 * Бинауральный спатиализатор. Порт src/audio/worklets/spatializer.js.
 *
 * Отличие от JS — в порядке: на полосы делится сам сигнал до кольца, а не
 * каждый отвод после него. Результат тот же (фильтры линейны), но вместо двух
 * рекурсивных фильтров на отвод остаётся короткая свёртка, которая ложится в SIMD.
 */
#include "dsp.h"

#define GUARD_EXTRA 8
#define JUMP_SECONDS 0.02          /* скачок длиннее 7 м — телепорт, а не доплер */
#define GAIN_TAU 0.006
#define SILENT 1e-6f

int d3s_spat_init(d3s_spatializer *s, double fs, double max_seconds, int max_block) {
  int i;
  memset(s, 0, sizeof *s);
  s->fs = fs;
  s->guard = max_block + GUARD_EXTRA;
  s->ring = (int)ceil(fs * max_seconds) + s->guard;
  s->buf[0] = (float *)malloc((size_t)(s->ring + s->guard) * 3 * sizeof(float));
  if (!s->buf[0]) return 0;
  for (i = 1; i < 3; i++) s->buf[i] = s->buf[0] + (size_t)(s->ring + s->guard) * i;
  d3s_spat_reset(s);
  return 1;
}

void d3s_spat_free(d3s_spatializer *s) { free(s->buf[0]); memset(s, 0, sizeof *s); }

void d3s_spat_reset(d3s_spatializer *s) {
  memset(s->buf[0], 0, (size_t)(s->ring + s->guard) * 3 * sizeof(float));
  memset(s->taps, 0, sizeof s->taps);
  memset(s->notch, 0, sizeof s->notch);
  s->low = s->mid = 0;
  s->w = 0;
  s->notch_hz = s->target_hz = 8000;
  s->notch_db = s->target_db = 0;
}

void d3s_spat_set_taps(d3s_spatializer *s, const d3s_tap *taps, int count) {
  int i, e;
  for (i = 0; i < D3S_MAX_PATHS; i++) memset(s->taps[i].target, 0, sizeof s->taps[i].target);
  s->target_db = 0;
  for (i = 0; i < count; i++) {
    const d3s_tap *t = &taps[i];
    d3s_tap_state *q = &s->taps[t->id];
    double jump = 0;
    for (e = 0; e < 2; e++) {
      q->target_delay[e] = d3s_clamp(t->delay[e] * s->fs, 2, s->ring - s->guard);
      jump = D3S_MAX(jump, fabs(q->target_delay[e] - q->delay[e]));
    }
    memcpy(q->target, t->gain, sizeof q->target);
    if (!q->active) {
      q->active = 1;
      q->moving = 0;
      memcpy(q->delay, q->target_delay, sizeof q->delay);
      memset(q->gain, 0, sizeof q->gain);
    } else {
      q->moving = jump > JUMP_SECONDS * s->fs;
    }
    if (t->id == 0 && t->notch_hz > 0) { s->target_hz = t->notch_hz; s->target_db = t->notch_db; }
  }
}

static float gain_sum(float g[2][3]) {
  return g[0][0] + g[0][1] + g[0][2] + g[1][0] + g[1][1] + g[1][2];
}

/* Катмулл–Ром между y1 (f = 0) и y2 (f = 1). */
static inline void cubic(float f, float w[4]) {
  w[0] = ((-0.5f * f + 1) * f - 0.5f) * f;
  w[1] = (1.5f * f - 2.5f) * f * f + 1;
  w[2] = ((-1.5f * f + 2) * f + 0.5f) * f;
  w[3] = (0.5f * f - 0.5f) * f * f;
}

static void tap_still(const float *D3S_RESTRICT a, const float *D3S_RESTRICT b, const float *D3S_RESTRICT c,
                      const float w[4], const float target[3], const float diff[3],
                      const float *D3S_RESTRICT decay, float *D3S_RESTRICT out, int n) {
  const float w0 = w[0], w1 = w[1], w2 = w[2], w3 = w[3];
  const float t0 = target[0], t1 = target[1], t2 = target[2], d0 = diff[0], d1 = diff[1], d2 = diff[2];
  int i;
  for (i = 0; i < n; i++) {
    float k = decay[i];
    out[i] += (t0 + d0 * k) * (w0 * a[i] + w1 * a[i + 1] + w2 * a[i + 2] + w3 * a[i + 3])
            + (t1 + d1 * k) * (w0 * b[i] + w1 * b[i + 1] + w2 * b[i + 2] + w3 * b[i + 3])
            + (t2 + d2 * k) * (w0 * c[i] + w1 * c[i + 1] + w2 * c[i + 2] + w3 * c[i + 3]);
  }
}

/* То же с дробной частью задержки f, своей у каждого отсчёта. */
static void tap_run(const float *D3S_RESTRICT a, const float *D3S_RESTRICT b, const float *D3S_RESTRICT c,
                    const float *D3S_RESTRICT f, const float target[3], const float diff[3],
                    const float *D3S_RESTRICT decay, float *D3S_RESTRICT out, int n) {
  const float t0 = target[0], t1 = target[1], t2 = target[2], d0 = diff[0], d1 = diff[1], d2 = diff[2];
  int i;
  for (i = 0; i < n; i++) {
    float k = decay[i], w[4];
    cubic(f[i], w);
    out[i] += (t0 + d0 * k) * (w[0] * a[i] + w[1] * a[i + 1] + w[2] * a[i + 2] + w[3] * a[i + 3])
            + (t1 + d1 * k) * (w[0] * b[i] + w[1] * b[i + 1] + w[2] * b[i + 2] + w[3] * b[i + 3])
            + (t2 + d2 * k) * (w[0] * c[i] + w[1] * c[i + 1] + w[2] * c[i + 2] + w[3] * c[i + 3]);
  }
}

/*
 * Отвод с меняющейся задержкой: отсюда берётся доплер. Целая часть задержки
 * стоит на месте десятки отсчётов подряд, поэтому блок режется на отрезки
 * с постоянной целой частью, а внутри отрезка чтение идёт подряд.
 */
static void tap_moving(const d3s_spatializer *s, double target_delay, double diff_delay, const float *delay_decay,
                       const float target[3], const float diff[3], const float *decay, float *out, int n) {
  /* целая часть цели отдельно: во float остаётся малое число, точности хватает */
  const int base = (int)target_delay;
  const float rest = (float)(target_delay - base), move = (float)diff_delay;
  float frac[D3S_MAX_BLOCK];
  int whole[D3S_MAX_BLOCK];
  int i, from, to;
  for (i = 0; i < n; i++) {
    float d = rest + move * delay_decay[i];
    int up = (int)d;
    up += d > (float)up;                     /* округление вверх */
    whole[i] = up;
    frac[i] = (float)up - d;
  }
  for (from = 0; from < n; from = to) {
    int at = s->w + from - base - whole[from];
    for (to = from + 1; to < n && whole[to] == whole[from]; to++) {}
    if (at < 0) at += s->ring;
    at = at ? at - 1 : s->ring - 1;          /* защитная зона повторяет начало кольца */
    tap_run(s->buf[0] + at, s->buf[1] + at, s->buf[2] + at, frac + from, target, diff, decay + from, out + from, to - from);
  }
}

static void write_ring(d3s_spatializer *s, int band, const float *src, int n) {
  float *buf = s->buf[band];
  int first = D3S_MIN(n, s->ring - s->w);
  memcpy(buf + s->w, src, (size_t)first * sizeof(float));
  if (first < n) memcpy(buf, src + first, (size_t)(n - first) * sizeof(float));
  /* копия начала за концом: чтение на блок вперёд не заворачивается */
  if (s->w < s->guard || first < n) memcpy(buf + s->ring, buf, (size_t)s->guard * sizeof(float));
}

/* Peaking EQ (RBJ), отрицательное усиление — вырез. */
static void notch_process(d3s_spatializer *s, float *ear[2], int n) {
  double A = pow(10, s->notch_db / 40), w = 2 * D3S_PI * D3S_MIN(s->notch_hz, s->fs * 0.45) / s->fs;
  double alpha = sin(w) / (2 * 1.6), cw = cos(w), a0 = 1 + alpha / A;
  double b0 = (1 + alpha * A) / a0, b1 = -2 * cw / a0, b2 = (1 - alpha * A) / a0, a2 = (1 - alpha / A) / a0;
  int e, i;
  for (e = 0; e < 2; e++) {
    d3s_biquad q = s->notch[e];
    for (i = 0; i < n; i++) {
      double x = ear[e][i], y = b0 * x + b1 * q.x1 + b2 * q.x2 - b1 * q.y1 - a2 * q.y2;
      q.x2 = q.x1; q.x1 = x;
      q.y2 = q.y1; q.y1 = y;
      ear[e][i] = (float)y;
    }
    s->notch[e] = q;
  }
}

void d3s_spat_process(d3s_spatializer *s, const float *in, float *l, float *r, int n) {
  float band[3][D3S_MAX_BLOCK], decay[D3S_MAX_BLOCK], delay_decay[D3S_MAX_BLOCK];
  float direct[2][D3S_MAX_BLOCK];
  float *ear[2], *out[2];
  const float a_low = (float)(1 - exp(-2 * D3S_PI * 500 / s->fs));
  const float a_mid = (float)(1 - exp(-2 * D3S_PI * 4000 / s->fs));
  const double kg = exp(-1 / (GAIN_TAU * s->fs));
  const double kd = exp(-1 / ((s->fast_delay ? 0.0015 : 0.008) * s->fs));
  const double kn = 1 - pow(0.75, n / 128.0);
  double g = 1, d = 1;
  int i, e, t, b;

  for (i = 0; i < n; i++) {
    float rest;
    s->low += a_low * (in[i] - s->low);
    rest = in[i] - s->low;
    s->mid += a_mid * (rest - s->mid);
    band[0][i] = s->low;
    band[1][i] = s->mid;
    band[2][i] = rest - s->mid;
    g *= kg;
    d *= kd;
    decay[i] = (float)g;
    delay_decay[i] = (float)d;
  }
  for (b = 0; b < 3; b++) write_ring(s, b, band[b], n);

  s->notch_hz += (s->target_hz - s->notch_hz) * kn;
  s->notch_db += (s->target_db - s->notch_db) * kn;
  memset(direct[0], 0, (size_t)n * sizeof(float));
  memset(direct[1], 0, (size_t)n * sizeof(float));
  ear[0] = direct[0];
  ear[1] = direct[1];
  out[0] = l;
  out[1] = r;

  for (t = 0; t < D3S_MAX_PATHS; t++) {
    d3s_tap_state *q = &s->taps[t];
    float **dst = t ? out : ear;
    static const float silence[3] = {0, 0, 0};
    if (!q->active) continue;
    if (gain_sum(q->gain) < SILENT) {
      if (q->moving) { memcpy(q->delay, q->target_delay, sizeof q->delay); q->moving = 0; }
      else if (gain_sum(q->target) < SILENT) { q->active = 0; continue; }
    }
    for (e = 0; e < 2; e++) {
      const float *target = q->moving ? silence : q->target[e];
      double goal = q->moving ? q->delay[e] : q->target_delay[e], move = q->delay[e] - goal;
      float diff[3];
      for (b = 0; b < 3; b++) diff[b] = q->gain[e][b] - target[b];
      if (fabs(move) < 1e-3) {
        double pos = s->w - goal;
        float w[4];
        int at;
        if (pos < 0) pos += s->ring;
        at = (int)pos;
        cubic((float)(pos - at), w);
        at = at ? at - 1 : s->ring - 1;
        q->delay[e] = goal;
        tap_still(s->buf[0] + at, s->buf[1] + at, s->buf[2] + at, w, target, diff, decay, dst[e], n);
      } else {
        tap_moving(s, goal, move, delay_decay, target, diff, decay, dst[e], n);
        q->delay[e] = goal + move * d;
      }
      for (b = 0; b < 3; b++) q->gain[e][b] = (float)(target[b] + diff[b] * g);
    }
  }

  if (s->notch_db < -0.2) notch_process(s, ear, n);
  for (e = 0; e < 2; e++) for (i = 0; i < n; i++) out[e][i] += ear[e][i];
  s->w += n;
  if (s->w >= s->ring) s->w -= s->ring;
}

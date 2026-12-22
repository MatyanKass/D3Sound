/* Ресемплер и выходной лимитер. */
#include "dsp.h"

/* ---------------- ресемплер: оконный sinc, 32 отсчёта ---------------- */

#define PHASES 256
#define CUTOFFS 5                /* срез 2^(-k/2): до ускорения в 4 раза без зеркал */

static float sinc_table[CUTOFFS][PHASES + 1][D3S_SINC_TAPS];
static d3s_atomic_int sinc_ready;
static d3s_atomic_int sinc_claimed;

void d3s_sinc_init(void) {
  int k, p, i;
  if (d3s_load(&sinc_ready)) return;
  if (d3s_add(&sinc_claimed, 1) != 1) {        /* таблицу уже считает другой поток */
    while (!d3s_load(&sinc_ready)) d3s_sleep_ms(1);
    return;
  }
  for (k = 0; k < CUTOFFS; k++) {
    /* запас под спад фильтра; при исходной скорости срез у самого края */
    double cut = k ? pow(2, -k * 0.5) * 0.92 : 0.95;
    for (p = 0; p <= PHASES; p++) {
      double sum = 0;
      for (i = 0; i < D3S_SINC_TAPS; i++) {
        double x = i - (D3S_SINC_TAPS / 2 - 1) - (double)p / PHASES;
        double u = x / (D3S_SINC_TAPS / 2);
        double w = fabs(u) < 1 ? 0.42 + 0.5 * cos(D3S_PI * u) + 0.08 * cos(2 * D3S_PI * u) : 0;
        double y = D3S_PI * x * cut, v = (fabs(y) < 1e-9 ? 1 : sin(y) / y) * cut * w;
        sinc_table[k][p][i] = (float)v;
        sum += v;
      }
      for (i = 0; i < D3S_SINC_TAPS; i++) sinc_table[k][p][i] /= (float)sum;
    }
  }
  d3s_store(&sinc_ready, 1);
}

float d3s_sinc_read(const float *p, double frac, double ratio) {
  int k = 0, i, ph = (int)(frac * PHASES);
  float t = (float)(frac * PHASES - ph), lane[4] = {0, 0, 0, 0};
  const float *a, *b;
  if (ratio > 1.001) {
    double limit = 1;
    while (k < CUTOFFS - 1 && limit < ratio) { limit *= 1.4142135623730951; k++; }
  }
  a = sinc_table[k][ph];
  b = sinc_table[k][ph + 1];
  for (i = 0; i < D3S_SINC_TAPS; i += 4) {
    int j;
    for (j = 0; j < 4; j++) lane[j] += p[i + j] * (a[i + j] + (b[i + j] - a[i + j]) * t);
  }
  return lane[0] + lane[1] + lane[2] + lane[3];
}

/* ---------------- лимитер ---------------- */

/*
 * Пиковый лимитер с просмотром вперёд: минимум нужного усиления за окно,
 * затем среднее за такое же окно. Среднее не больше минимума по окну каждого
 * отсчёта, поэтому выход никогда не превышает порог.
 */
#define CEILING 0.891f           /* -1 дБ */
#define W D3S_LIMIT_LOOKAHEAD

void d3s_limiter_init(d3s_limiter *m, double fs) {
  int i;
  memset(m, 0, sizeof *m);
  for (i = 0; i < W; i++) m->want[i] = m->held[i] = 1;
  m->sum = W;
  m->env = 1;
  m->release = (float)(1 - exp(-1 / (0.15 * fs)));
}

void d3s_limiter_process(d3s_limiter *m, float *l, float *r, int n) {
  int i, k;
  for (i = 0; i < n; i++) {
    /* задержка W - 1: каждый отсчёт попадает во все W усредняемых окон */
    int old = m->pos + 1 == W ? 0 : m->pos + 1;
    float peak = D3S_MAX(fabsf(l[i]), fabsf(r[i])), low, g;
    /* NaN и бесконечность не выпускаем; NaN не проходит ни одно сравнение */
    if (!(fabsf(l[i]) < 1e6f && fabsf(r[i]) < 1e6f)) { l[i] = r[i] = 0; peak = 0; }
    m->want[m->pos] = peak > CEILING ? CEILING / peak : 1;
    low = 1;
    if (peak > CEILING || m->env < 1) for (k = 0; k < W; k++) low = D3S_MIN(low, m->want[k]);
    m->env = low < m->env ? low : m->env + (low - m->env) * m->release;
    if (m->env > 0.99999f) m->env = 1;
    m->sum += (double)m->env - m->held[m->pos];
    m->held[m->pos] = m->env;
    g = D3S_MIN(1.0f, (float)(m->sum / W));
    m->delay[0][m->pos] = l[i]; l[i] = m->delay[0][old] * g;
    m->delay[1][m->pos] = r[i]; r[i] = m->delay[1][old] * g;
    m->pos = old;
  }
}

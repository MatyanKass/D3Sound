/*
 * Синтетический хвост: сеть из восьми линий задержки с матрицей Адамара,
 * демпфированием и входной диффузией. Порт src/audio/worklets/reverb.js.
 */
#include "dsp.h"

#define N D3S_FDN_LINES
#define MOD_DEPTH 2.5
#define MOD_RATE 0.12

int d3s_fdn_init(d3s_fdn *f, double fs) {
  static const int ap_len[4] = {142, 379, 107, 277};
  size_t total;
  float *m;
  int i;
  memset(f, 0, sizeof *f);
  f->fs = fs;
  f->line_size = (int)ceil(fs * 0.6);
  f->pre_size = (int)ceil(fs * 0.25) + 8;
  total = (size_t)f->line_size * N + f->pre_size;
  for (i = 0; i < 4; i++) {
    f->ap[i].len = D3S_MAX(4, (int)floor(ap_len[i] * fs / 44100 + 0.5));
    f->ap[i].size = f->ap[i].len + 4;
    total += f->ap[i].size;
  }
  f->memory_size = total;
  m = f->memory = (float *)d3s_calloc(total, sizeof(float));
  if (!m) return 0;
  for (i = 0; i < N; i++) {
    f->line[i].buf = m;
    m += f->line_size;
    f->line[i].len = f->line[i].target = 1500 + i * 311;
    f->line[i].g = 0.7;
    f->line[i].phase = i * 0.785;       /* вразнобой, чтобы линии не дышали вместе */
  }
  f->pre = m;
  m += f->pre_size;
  for (i = 0; i < 4; i++) { f->ap[i].buf = m; m += f->ap[i].size; }
  f->pre_len = f->target_pre = floor(0.008 * fs + 0.5);
  f->rt60 = 1;
  f->damp = f->target_damp = 0.35;
  return 1;
}

void d3s_fdn_free(d3s_fdn *f) { d3s_free(f->memory); memset(f, 0, sizeof *f); }

void d3s_fdn_set(d3s_fdn *f, const double delays[N], double rt60, double damp, double predelay) {
  double comp;
  int i;
  f->rt60 = D3S_MAX(0.05, rt60);
  f->target_damp = d3s_clamp(damp, 0.02, 0.98);
  f->target_pre = d3s_clamp(predelay, 1, f->pre_size - 8);
  /* фильтр в петле сам съедает энергию — поправка, чтобы хвост не был короче */
  comp = 1 + 0.5 * (1 - f->target_damp);
  for (i = 0; i < N; i++) {
    f->line[i].target = d3s_clamp(delays[i], 32, f->line_size - 8);
    f->line[i].g = pow(10, -3 * f->line[i].target / (f->rt60 * comp * f->fs));
  }
}

static inline double read_linear(const float *buf, int size, double pos) {
  int i = (int)pos, j;
  if (i >= size) i = size - 1;
  j = i + 1 >= size ? 0 : i + 1;
  return buf[i] + ((double)buf[j] - buf[i]) * (pos - i);
}

static void hadamard(double *v) {
  int step, i, j;
  for (step = 1; step < N; step <<= 1)
    for (i = 0; i < N; i += step << 1)
      for (j = i; j < i + step; j++) {
        double a = v[j], b = v[j + step];
        v[j] = a + b;
        v[j + step] = a - b;
      }
  for (i = 0; i < N; i++) v[i] *= 0.35355339059;
}

void d3s_fdn_process(d3s_fdn *f, const float *in, float *l, float *r, int n) {
  double v[N], step[N];
  int s, i;
  f->damp += (f->target_damp - f->damp) * 0.2;
  f->pre_len += (f->target_pre - f->pre_len) * 0.2;
  for (i = 0; i < N; i++) {
    f->line[i].len += (f->line[i].target - f->line[i].len) * 0.05;
    step[i] = 2 * D3S_PI * MOD_RATE * (1 + i * 0.13) / f->fs;
  }
  for (s = 0; s < n; s++) {
    double pos = f->pre_w - f->pre_len, sig;
    f->pre[f->pre_w] = in[s];
    if (pos < 0) pos += f->pre_size;
    sig = read_linear(f->pre, f->pre_size, pos);
    if (++f->pre_w == f->pre_size) f->pre_w = 0;

    for (i = 0; i < 4; i++) {
      int at = f->ap[i].w - f->ap[i].len;
      double delayed, x;
      if (at < 0) at += f->ap[i].size;
      delayed = f->ap[i].buf[at];
      x = sig - 0.58 * delayed;
      f->ap[i].buf[f->ap[i].w] = (float)x;
      if (++f->ap[i].w == f->ap[i].size) f->ap[i].w = 0;
      sig = delayed + 0.58 * x;
    }

    for (i = 0; i < N; i++) {
      f->line[i].phase += step[i];
      if (f->line[i].phase > 2 * D3S_PI) f->line[i].phase -= 2 * D3S_PI;
      pos = f->line[i].w - (f->line[i].len + sin(f->line[i].phase) * MOD_DEPTH);
      if (pos < 0) pos += f->line_size;
      f->line[i].lp += f->damp * (read_linear(f->line[i].buf, f->line_size, pos) - f->line[i].lp);
      v[i] = f->line[i].lp;
    }
    l[s] += (float)((v[0] - v[1] + v[2] - v[3]) * 0.35);
    r[s] += (float)((v[4] - v[5] + v[6] - v[7]) * 0.35);
    hadamard(v);
    for (i = 0; i < N; i++) {
      f->line[i].buf[f->line[i].w] = (float)(sig + v[i] * f->line[i].g);
      if (++f->line[i].w == f->line_size) f->line[i].w = 0;
    }
  }
}

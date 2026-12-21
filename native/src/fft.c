#include "dsp.h"

int d3s_fft_init(d3s_fft *f, int n) {
  int half, i;
  f->n = n;
  f->cosv = (float *)d3s_alloc((size_t)n * 2 * sizeof(float));
  f->sinv = f->cosv ? f->cosv + n : NULL;
  if (!f->cosv) return 0;
  /* множители каждой ступени лежат подряд, начиная с индекса half */
  for (half = 1; half < n; half *= 2) {
    for (i = 0; i < half; i++) {
      f->cosv[half + i] = (float)cos(D3S_PI * i / half);
      f->sinv[half + i] = (float)-sin(D3S_PI * i / half);
    }
  }
  return 1;
}

void d3s_fft_free(d3s_fft *f) { d3s_free(f->cosv); memset(f, 0, sizeof *f); }

static void forward_pass(float *D3S_RESTRICT ar, float *D3S_RESTRICT ai, float *D3S_RESTRICT br, float *D3S_RESTRICT bi,
                         const float *D3S_RESTRICT c, const float *D3S_RESTRICT s, int half) {
  int i;
  for (i = 0; i < half; i++) {
    float xr = ar[i] - br[i], xi = ai[i] - bi[i];
    ar[i] += br[i];
    ai[i] += bi[i];
    br[i] = xr * c[i] - xi * s[i];
    bi[i] = xr * s[i] + xi * c[i];
  }
}

static void inverse_pass(float *D3S_RESTRICT ar, float *D3S_RESTRICT ai, float *D3S_RESTRICT br, float *D3S_RESTRICT bi,
                         const float *D3S_RESTRICT c, const float *D3S_RESTRICT s, int half) {
  int i;
  for (i = 0; i < half; i++) {
    float xr = br[i] * c[i] + bi[i] * s[i];
    float xi = bi[i] * c[i] - br[i] * s[i];
    br[i] = ar[i] - xr;
    bi[i] = ai[i] - xi;
    ar[i] += xr;
    ai[i] += xi;
  }
}

/* Последние две ступени разом: множители здесь только 1 и ∓i. */
static void forward_last4(float *D3S_RESTRICT re, float *D3S_RESTRICT im, int n) {
  int i;
  for (i = 0; i < n; i += 4) {
    float ar = re[i] + re[i + 2], ai = im[i] + im[i + 2], cr = re[i] - re[i + 2], ci = im[i] - im[i + 2];
    float br = re[i + 1] + re[i + 3], bi = im[i + 1] + im[i + 3], dr = re[i + 1] - re[i + 3], di = im[i + 1] - im[i + 3];
    re[i] = ar + br; im[i] = ai + bi;
    re[i + 1] = ar - br; im[i + 1] = ai - bi;
    re[i + 2] = cr + di; im[i + 2] = ci - dr;
    re[i + 3] = cr - di; im[i + 3] = ci + dr;
  }
}

static void inverse_first4(float *D3S_RESTRICT re, float *D3S_RESTRICT im, int n) {
  int i;
  for (i = 0; i < n; i += 4) {
    float ar = re[i] + re[i + 1], ai = im[i] + im[i + 1], br = re[i] - re[i + 1], bi = im[i] - im[i + 1];
    float cr = re[i + 2] + re[i + 3], ci = im[i + 2] + im[i + 3], dr = re[i + 2] - re[i + 3], di = im[i + 2] - im[i + 3];
    re[i] = ar + cr; im[i] = ai + ci;
    re[i + 2] = ar - cr; im[i + 2] = ai - ci;
    re[i + 1] = br - di; im[i + 1] = bi + dr;
    re[i + 3] = br + di; im[i + 3] = bi - dr;
  }
}

void d3s_fft_forward(const d3s_fft *f, float *D3S_RESTRICT re, float *D3S_RESTRICT im) {
  int half, i;
  for (half = f->n / 2; half >= 4; half /= 2) {
    for (i = 0; i < f->n; i += half * 2) {
      forward_pass(re + i, im + i, re + i + half, im + i + half, f->cosv + half, f->sinv + half, half);
    }
  }
  forward_last4(re, im, f->n);
}

void d3s_fft_inverse(const d3s_fft *f, float *D3S_RESTRICT re, float *D3S_RESTRICT im) {
  int half, i;
  inverse_first4(re, im, f->n);
  for (half = 4; half < f->n; half *= 2) {
    for (i = 0; i < f->n; i += half * 2) {
      inverse_pass(re + i, im + i, re + i + half, im + i + half, f->cosv + half, f->sinv + half, half);
    }
  }
}

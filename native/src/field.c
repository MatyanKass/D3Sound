/*
 * Диффузное поле: энергетическая симуляция частиц и сборка бинауральной
 * импульсной характеристики. Порт src/audio/simulation.js и src/audio/ir.js.
 */
#include "acoustics.h"

#define B8 8     /* полос в SIMD-циклах; восьмая всегда нулевая */

d3s_sim_params d3s_sim_defaults(void) {
  d3s_sim_params p;
  p.rays = 512;
  p.bin_ms = 4;
  p.seconds = 2.5;
  p.receiver = 0.5;
  p.min_order = 2;
  p.energy_floor = 1e-8;
  p.max_bounces = 600;
  p.seed = 1;
  return p;
}

/* 2^x для x <= 0: точность ~1e-7, без вызовов — цикл по полосам векторизуется. */
static inline float exp2_neg(float x) {
  union { int32_t i; float f; } u;
  float f, p;
  int32_t n;
  x = x < -126.0f ? -126.0f : x;
  n = (int32_t)(x - 0.5f);
  f = x - (float)n;
  p = 1.54035304e-4f;
  p = p * f + 1.33335581e-3f;
  p = p * f + 9.61812911e-3f;
  p = p * f + 5.55041087e-2f;
  p = p * f + 2.40226507e-1f;
  p = p * f + 6.93147181e-1f;
  p = p * f + 1.0f;
  u.i = (n + 127) << 23;
  return p * u.f;
}

/* Случайное направление вокруг нормали, плотность ~cos (Ламберт). */
static void lambert(const double n[3], d3s_rng *rng, double out[3]) {
  const double zero[3] = {0, 0, 0};
  double u = d3s_rand(rng), v = d3s_rand(rng);
  double r = sqrt(u), phi = 2 * D3S_PI * v;
  double x = r * cos(phi), z = r * sin(phi), y = sqrt(D3S_MAX(0.0, 1 - u));
  double a[3] = {0, 1, 0}, t[3], b[3];
  int k;
  if (fabs(n[1]) > 0.9) { a[0] = 1; a[1] = 0; }
  t[0] = a[1] * n[2] - a[2] * n[1];
  t[1] = a[2] * n[0] - a[0] * n[2];
  t[2] = a[0] * n[1] - a[1] * n[0];
  d3s_segment(zero, t, t);
  b[0] = n[1] * t[2] - n[2] * t[1];
  b[1] = n[2] * t[0] - n[0] * t[2];
  b[2] = n[0] * t[1] - n[1] * t[0];
  for (k = 0; k < 3; k++) out[k] = t[k] * x + n[k] * y + b[k] * z;
  d3s_segment(zero, out, out);
}

void d3s_field_free(d3s_field *f) {
  d3s_free(f->energy);             /* остальные массивы — в том же блоке */
  memset(f, 0, sizeof *f);
}

/* Спад по самому полю: ушедшее в небо средними потерями на стенах не описать. */
static double open_decay(const d3s_field *f, int band) {
  const double *e = f->energy + (size_t)band * f->bins;
  double total = 0, left;
  int i, from = -1;
  for (i = 0; i < f->bins; i++) total += e[i];
  if (total <= 0) return 0;
  for (i = 0, left = total; i < f->bins; i++) {
    if (from < 0 && left <= total * 0.31622776601683794) from = i;
    if (left <= total * 0.0031622776601683794) return (i - from) * f->bin_sec * 3;
    left -= e[i];
  }
  return 0;
}

d3s_result d3s_simulate(const d3s_snapshot *s, const d3s_ignore *g, const double S[3], const double L[3],
                        const d3s_air *air, const d3s_sim_params *p, const d3s_atomic_int *cancel, d3s_field *f) {
  const int rays = D3S_MAX(16, p->rays);
  const double receiver2 = p->receiver * p->receiver, c = air->c;
  float air_k[B8] = {0}, e[B8];
  double loss_db[B8] = {0}, alpha_db[B8] = {0};
  double travel = 0, rot_a, rot_b, cb, sb;
  d3s_rng rng;
  int i, b, k, escaped = 0;

  memset(f, 0, sizeof *f);
  f->bin_sec = p->bin_ms / 1000;
  f->bins = (int)ceil(p->seconds / f->bin_sec);
  f->receiver = p->receiver;
  if (f->bins < 1) return D3S_ERR_ARGUMENT;
  f->energy = (double *)d3s_calloc((size_t)f->bins * (D3S_BANDS + 4), sizeof(double));
  if (!f->energy) return D3S_ERR_MEMORY;
  for (k = 0; k < 3; k++) f->dir[k] = f->energy + (size_t)f->bins * (D3S_BANDS + k);
  f->bin_energy = f->energy + (size_t)f->bins * (D3S_BANDS + 3);

  for (b = 0; b < D3S_BANDS; b++) {
    alpha_db[b] = air->alpha_db[b];
    air_k[b] = (float)(-air->alpha_db[b] * 0.33219280948873623);   /* log2(10) / 10 */
  }

  rng.a = (p->seed ? p->seed : 1u) * 2654435761u;
  rot_a = d3s_rand(&rng) * D3S_PI * 2;
  rot_b = d3s_rand(&rng) * D3S_PI * 2;
  cb = cos(rot_b);
  sb = sin(rot_b);

  for (i = 0; i < rays; i++) {
    /* сфера Фибоначчи с общим случайным поворотом */
    double q = i + 0.5, cy = 1 - 2 * q / rays, st = sqrt(D3S_MAX(0.0, 1 - cy * cy));
    double theta = D3S_PI * (1 + sqrt(5.0)) * q + rot_a;
    double x = st * cos(theta), z = st * sin(theta);
    double d[3], pos[3], dist = 0;
    int bounce;
    d[0] = x * cb - z * sb; d[1] = cy; d[2] = x * sb + z * cb;
    memcpy(pos, S, sizeof pos);
    for (b = 0; b < B8; b++) e[b] = b < D3S_BANDS ? 1.0f / (float)rays : 0;
    if (cancel && d3s_load(cancel)) break;

    for (bounce = 1; bounce <= p->max_bounces; bounce++) {
      const d3s_surface *surf;
      d3s_hit hit;
      double at[3], to[3], reach, arrival;
      float seg, total = 0, spread = 0;
      if (!d3s_trace(s, g, pos, d, &hit)) { escaped++; break; }
      f->bounces++;
      dist += hit.t;
      if (dist / c > p->seconds) break;
      for (k = 0; k < 3; k++) at[k] = pos[k] + d[k] * hit.t;

      surf = &s->surfaces[hit.surf];
      seg = (float)hit.t;
      for (b = 0; b < B8; b++) e[b] *= exp2_neg(air_k[b] * seg) * surf->reflect[b];
      for (b = 0; b < B8; b++) loss_db[b] += alpha_db[b] * hit.t + surf->reflect_db[b];
      for (b = 0; b < D3S_BANDS; b++) { total += e[b]; spread += e[b] * surf->scatter[b]; }
      travel += hit.t / c;
      if (total < p->energy_floor) break;

      /* «диффузный дождь»: после отражения энергия уходит по Ламберту (cosθ/π),
         приёмник виден под телесным углом πr²/d² — отсюда доля cosθ·r²/d² */
      reach = d3s_segment(at, L, to);
      arrival = (dist + reach) / c;
      if (bounce >= p->min_order) {
        /* нормаль смотрит туда, откуда пришёл луч: за стену энергия не уходит */
        const double cosn = to[0] * hit.n[0] + to[1] * hit.n[1] + to[2] * hit.n[2];
        if (cosn > 0 && reach > 0.08 && arrival < p->seconds
            && total * receiver2 / (reach * reach) > p->energy_floor * 0.02
            && !d3s_occluded(s, g, at, L)) {
          float det = (float)(cosn * receiver2 / (reach * reach)), r = (float)reach, got[B8];
          int bin = D3S_MIN(f->bins - 1, (int)(arrival / f->bin_sec));
          double sum = 0;
          for (b = 0; b < B8; b++) got[b] = e[b] * det * exp2_neg(air_k[b] * r);
          for (b = 0; b < D3S_BANDS; b++) {
            f->energy[(size_t)b * f->bins + bin] += got[b];
            sum += got[b];
          }
          for (k = 0; k < 3; k++) f->dir[k][bin] -= to[k] * sum;
          f->bin_energy[bin] += sum;
          f->deposits++;
        }
      }

      if (d3s_rand(&rng) < spread / total) {
        lambert(hit.n, &rng, d);
      } else {
        double dot = 2 * (d[0] * hit.n[0] + d[1] * hit.n[1] + d[2] * hit.n[2]);
        for (k = 0; k < 3; k++) d[k] -= dot * hit.n[k];
      }
      memcpy(pos, at, sizeof pos);
    }
  }

  for (b = 0; b < D3S_BANDS; b++) {
    double rate = travel > 0 ? loss_db[b] / travel : 0;
    f->rt60[b] = rate > 0.5 ? D3S_MIN(20.0, 60 / rate) : 20;
  }
  if (escaped * 20 > rays) for (b = 0; b < D3S_BANDS; b++) f->rt60[b] = open_decay(f, b);   /* помещение открыто */
  f->avg_bounces = (double)f->bounces / rays;
  f->mean_free_path = f->bounces ? travel * c / (double)f->bounces : 0;
  return D3S_OK;
}

/* ---------------- импульсная характеристика ---------------- */

/* Октавный фильтр: крайние полосы — ФНЧ и ФВЧ, остальные — полосовые. */
static void filter_band(const float *src, float *dst, int n, int band, double fs) {
  double f0 = d3s_band_hz[band], w, sw, cw, alpha, a0, b0, b1, b2, a1, a2;
  double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
  int i;
  if (band == 0) f0 *= 1.41;
  else if (band == D3S_BANDS - 1) f0 /= 1.41;
  w = 2 * D3S_PI * D3S_MIN(f0, fs * 0.45) / fs;
  sw = sin(w);
  cw = cos(w);
  if (band == 0) {
    alpha = sw / sqrt(2.0);
    b0 = b2 = (1 - cw) / 2; b1 = 1 - cw;
  } else if (band == D3S_BANDS - 1) {
    alpha = sw / sqrt(2.0);
    b0 = b2 = (1 + cw) / 2; b1 = -(1 + cw);
  } else {
    alpha = sw / (2 * 1.41);
    b0 = alpha; b1 = 0; b2 = -alpha;
  }
  a0 = 1 + alpha;
  b0 /= a0; b1 /= a0; b2 /= a0;
  a1 = -2 * cw / a0;
  a2 = (1 - alpha) / a0;
  for (i = 0; i < n; i++) {
    double x = src[i], y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1; x1 = x;
    y2 = y1; y1 = y;
    dst[i] = (float)y;
  }
}

void d3s_ir_free(d3s_ir *ir) {
  d3s_free(ir->left);              /* right — в том же блоке */
  memset(ir, 0, sizeof *ir);
}

d3s_result d3s_ir_build(const d3s_field *f, const d3s_head *h, double c, double fs,
                        double max_seconds, uint32_t seed, d3s_ir *ir) {
  const int bins = f->bins;
  const double *m = h->basis;
  const double scale = 2 / f->receiver;     /* энергия в приёмнике → амплитуда */
  const double per_bin = f->bin_sec * fs;
  const int lag = (int)floor(h->radius / c * fs + 0.5) + 2;
  double peak = 0, seconds;
  float *noise_a, *noise_b, *band_a, *band_b, *rho, *beta, *work;
  struct { double x, focus; int itd; } *dir;
  d3s_rng rng;
  int i, b, k, last = 0, n;

  memset(ir, 0, sizeof *ir);
  for (k = 0; k < 2; k++) {
    /* первый проход — пик, второй — где хвост падает на 60 дБ */
    for (i = 0; i < bins; i++) {
      double sum = 0;
      for (b = 0; b < D3S_BANDS; b++) sum += f->energy[(size_t)b * bins + i];
      if (!k) peak = D3S_MAX(peak, sum);
      else if (sum > peak * 1e-6) last = i;
    }
  }
  if (peak <= 0) { ir->empty = 1; return D3S_OK; }
  seconds = D3S_MIN(max_seconds, (last + 2) * f->bin_sec);
  n = (int)floor(D3S_MAX(0.05, seconds) * fs + 0.5);

  ir->left = (float *)d3s_calloc((size_t)n * 2, sizeof(float));
  work = (float *)d3s_alloc((size_t)n * 6 * sizeof(float));
  dir = d3s_alloc((size_t)bins * sizeof *dir);
  if (!ir->left || !work || !dir) { d3s_free(work); d3s_free(dir); d3s_ir_free(ir); return D3S_ERR_MEMORY; }
  ir->right = ir->left + n;
  ir->length = n;
  noise_a = work; noise_b = work + n; band_a = work + (size_t)n * 2; band_b = work + (size_t)n * 3;
  rho = work + (size_t)n * 4; beta = work + (size_t)n * 5;

  /* белый шум с единичной дисперсией: после октавного фильтра в полосе
     остаётся ровно её доля мощности */
  rng.a = seed;
  for (i = 0; i < n; i++) {
    noise_a[i] = (float)((d3s_rand(&rng) * 2 - 1) * sqrt(3.0));
    noise_b[i] = (float)((d3s_rand(&rng) * 2 - 1) * sqrt(3.0));
  }

  for (i = 0; i < bins; i++) {
    const double zero[3] = {0, 0, 0};
    double v[3], u[3], l;
    for (k = 0; k < 3; k++) v[k] = f->dir[k][i];
    l = d3s_segment(zero, v, u);
    dir[i].focus = f->bin_energy[i] > 0 ? D3S_MIN(1.0, l / f->bin_energy[i]) : 0;
    dir[i].x = l < 1e-12 ? 0 : (m[0] * u[0] + m[1] * u[1] + m[2] * u[2]) * dir[i].focus;
    dir[i].itd = (int)floor(d3s_woodworth(dir[i].x, h->radius, c) * fs * 0.5 + 0.5);
  }

  /* когерентность ушей: направленный приход — высокая, хвост — низкая */
  for (i = 0; i < n; i++) {
    int bin = D3S_MIN(bins - 1, (int)(i / fs / f->bin_sec));
    double r = D3S_MIN(1.0, D3S_MAX(dir[bin].focus, exp(-i / fs / 0.09) * 0.7));
    rho[i] = (float)r;
    beta[i] = (float)sqrt(D3S_MAX(0.0, 1 - r * r));
  }

  for (b = 0; b < D3S_BANDS; b++) {
    const double *energy = f->energy + (size_t)b * bins;
    int bin = -1, il = 0, ir_ = 0;
    double sl = 0, sr = 0, e0 = 0, e1 = 0;
    filter_band(noise_a, band_a, n, b, fs);
    filter_band(noise_b, band_b, n, b, fs);
    for (i = 0; i < n; i++) {
      double pos = i / fs / f->bin_sec, dens, a;
      if ((int)pos != bin) {
        bin = (int)pos;
        if (bin >= bins) break;
        e0 = energy[bin];
        e1 = bin + 1 < bins ? energy[bin + 1] : 0;
        sl = d3s_db_amp(-d3s_shadow_db[b] * (1 + dir[bin].x) / 2) * scale;
        sr = d3s_db_amp(-d3s_shadow_db[b] * (1 - dir[bin].x) / 2) * scale;
        il = lag + dir[bin].itd;
        ir_ = lag - dir[bin].itd;
      }
      dens = (e0 + (e1 - e0) * (pos - bin)) / per_bin;
      if (dens <= 0) continue;
      a = sqrt(dens);
      if (i + il >= 0 && i + il < n) ir->left[i + il] += (float)(a * sl * band_a[i]);
      if (i + ir_ >= 0 && i + ir_ < n) ir->right[i + ir_] += (float)(a * sr * (rho[i] * band_a[i] + beta[i] * band_b[i]));
    }
  }
  d3s_free(work);
  d3s_free(dir);
  for (i = 0; i < n * 2; i++) ir->peak = D3S_MAX(ir->peak, fabsf(ir->left[i]));
  ir->empty = ir->peak < 1e-9f;
  return D3S_OK;
}

double d3s_measure_rt60(const float *ir, int n, double fs) {
  double total = 0, sum = 0;
  int i, i5 = -1, i25 = -1;
  for (i = 0; i < n; i++) total += (double)ir[i] * ir[i];
  if (total <= 0) return -1;
  /* кривая Шрёдера: остаток энергии после i */
  for (i = 0; i < n && i25 < 0; i++) {
    double left = (total - sum) / total;
    if (i5 < 0 && left <= pow(10, -0.5)) i5 = i;
    if (left <= pow(10, -2.5)) i25 = i;
    sum += (double)ir[i] * ir[i];
  }
  return i5 < 0 || i25 <= i5 ? -1 : (i25 - i5) / fs * 3;
}

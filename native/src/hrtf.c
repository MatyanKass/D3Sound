/*
 * Измеренная голова: набор откликов ушей (HRIR) по направлениям.
 *
 * Отклик делится на две части. Сдвиг по времени уходит в линию задержки: там
 * он дробный и плавно следует за источником. Остаток переводится в минимальную
 * фазу: он короткий, не добавляет задержки, и соседние направления можно
 * складывать, не получая гребёнки. Сдвиг подобран по фазе на 200–1500 Гц:
 * именно там слух определяет сторону по времени.
 *
 * Между измеренными точками отклик берётся из треугольника выпуклой оболочки.
 */
#include "dsp.h"

#define MAGIC 0x44334852u          /* "D3HR" */
#define RAW_RATE 48000
#define GRID 8                     /* клеток на сторону грани куба: откуда начинать поиск */
#define MAX_EAR_DELAY 0.0012       /* с от середины: у настоящих голов до 0.5 мс */
#define SAME 1e-8                  /* квадрат расстояния: одно и то же направление */

typedef struct triangle {
  int v[3], near[3];               /* near[i] — сосед через сторону напротив v[i] */
  double m[9];                     /* строки: вес вершины как функция направления */
} triangle;

struct d3s_hrtf {
  d3s_atomic_int refs;
  double fs;
  int taps, count, triangles;
  double (*at)[3];                 /* в осях головы: вправо, вверх, назад */
  float *delay;                    /* [точка][ухо], с; относительно среднего по набору */
  float *response;                 /* [точка][ухо][taps] */
  triangle *tri;
  int seed[6 * GRID * GRID];
};

/* ---------------- чтение ---------------- */

static uint32_t read_u32(const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static float read_f32(const uint8_t *p) { uint32_t u = read_u32(p); float f; memcpy(&f, &u, 4); return f; }

static double dot3(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross3(const double *a, const double *b, double *o) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}

/* ---------------- оболочка ---------------- */

typedef struct face { int v[3], alive; double n[3], d; } face;

static void face_set(face *f, double (*p)[3], int a, int b, int c) {
  double u[3], w[3];
  int k;
  for (k = 0; k < 3; k++) { u[k] = p[b][k] - p[a][k]; w[k] = p[c][k] - p[a][k]; }
  cross3(u, w, f->n);
  f->v[0] = a; f->v[1] = b; f->v[2] = c;
  f->d = dot3(f->n, p[a]);
  f->alive = 1;
}

/*
 * Точки лежат на сфере, поэтому все они — вершины оболочки. Кольца сетки дают
 * много точек в одной плоскости; крошечный сдвиг по всем осям убирает эту
 * неопределённость, и дальше хватает обычных чисел. Сдвигать по радиусу мало:
 * точки большого круга так и останутся в его плоскости. Возвращает число граней.
 */
static int build_hull(double (*q)[3], int n, face *faces, int max_faces, int (*edge)[2]) {
  int count = 0, i, j, k, a = 0, b = 1, c = 2, d = 3;
  double best = -1, u[3], w[3], x[3], inside[3];
  for (i = 1; i < n; i++) {
    for (k = 0; k < 3; k++) u[k] = q[i][k] - q[a][k];
    if (dot3(u, u) > best) { best = dot3(u, u); b = i; }
  }
  for (k = 0; k < 3; k++) u[k] = q[b][k] - q[a][k];
  for (best = -1, i = 0; i < n; i++) {
    for (k = 0; k < 3; k++) w[k] = q[i][k] - q[a][k];
    cross3(u, w, x);
    if (dot3(x, x) > best) { best = dot3(x, x); c = i; }
  }
  for (k = 0; k < 3; k++) w[k] = q[c][k] - q[a][k];
  cross3(u, w, x);
  for (best = -1, i = 0; i < n; i++) {
    const double h = fabs(dot3(x, q[i]) - dot3(x, q[a]));
    if (h > best) { best = h; d = i; }
  }
  if (best < 1e-3) return 0;
  for (k = 0; k < 3; k++) inside[k] = (q[a][k] + q[b][k] + q[c][k] + q[d][k]) / 4;
  {
    const int start[4][3] = {{a, b, c}, {a, b, d}, {a, c, d}, {b, c, d}};
    for (i = 0; i < 4; i++) {
      face *f = &faces[count++];
      face_set(f, q, start[i][0], start[i][1], start[i][2]);
      if (dot3(f->n, inside) > f->d) face_set(f, q, start[i][0], start[i][2], start[i][1]);
    }
  }
  for (i = 0; i < n; i++) {
    int edges = 0, spare = 0;
    if (i == a || i == b || i == c || i == d) continue;
    for (j = 0; j < count; j++) {
      face *f = &faces[j];
      if (!f->alive || dot3(f->n, q[i]) - f->d <= 0) continue;
      f->alive = 0;
      for (k = 0; k < 3; k++) {
        const int from = f->v[k], to = f->v[(k + 1) % 3];
        int m;
        /* сторона, общая для двух видимых граней, исчезает */
        for (m = 0; m < edges && !(edge[m][0] == to && edge[m][1] == from); m++) {}
        if (m < edges) { edges--; edge[m][0] = edge[edges][0]; edge[m][1] = edge[edges][1]; }
        else { edge[edges][0] = from; edge[edges][1] = to; edges++; }
      }
    }
    for (j = 0; j < edges; j++) {
      while (spare < count && faces[spare].alive) spare++;
      if (spare == max_faces) return 0;
      if (spare == count) count++;
      face_set(&faces[spare], q, edge[j][0], edge[j][1], i);
    }
  }
  for (i = j = 0; i < count; i++) if (faces[i].alive) faces[j++] = faces[i];
  return j;
}

typedef struct side { int a, b, tri, k; } side;
static int by_side(const void *x, const void *y) {
  const side *p = (const side *)x, *q = (const side *)y;
  return p->a != q->a ? (p->a > q->a) - (p->a < q->a) : (p->b > q->b) - (p->b < q->b);
}

static double weights(const triangle *t, const double v[3], double w[3]) {
  int k;
  for (k = 0; k < 3; k++) w[k] = dot3(t->m + 3 * k, v);
  return D3S_MIN(w[0], D3S_MIN(w[1], w[2]));
}

/* Идём к направлению через ту сторону, за которой оно лежит. */
static int locate(const d3s_hrtf *h, int from, const double v[3], double w[3]) {
  int step, i, best = from;
  double top = -1e300;
  for (step = 0; step < 256; step++) {
    const triangle *t = &h->tri[from];
    if (weights(t, v, w) >= -1e-9) return from;
    from = t->near[w[0] <= w[1] && w[0] <= w[2] ? 0 : w[1] <= w[2] ? 1 : 2];
  }
  for (i = 0; i < h->triangles; i++) {
    const double low = weights(&h->tri[i], v, w);
    if (low > top) { top = low; best = i; }
  }
  weights(&h->tri[best], v, w);
  return best;
}

static int cell_of(const double v[3]) {
  int axis = 0, side_up, a, b;
  double m;
  if (fabs(v[1]) > fabs(v[axis])) axis = 1;
  if (fabs(v[2]) > fabs(v[axis])) axis = 2;
  m = fabs(v[axis]);
  side_up = v[axis] > 0;
  if (!(m > 0)) return 0;
  a = (int)((v[(axis + 1) % 3] / m + 1) * 0.5 * GRID);
  b = (int)((v[(axis + 2) % 3] / m + 1) * 0.5 * GRID);
  a = D3S_MIN(a, GRID - 1);
  b = D3S_MIN(b, GRID - 1);
  return ((axis * 2 + side_up) * GRID + a) * GRID + b;
}

static int build_triangles(d3s_hrtf *h) {
  const int n = h->count, max_faces = 4 * n;
  double (*q)[3] = (double (*)[3])d3s_alloc((size_t)n * sizeof *q);
  face *faces = (face *)d3s_alloc((size_t)max_faces * sizeof *faces);
  int (*edge)[2] = (int (*)[2])d3s_alloc((size_t)max_faces * 3 * sizeof *edge);
  side *sides = NULL;
  uint32_t noise = 1;
  int ok = 0, i, k, c;
  if (!q || !faces || !edge) goto done;
  for (i = 0; i < n; i++) {
    for (k = 0; k < 3; k++) {
      noise = noise * 1664525u + 1013904223u;
      q[i][k] = h->at[i][k] + 1e-7 * (noise / 4294967296.0 - 0.5);
    }
  }
  h->triangles = build_hull(q, n, faces, max_faces, edge);
  if (h->triangles != 2 * n - 4) goto done;       /* замкнутая оболочка со всеми точками */
  h->tri = (triangle *)d3s_alloc((size_t)h->triangles * sizeof *h->tri);
  sides = (side *)d3s_alloc((size_t)h->triangles * 3 * sizeof *sides);
  if (!h->tri || !sides) goto done;
  for (i = 0; i < h->triangles; i++) {
    triangle *t = &h->tri[i];
    const double *p[3];
    double det;
    for (k = 0; k < 3; k++) { t->v[k] = faces[i].v[k]; p[k] = h->at[t->v[k]]; }
    /* голова должна быть внутри: набор из одной полусферы не годится */
    cross3(p[1], p[2], t->m);
    det = dot3(p[0], t->m);
    if (det < 1e-9) goto done;
    cross3(p[2], p[0], t->m + 3);
    cross3(p[0], p[1], t->m + 6);
    for (k = 0; k < 9; k++) t->m[k] /= det;
    for (k = 0; k < 3; k++) {
      const int a = t->v[(k + 1) % 3], b = t->v[(k + 2) % 3];
      side *s = &sides[3 * i + k];
      s->a = D3S_MIN(a, b);
      s->b = D3S_MAX(a, b);
      s->tri = i;
      s->k = k;
    }
  }
  qsort(sides, (size_t)h->triangles * 3, sizeof *sides, by_side);
  for (i = 0; i < h->triangles * 3; i += 2) {
    if (by_side(&sides[i], &sides[i + 1]) != 0) goto done;
    h->tri[sides[i].tri].near[sides[i].k] = sides[i + 1].tri;
    h->tri[sides[i + 1].tri].near[sides[i + 1].k] = sides[i].tri;
  }
  for (c = 0; c < 6 * GRID * GRID; c++) {
    const int axis = c / (GRID * GRID) / 2, up = c / (GRID * GRID) % 2;
    double v[3], w[3];
    v[axis] = up ? 1 : -1;
    v[(axis + 1) % 3] = (c / GRID % GRID + 0.5) * 2 / GRID - 1;
    v[(axis + 2) % 3] = (c % GRID + 0.5) * 2 / GRID - 1;
    h->seed[c] = locate(h, c ? h->seed[c - 1] : 0, v, w);
  }
  ok = 1;
done:
  d3s_free(q);
  d3s_free(faces);
  d3s_free(edge);
  d3s_free(sides);
  return ok;
}

/* ---------------- отклик ---------------- */

typedef struct lab {
  d3s_fft fft;
  int *order;                      /* где в выходе БПФ лежит частота k */
  float *re, *im, *raw;            /* raw с запасом нулей для ресемплера */
  double *phase;
  float *low;                      /* фильтр прореживания, если движок медленнее 48 кГц */
  int raw_size;                    /* отсчётов отклика на частоте движка */
  double power[D3S_BANDS];         /* средняя по набору мощность в октавах */
  long octave[D3S_BANDS];
} lab;

#define LOW_HALF 32                /* отсчётов движка по обе стороны фильтра */
#define LOW_STEPS 128              /* точек таблицы на исходный отсчёт */

/* Фильтр для частот ниже исходной: всё выше новой половины частоты убирается до прореживания. */
static float *make_low(double step) {
  const int half = (int)(LOW_HALF * step), n = half * LOW_STEPS;
  float *t = (float *)d3s_alloc((size_t)(n + 2) * sizeof(float));
  int i;
  for (i = 0; t && i < n + 2; i++) {
    const double x = (double)i / LOW_STEPS, u = x / half, y = D3S_PI * x * 0.94 / step;
    const double w = u < 1 ? 0.42 + 0.5 * cos(D3S_PI * u) + 0.08 * cos(2 * D3S_PI * u) : 0;
    t[i] = (float)((i ? sin(y) / y : 1) * 0.94 * w);
  }
  return t;
}

static float narrow(const float *low, int half, const float *x, int n, double at) {
  double sum = 0;
  int i;
  for (i = D3S_MAX(0, (int)at - half); i < n && i <= at + half; i++) {
    const double p = fabs(at - i) * LOW_STEPS;
    const int k = (int)p;
    if (k < half * LOW_STEPS) sum += x[i] * (low[k] + (p - k) * (low[k + 1] - low[k]));
  }
  return (float)sum;
}

/* raw → минимально-фазовый отклик out[taps]; возвращает сдвиг в отсчётах. */
static double split_response(lab *b, double fs, float *out, int taps) {
  const int n = b->fft.n, half = n / 2;
  const float *raw = b->raw;
  float peak = 0;
  const int first = (int)ceil(200 * n / fs), last = (int)(1500 * n / fs), points = last - first + 1;
  double sxx = 0, sxy = 0, sx = 0, sy = 0, before = 0, slope, turns;
  int i, k;

  memset(b->im, 0, (size_t)n * sizeof(float));
  memset(b->re, 0, (size_t)n * sizeof(float));
  memcpy(b->re, raw, (size_t)b->raw_size * sizeof(float));
  d3s_fft_forward(&b->fft, b->re, b->im);
  for (k = first; k <= last; k++) b->phase[k] = atan2(b->im[b->order[k]], b->re[b->order[k]]);
  for (i = 0; i < n; i++) { b->re[i] = hypotf(b->re[i], b->im[i]); peak = D3S_MAX(peak, b->re[i]); }
  /* выше частоты измерений данных нет: держим последнее значение */
  if (fs != RAW_RATE) {
    const int edge = (int)(0.45 * D3S_MIN(fs, (double)RAW_RATE) / fs * n);
    for (k = edge + 1; k <= half; k++) b->re[b->order[k]] = b->re[b->order[(n - k) % n]] = b->re[b->order[edge]];
  }
  for (k = 1; k < half; k++) {
    const double f = k * fs / n, level = b->re[b->order[k]];
    const int band = (int)floor(log2(f / 125) + 0.5);
    if (band < 0 || band >= D3S_BANDS) continue;
    b->power[band] += level * level;
    b->octave[band]++;
  }
  for (i = 0; i < n; i++) { b->re[i] = logf(D3S_MAX(b->re[i], peak * 1e-4f)); b->im[i] = 0; }
  d3s_fft_inverse(&b->fft, b->re, b->im);
  /* кепстр сворачивается на положительные времена */
  for (i = 0; i < n; i++) {
    b->re[i] *= (i == 0 || i == half ? 1.0f : i < half ? 2.0f : 0.0f) / (float)n;
    b->im[i] = 0;
  }
  d3s_fft_forward(&b->fft, b->re, b->im);
  for (k = first; k <= last; k++) b->phase[k] -= b->im[b->order[k]];
  for (i = 0; i < n; i++) {
    const float a = expf(b->re[i]), t = b->im[i];
    b->re[i] = a * cosf(t);
    b->im[i] = a * sinf(t);
  }
  d3s_fft_inverse(&b->fft, b->re, b->im);
  for (i = 0; i < n; i++) b->re[i] /= (float)n;

  /* лишняя фаза исходного отклика против минимальной — это и есть сдвиг */
  for (k = first; k <= last; k++) {
    const double w = 2 * D3S_PI * k / n;
    double p = b->phase[k];
    if (k > first) p -= 2 * D3S_PI * floor((p - before) / (2 * D3S_PI) + 0.5);
    b->phase[k] = before = p;
    sx += w; sy += p; sxx += w * w; sxy += w * p;
  }
  /* наклон задаёт, сколько целых оборотов снять; потом прямая через ноль */
  slope = (points * sxy - sx * sy) / (points * sxx - sx * sx);
  turns = 2 * D3S_PI * floor((sy - slope * sx) / points / (2 * D3S_PI) + 0.5);

  for (i = 0; i < taps; i++) {
    const int fade = i - (taps - taps / 4);
    double a = 1;
    if (fade >= 0) { a = cos(D3S_PI / 2 * (fade + 0.5) / (taps / 4)); a *= a; }
    out[i] = (float)(b->re[i] * a);
  }
  return -(sxy - turns * sx) / sxx;
}

/* ---------------- набор ---------------- */

static void release(d3s_hrtf *h) {
  d3s_free(h->at);
  d3s_free(h->delay);
  d3s_free(h->response);
  d3s_free(h->tri);
  d3s_free(h);
}

d3s_result d3s_hrtf_create(const void *data, size_t size, uint32_t sample_rate, d3s_hrtf **out) {
  const uint8_t *p = (const uint8_t *)data;
  d3s_result result = D3S_ERR_ARGUMENT;
  d3s_hrtf *h = NULL;
  lab b;
  int raw_taps, count, i, j, k, e, n, bands = 0;
  double mean = 0, sphere = 0, bank = 0;
  float gain;
  if (!out) return D3S_ERR_ARGUMENT;
  *out = NULL;
  memset(&b, 0, sizeof b);
  if (!p || size < 20 || sample_rate < 8000 || sample_rate > 192000) return D3S_ERR_ARGUMENT;
  if (read_u32(p) != MAGIC || read_u32(p + 4) != 1 || read_u32(p + 8) != RAW_RATE) return D3S_ERR_ARGUMENT;
  if (read_u32(p + 12) < 16 || read_u32(p + 12) > 256 || read_u32(p + 16) < 4 || read_u32(p + 16) > 10000) return D3S_ERR_ARGUMENT;
  raw_taps = (int)read_u32(p + 12);
  count = (int)read_u32(p + 16);
  if (size != 20 + (size_t)count * (size_t)(2 + 2 * raw_taps) * 4) return D3S_ERR_ARGUMENT;

  d3s_sinc_init();
  h = (d3s_hrtf *)d3s_calloc(1, sizeof *h);
  if (!h) return D3S_ERR_MEMORY;
  h->refs.v = 1;
  h->fs = sample_rate;
  h->taps = D3S_MIN(D3S_HEAD_TAPS, ((int)(128 * h->fs / RAW_RATE) + 7) & ~7);
  b.raw_size = (int)ceil(raw_taps * h->fs / RAW_RATE) + 16;
  for (n = 2048; n < 7 * b.raw_size; ) n *= 2;
  h->at = (double (*)[3])d3s_alloc((size_t)count * sizeof *h->at);
  h->delay = (float *)d3s_alloc((size_t)count * 2 * sizeof(float));
  h->response = (float *)d3s_alloc((size_t)count * 2 * (size_t)h->taps * sizeof(float));
  b.order = (int *)d3s_alloc((size_t)n * sizeof(int));
  b.re = (float *)d3s_alloc((size_t)n * sizeof(float));
  b.im = (float *)d3s_alloc((size_t)n * sizeof(float));
  if (sample_rate < RAW_RATE) b.low = make_low(RAW_RATE / h->fs);
  b.phase = (double *)d3s_alloc((size_t)n * sizeof(double));
  b.raw = (float *)d3s_alloc((size_t)b.raw_size * sizeof(float));
  if (!d3s_fft_init(&b.fft, n) || !h->at || !h->delay || !h->response || !b.order || !b.re || !b.im || !b.phase || (sample_rate < RAW_RATE && !b.low) || !b.raw) {
    result = D3S_ERR_MEMORY;
    goto fail;
  }
  for (i = 0; i < n; i++) {
    int r = 0;
    for (j = 1; j < n; j *= 2) r = r * 2 + ((i & j) != 0);
    b.order[i] = r;
  }

  p += 20;
  for (i = 0; i < count; i++, p += (size_t)(2 + 2 * raw_taps) * 4) {
    const double az = read_f32(p) * D3S_PI / 180, el = read_f32(p + 4) * D3S_PI / 180;
    double v[3];
    if (!(fabs(az) <= 2 * D3S_PI + 1e-6) || !(fabs(el) <= D3S_PI / 2 + 1e-6)) goto fail;
    v[0] = sin(az) * cos(el);
    v[1] = sin(el);
    v[2] = -cos(az) * cos(el);
    for (j = 0; j < h->count; j++) {
      double d = 0;
      for (k = 0; k < 3; k++) d += (v[k] - h->at[j][k]) * (v[k] - h->at[j][k]);
      if (d < SAME) break;
    }
    if (j < h->count) continue;                    /* полюс, записанный несколько раз */
    memcpy(h->at[h->count], v, sizeof v);
    for (e = 0; e < 2; e++) {
      float line[256 + 2 * D3S_SINC_TAPS] = {0};
      const double step = RAW_RATE / h->fs;
      double energy = 0;
      for (k = 0; k < raw_taps; k++) {
        const float x = read_f32(p + 8 + (size_t)(e * raw_taps + k) * 4);
        if (!isfinite(x) || fabsf(x) > 16) goto fail;
        line[D3S_SINC_TAPS + k] = x;
        energy += x * x;
      }
      if (!(energy > 1e-15)) goto fail;
      for (k = 0; k < b.raw_size; k++) {
        const double at = k * step;
        const int whole = (int)at;
        if (sample_rate == RAW_RATE) b.raw[k] = k < raw_taps ? line[D3S_SINC_TAPS + k] : 0;
        else if (step > 1) b.raw[k] = narrow(b.low, (int)(LOW_HALF * step), line + D3S_SINC_TAPS, raw_taps, at);
        else b.raw[k] = whole > raw_taps + 15 ? 0 : (float)step * d3s_sinc_read(line + D3S_SINC_TAPS + whole - 15, at - whole, 1);
      }
      h->delay[2 * h->count + e] = (float)(split_response(&b, h->fs, h->response + (size_t)(2 * h->count + e) * (size_t)h->taps, h->taps) / h->fs);
      mean += h->delay[2 * h->count + e];
    }
    h->count++;
  }
  if (h->count < 4 || !build_triangles(h)) goto fail;

  /* в среднем по сфере — та же громкость, что у расчётной головы */
  for (k = 0; k < D3S_BANDS; k++) {
    double s = 0;
    for (i = 0; i < h->count; i++) for (e = 0; e < 2; e++) {
      const double a = d3s_head_shadow(k, e ? h->at[i][0] : -h->at[i][0], h->at[i][2]);
      s += a * a;
    }
    if (!b.octave[k]) continue;                    /* полоса выше частоты движка */
    sphere += log(s / (2 * h->count));
    bank += log(b.power[k] / (double)b.octave[k]);
    bands++;
  }
  gain = (float)exp((sphere - bank) / 2 / bands);
  for (i = 0; i < h->count * 2 * h->taps; i++) h->response[i] *= gain;
  for (i = 0; i < h->count * 2; i++) {
    h->delay[i] = (float)d3s_clamp(h->delay[i] - mean / (2 * h->count), -MAX_EAR_DELAY, MAX_EAR_DELAY);
  }
  *out = h;
  h = NULL;
  result = D3S_OK;
fail:
  if (h) release(h);
  d3s_fft_free(&b.fft);
  d3s_free(b.order);
  d3s_free(b.re);
  d3s_free(b.im);
  d3s_free(b.low);
  d3s_free(b.phase);
  d3s_free(b.raw);
  return result;
}

void d3s_hrtf_keep(d3s_hrtf *h) { d3s_add(&h->refs, 1); }
void d3s_hrtf_destroy(d3s_hrtf *h) { if (h && d3s_add(&h->refs, -1) == 0) release(h); }
int d3s_hrtf_taps(const d3s_hrtf *h) { return h->taps; }
double d3s_hrtf_rate(const d3s_hrtf *h) { return h->fs; }

void d3s_hrtf_pick(const d3s_hrtf *h, const double dir[3], d3s_head_pick *out) {
  double w[3], sum = 0;
  const int t = locate(h, h->seed[cell_of(dir)], dir, w);
  int k, e;
  out->delay[0] = out->delay[1] = 0;
  for (k = 0; k < 3; k++) { w[k] = D3S_MAX(w[k], 0.0); sum += w[k]; }
  for (k = 0; k < 3; k++) {
    out->node[k] = h->tri[t].v[k];
    out->weight[k] = sum > 0 ? (float)(w[k] / sum) : k == 0;
    for (e = 0; e < 2; e++) out->delay[e] += out->weight[k] * h->delay[2 * out->node[k] + e];
  }
}

void d3s_hrtf_mix(const d3s_hrtf *h, const d3s_head_pick *p, int ear, float *D3S_RESTRICT out) {
  const float *a[3];
  int i, k;
  for (k = 0; k < 3; k++) a[k] = h->response + (size_t)(2 * p->node[k] + ear) * (size_t)h->taps;
  for (i = 0; i < h->taps; i++) out[i] = p->weight[0] * a[0][i] + p->weight[1] * a[1][i] + p->weight[2] * a[2][i];
}

/*
 * Бинауральный спатиализатор: прямой звук, обход преград и отражения одного
 * источника. Начинался как порт src/audio/worklets/spatializer.js.
 *
 * Сигнал делится на полосы до линии задержки, а не после каждого отвода, как
 * в JS: фильтры линейны, результат тот же, зато вместо двух рекурсивных
 * фильтров на отвод остаётся короткая свёртка, которая ложится в SIMD.
 */
#include "dsp.h"

#define GUARD 8                    /* запас на длину ядра интерполяции */
#define STIFFNESS 40.0             /* 1/с: выше — короче отставание, но слышнее кадры */
#define MAX_RATE 0.5               /* тон меняется не больше чем в 0.5..1.5 раза */
#define JUMP_RATE 0.15             /* 50 м/с с места: скорее телепорт, чем движение */
#define JUMP_MIN_SECONDS 0.0015    /* меньше полуметра скачком не считается */
#define MAX_LAG_SECONDS 0.04
#define FADE_SECONDS 0.012
#define SILENT 1e-6f

/* ---------------- запас кусков ---------------- */

static float *chunk_data(const d3s_pool *p, int32_t id) {
  return p->segments[id / D3S_SEGMENT] + (size_t)(id % D3S_SEGMENT) * 3 * D3S_CHUNK;
}

int d3s_pool_init(d3s_pool *p, int max_chunks) {
  memset(p, 0, sizeof *p);
  p->segment_max = D3S_MAX(1, (max_chunks + D3S_SEGMENT - 1) / D3S_SEGMENT);
  p->segments = (float **)d3s_calloc((size_t)p->segment_max, sizeof *p->segments);
  p->spare = (int32_t *)d3s_alloc((size_t)p->segment_max * D3S_SEGMENT * sizeof *p->spare);
  if (!p->segments || !p->spare || !d3s_pool_reserve(p, 1)) { d3s_pool_free(p); return 0; }
  d3s_pool_sync(p);
  return 1;
}

void d3s_pool_free(d3s_pool *p) {
  int i;
  for (i = 0; i < p->allocated; i++) d3s_free(p->segments[i]);
  d3s_free(p->segments);
  d3s_free(p->spare);
  memset(p, 0, sizeof *p);
}

int d3s_pool_reserve(d3s_pool *p, int chunks) {
  while (p->allocated < p->segment_max && p->allocated * D3S_SEGMENT < chunks) {
    float *m = (float *)d3s_alloc((size_t)D3S_SEGMENT * 3 * D3S_CHUNK * sizeof(float));
    if (!m) return 0;
    p->segments[p->allocated++] = m;
    d3s_store(&p->published, p->allocated);
  }
  return 1;
}

void d3s_pool_sync(d3s_pool *p) {
  const int count = d3s_load(&p->published);
  int i;
  for (; p->segment_count < count; p->segment_count++) {
    /* младшие номера сверху: память трогается подряд */
    for (i = D3S_SEGMENT - 1; i >= 0; i--) p->spare[p->spare_count++] = p->segment_count * D3S_SEGMENT + i;
  }
}

/* ---------------- линия задержки ---------------- */

int d3s_spat_chunks(double fs, double seconds, int block) {
  return (int)ceil((seconds + D3S_SLACK_SECONDS) * fs / D3S_CHUNK) + 2 * block / D3S_CHUNK + 3;
}

int d3s_spat_init(d3s_spatializer *s, d3s_pool *pool, double fs, double max_seconds) {
  const int need = d3s_spat_chunks(fs, max_seconds, D3S_MAX_BLOCK);
  int i;
  memset(s, 0, sizeof *s);
  s->pool = pool;
  s->fs = fs;
  s->max_delay = max_seconds * fs;
  for (s->map_size = 16; s->map_size < need; ) s->map_size *= 2;
  s->map = (int32_t *)d3s_alloc((size_t)s->map_size * sizeof *s->map);
  if (!s->map) return 0;
  for (i = 0; i < s->map_size; i++) s->map[i] = -1;
  s->a_low = (float)(1 - exp(-2 * D3S_PI * 500 / fs));
  s->a_mid = (float)(1 - exp(-2 * D3S_PI * 4000 / fs));
  d3s_spat_reset(s);
  return 1;
}

void d3s_spat_free(d3s_spatializer *s) { d3s_free(s->map); memset(s, 0, sizeof *s); }

/* Вернуть в запас куски старше номера до. */
static void drop_chunks(d3s_spatializer *s, int64_t to) {
  int64_t last = (s->w + D3S_CHUNK - 1) / D3S_CHUNK;
  to = D3S_MIN(to, last);
  for (; s->first < to; s->first++) {
    int32_t *id = &s->map[s->first & (s->map_size - 1)];
    if (*id >= 0) { s->pool->spare[s->pool->spare_count++] = *id; *id = -1; }
  }
}

void d3s_spat_reset(d3s_spatializer *s) {
  drop_chunks(s, INT64_MAX);
  memset(s->taps, 0, sizeof s->taps);
  memset(s->notch, 0, sizeof s->notch);
  s->w = s->first = 0;
  s->end = -1;
  s->low = s->mid = 0;
  s->notch_hz = s->target_hz = 8000;
  s->notch_db = s->target_db = 0;
  s->interval = s->fs / 60;
  s->fresh = 1;
}

/* n отсчётов; граница куска, если попадётся, — забота вызывающего. */
static void write_line(d3s_spatializer *s, const float *in, int n) {
  const int64_t chunk = s->w / D3S_CHUNK;
  const int at = (int)(s->w % D3S_CHUNK);
  int32_t *id = &s->map[chunk & (s->map_size - 1)];
  float low = s->low, mid = s->mid, *a;
  int i;
  if (!in && fabsf(low) + fabsf(mid) < 1e-9f) { s->low = s->mid = 0; return; }
  if (*id < 0) {
    if (!s->pool->spare_count) return;         /* память кончилась: кусок останется тишиной */
    *id = s->pool->spare[--s->pool->spare_count];
    memset(chunk_data(s->pool, *id), 0, 3 * D3S_CHUNK * sizeof(float));
  }
  a = chunk_data(s->pool, *id) + at;
  for (i = 0; i < n; i++) {
    float x = in ? in[i] : 0, rest;
    low += s->a_low * (x - low);
    rest = x - low;
    mid += s->a_mid * (rest - mid);
    a[i] = low;
    a[i + D3S_CHUNK] = mid;
    a[i + 2 * D3S_CHUNK] = rest - mid;
  }
  s->low = low;
  s->mid = mid;
}

/* Три полосы отрезка [from, from + n) в один сигнал; усиления идут по прямой.
   0 — на отрезке нет ничего, кроме тишины. */
static int mix_bands(const d3s_spatializer *s, int64_t from, int n, const float g0[3], const float g1[3], float *D3S_RESTRICT out) {
  const float da = (g1[0] - g0[0]) / (float)n, db = (g1[1] - g0[1]) / (float)n, dc = (g1[2] - g0[2]) / (float)n;
  int done = 0, sound = 0;
  while (done < n) {
    const int64_t at = from + done;
    const int offset = (int)(at & (D3S_CHUNK - 1)), take = D3S_MIN(D3S_CHUNK - offset, n - done);
    const int32_t id = at >= s->first * D3S_CHUNK ? s->map[(at / D3S_CHUNK) & (s->map_size - 1)] : -1;
    float *D3S_RESTRICT o = out + done;
    int i;
    if (id < 0) memset(o, 0, (size_t)take * sizeof(float));
    else {
      const float *D3S_RESTRICT a = chunk_data(s->pool, id) + offset;
      const float *D3S_RESTRICT b = a + D3S_CHUNK, *D3S_RESTRICT c = b + D3S_CHUNK;
      const float ga = g0[0] + da * (float)done, gb = g0[1] + db * (float)done, gc = g0[2] + dc * (float)done;
      for (i = 0; i < take; i++) {
        const float t = (float)i;
        o[i] = (ga + da * t) * a[i] + (gb + db * t) * b[i] + (gc + dc * t) * c[i];
      }
      sound = 1;
    }
    done += take;
  }
  return sound;
}

/* ---------------- дробная задержка ---------------- */

/*
 * Ядро на 8 отсчётов: веса пар, симметричных относительно середины, — чётный
 * и нечётный многочлены от z = дробная часть - 0.5. Кубические многочлены оно
 * воспроизводит точно, остальное подогнано по МНК до 16 кГц: ошибка -83 дБ на
 * 2 кГц, -44 дБ на 14 кГц, завал 0.3 дБ на 16 кГц (у Катмулла–Рома 3.3 дБ, и
 * он «дышит», пока источник движется).
 */
static const float even[4][2] = {
  {0.614925359555902f, -0.465607657787509f}, {-0.154986583855565f, 0.630709118188701f},
  {0.049293587314137f, -0.203299881406150f}, {-0.009232363014474f, 0.038198421004959f}};
static const float odd[4][2] = {
  {1.222595988723714f, -0.895888528449523f}, {-0.097554486197773f, 0.393455121806348f},
  {0.016849424041624f, -0.068433043759875f}, {-0.002025664334072f, 0.008241197404264f}};

static void still8(const float *D3S_RESTRICT x, float z, float *D3S_RESTRICT out, int n) {
  float w[8];
  int i, m;
  for (m = 0; m < 4; m++) {
    float e = even[m][0] + even[m][1] * z * z, o = (odd[m][0] + odd[m][1] * z * z) * z;
    w[3 - m] = e - o;
    w[4 + m] = e + o;
  }
  for (i = 0; i < n; i++) {
    out[i] += w[0] * x[i] + w[1] * x[i + 1] + w[2] * x[i + 2] + w[3] * x[i + 3]
            + w[4] * x[i + 4] + w[5] * x[i + 5] + w[6] * x[i + 6] + w[7] * x[i + 7];
  }
}

/* Катмулл–Ром: отражениям, которые и так окрашены стенами, его достаточно. */
static void still4(const float *D3S_RESTRICT x, float f, float *D3S_RESTRICT out, int n) {
  const float w0 = ((-0.5f * f + 1) * f - 0.5f) * f, w1 = (1.5f * f - 2.5f) * f * f + 1;
  const float w2 = ((-1.5f * f + 2) * f + 0.5f) * f, w3 = (0.5f * f - 0.5f) * f * f;
  int i;
  for (i = 0; i < n; i++) out[i] += w0 * x[i] + w1 * x[i + 1] + w2 * x[i + 2] + w3 * x[i + 3];
}

#define SPAN_MAX (D3S_CHUNK * 2 + 2 * GUARD)

static void slide8(const float *D3S_RESTRICT x, float z, float dz, float *D3S_RESTRICT out, int n) {
  int i;
  for (i = 0; i < n; i++) {
    const float t = z + dz * (float)i, u = t * t;
    const float s0 = x[i + 3] + x[i + 4], s1 = x[i + 2] + x[i + 5], s2 = x[i + 1] + x[i + 6], s3 = x[i] + x[i + 7];
    const float d0 = x[i + 4] - x[i + 3], d1 = x[i + 5] - x[i + 2], d2 = x[i + 6] - x[i + 1], d3 = x[i + 7] - x[i];
    out[i] += even[0][0] * s0 + even[1][0] * s1 + even[2][0] * s2 + even[3][0] * s3
            + u * (even[0][1] * s0 + even[1][1] * s1 + even[2][1] * s2 + even[3][1] * s3)
            + t * (odd[0][0] * d0 + odd[1][0] * d1 + odd[2][0] * d2 + odd[3][0] * d3
                   + u * (odd[0][1] * d0 + odd[1][1] * d1 + odd[2][1] * d2 + odd[3][1] * d3));
  }
}

static void slide4(const float *D3S_RESTRICT x, float z, float dz, float *D3S_RESTRICT out, int n) {
  int i;
  for (i = 0; i < n; i++) {
    const float t = z + dz * (float)i, a = x[i], b = x[i + 1], c = x[i + 2], d = x[i + 3];
    out[i] += b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
  }
}

/*
 * Движущийся отвод, отсюда берётся доплер. Скорость чтения близка к единице,
 * поэтому подряд идущие выходы долго берут подряд идущие входы: такие
 * отрезки без ветвлений ложатся в SIMD.
 */
static void moving(const float *x, double f, double step, int fine, float *out, int n) {
  const double drift = step - 1;
  int i = 0;
  while (i < n) {
    const double p = f + step * i, part = p - floor(p);
    const double room = drift > 0 ? (1 - part) / drift : -part / drift;
    const int k = (int)floor(p), length = room + 1 < n - i ? (int)room + 1 : n - i;
    if (fine) slide8(x + k, (float)(part - 0.5), (float)drift, out + i, length);
    else slide4(x + k, (float)part, (float)drift, out + i, length);
    i += length;
  }
}

/* Одно чтение для обоих ушей: задержка идёт от d0 к d1, разница ушей — от s0 к s1. */
static int read_head(const d3s_spatializer *s, double d0, double d1, float s0, float s1,
                     float g0[2][3], float g1[2][3], int fine, float *const out[2], int n) {
  float x[SPAN_MAX];
  const int before = fine ? 3 : 1, length = fine ? 8 : 4;
  int e, sound = 0;
  for (e = 0; e < 2; e++) {
    const double p0 = (double)s->w - d0 - (e ? -s0 : s0), p1 = (double)(s->w + n) - d1 - (e ? -s1 : s1);
    const double base = floor(p0), step = (p1 - p0) / n;
    const double f = p0 - base;
    const int still = fabs(step - 1) < 1e-7;
    const int pairs = still ? n : (int)(f + step * (n - 1)) + 2;
    if (!mix_bands(s, (int64_t)base - before, pairs + length - 1, g0[e], g1[e], x)) continue;
    sound = 1;
    if (!still) moving(x, f, step, fine, out[e], n);
    else if (fine) still8(x, (float)(f - 0.5), out[e], n);
    else still4(x, (float)f, out[e], n);
  }
  return sound;
}

/* ---------------- отводы ---------------- */

static float gain_sum(float g[2][3]) {
  return g[0][0] + g[0][1] + g[0][2] + g[1][0] + g[1][1] + g[1][2];
}

void d3s_spat_set_taps(d3s_spatializer *s, const d3s_tap *taps, int count, double time) {
  const double elapsed = s->fresh ? 0 : (time - s->time) * s->fs;
  const int ramp = (int)d3s_clamp(elapsed, D3S_CHUNK, 0.03 * s->fs);
  float notch = 0;
  int i, e, b;
  s->time = time;
  if (elapsed > 0) s->interval += (D3S_MIN(elapsed, 0.2 * s->fs) - s->interval) * 0.2;
  for (i = 0; i < D3S_TAPS; i++) {
    memset(s->taps[i].target, 0, sizeof s->taps[i].target);
    s->taps[i].ramp = ramp;
  }
  s->target_db = 0;
  for (i = 0; i < count; i++) {
    const d3s_tap *t = &taps[i];
    d3s_tap_state *q = &s->taps[t->id];
    const double side = ((double)t->delay[0] - t->delay[1]) * 0.5 * s->fs;
    const double goal = d3s_clamp(((double)t->delay[0] + t->delay[1]) * 0.5 * s->fs, fabs(side) + GUARD, s->max_delay);
    for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) q->target[e][b] = t->gain[e][b];
    q->side_goal = (float)side;
    if (!q->active) {
      memset(q->gain, 0, sizeof q->gain);
      /* атаку нового голоса глушить нельзя; путь, появившийся позже, вводится плавно */
      if (s->fresh) memcpy(q->gain, q->target, sizeof q->gain);
      q->active = 1;
      q->jump = q->fade = 0;
      q->delay = q->goal = goal;
      q->rate = q->slope = 0;
      q->side = q->side_goal;
    } else {
      const double step = goal - q->goal, slope = elapsed > 0 ? step / elapsed : 0;
      /* быстрее звука бывают и самолёты: телепорт — это рывок, а не движение */
      const int same_motion = slope * q->slope > 0 && fabs(q->slope) > 0.5 * fabs(slope);
      if (fabs(step) > JUMP_MIN_SECONDS * s->fs && (elapsed <= 0 || (fabs(slope) > JUMP_RATE && !same_motion))) q->jump = 1;
      q->slope = slope;
      q->goal = goal;
    }
    /* вырез один на оба безотражательных пути: по тому, который громче */
    if (t->notch_hz > 0 && gain_sum(q->target) > notch) {
      notch = gain_sum(q->target);
      s->target_hz = t->notch_hz;
      s->target_db = t->notch_db;
    }
  }
  if (s->fresh && s->target_db < 0) { s->notch_hz = s->target_hz; s->notch_db = s->target_db; }
  s->fresh = 0;
}

/* Один отвод на отрезке n. out == NULL — двигать, но не читать. 1 — что-то прозвучало. */
static int run_tap(d3s_spatializer *s, d3s_tap_state *q, int fine, float *const *out, int n) {
  const float part = q->ramp > n ? (float)n / (float)q->ramp : 1;
  const double w = d3s_clamp(1.2 * s->fs / s->interval, 15, STIFFNESS) / s->fs, k = exp(-w * n);
  double from, next, rate, miss, turn;
  float g1[2][3], side0, side1;
  int e, b, sound = 0;

  for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) g1[e][b] = q->gain[e][b] + (q->target[e][b] - q->gain[e][b]) * part;
  q->ramp = q->ramp > n ? q->ramp - n : 0;
  if (gain_sum(q->gain) + gain_sum(g1) < SILENT) {       /* неслышный отвод просто переставляется */
    memcpy(q->gain, g1, sizeof q->gain);
    q->delay = q->goal;
    q->side = q->side_goal;
    q->rate = 0;
    q->fade = q->jump = 0;
    if (gain_sum(q->target) < SILENT) q->active = 0;
    return 0;
  }

  if (!q->fade && (q->jump || fabs(q->goal - q->delay) > MAX_LAG_SECONDS * s->fs)) {
    q->jump = 0;
    q->old_delay = q->delay;
    q->old_side = q->side;
    q->delay = q->goal;
    q->side = q->side_goal;
    q->rate = 0;
    q->fade = q->fade_total = D3S_MAX(1, (int)(FADE_SECONDS * s->fs / n + 0.5)) * n;
  }

  /* точное решение пружины с критическим затуханием на отрезке */
  from = q->delay;
  miss = from - q->goal;
  turn = q->rate + w * miss;
  next = q->goal + (miss + turn * n) * k;
  rate = (q->rate - w * turn * n) * k;
  if (fabs(next - from) > MAX_RATE * n) {
    rate = next > from ? MAX_RATE : -MAX_RATE;
    next = from + rate * n;
  }
  if (fabs(next - q->goal) < 1e-3 && fabs(rate) < 1e-7) { next = q->goal; rate = 0; }
  side0 = q->side;
  side1 = side0 + (q->side_goal - side0) * part;

  if (out && !q->fade) sound = read_head(s, from, next, side0, side1, q->gain, g1, fine, out, n);
  else if (out) {
    const float w0 = 1 - (float)q->fade / (float)q->fade_total, w1 = w0 + (float)n / (float)q->fade_total;
    float a0[2][3], a1[2][3], b0[2][3], b1[2][3];
    for (e = 0; e < 2; e++) for (b = 0; b < 3; b++) {
      a0[e][b] = q->gain[e][b] * w0; b0[e][b] = q->gain[e][b] - a0[e][b];
      a1[e][b] = g1[e][b] * w1; b1[e][b] = g1[e][b] - a1[e][b];
    }
    sound = read_head(s, from, next, side0, side1, a0, a1, fine, out, n);
    sound |= read_head(s, q->old_delay, q->old_delay, q->old_side, q->old_side, b0, b1, fine, out, n);
  }
  q->fade = D3S_MAX(0, q->fade - n);
  q->delay = next;
  q->rate = rate;
  q->side = side1;
  memcpy(q->gain, g1, sizeof q->gain);
  return sound;
}

/* Peaking EQ (RBJ), отрицательное усиление — вырез. */
static void notch_process(d3s_spatializer *s, float *const ear[2], int n) {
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

int d3s_spat_process(d3s_spatializer *s, const float *in, float *l, float *r, int n, int ending) {
  float near_l[D3S_MAX_BLOCK], near_r[D3S_MAX_BLOCK];
  const double kn = 1 - pow(0.75, n / 128.0);
  double oldest = 0, keep;
  int at, m, t, e, i, sound = 0;

  if (ending && s->end < 0) s->end = s->w;
  s->notch_hz += (s->target_hz - s->notch_hz) * kn;
  s->notch_db += (s->target_db - s->notch_db) * kn;
  if (l) {
    memset(near_l, 0, (size_t)n * sizeof(float));
    memset(near_r, 0, (size_t)n * sizeof(float));
  }

  for (at = 0; at < n; at += m) {
    /* вырез ушной раковины — только на том, что пришло без отражений */
    float *const direct[2] = {near_l + at, near_r + at};
    float *rest[2] = {NULL, NULL};
    if (l) { rest[0] = l + at; rest[1] = r + at; }
    m = D3S_MIN(n - at, D3S_CHUNK - (int)(s->w & (D3S_CHUNK - 1)));
    if (l) write_line(s, in ? in + at : NULL, m);
    for (t = 0; t < D3S_TAPS; t++) {
      const int fine = t < D3S_TAP_IMAGE;
      if (s->taps[t].active) sound |= run_tap(s, &s->taps[t], fine, !l ? NULL : fine ? direct : rest, m) && fine;
    }
    s->w += m;
  }

  if (sound || fabs(s->notch[0].y1) + fabs(s->notch[1].y1) > 1e-9) {
    float *const ear[2] = {near_l, near_r}, *const out[2] = {l, r};
    if (l) {
      if (s->notch_db < -0.2) notch_process(s, ear, n);
      for (e = 0; e < 2; e++) for (i = 0; i < n; i++) out[e][i] += ear[e][i];
    }
  }

  for (t = 0; t < D3S_TAPS; t++) {
    const d3s_tap_state *q = &s->taps[t];
    if (!q->active) continue;
    oldest = D3S_MAX(oldest, D3S_MAX(q->delay, q->goal) + fabsf(q->side) + fabsf(q->side_goal));
    if (q->fade) oldest = D3S_MAX(oldest, q->old_delay + fabsf(q->old_side));
  }
  keep = (double)s->w - oldest - GUARD;
  if (s->end >= 0 && keep >= (double)s->end) return 0;
  if (!ending) keep -= D3S_SLACK_SECONDS * s->fs;
  {
    /* больше кольца номеров не удержать в любом случае */
    const int64_t least = s->w / D3S_CHUNK - s->map_size + D3S_MAX_BLOCK / D3S_CHUNK + 1;
    const int64_t to = keep > 0 ? (int64_t)keep / D3S_CHUNK : 0;
    drop_chunks(s, D3S_MAX(to, least));
  }
  return 1;
}

/* Голоса, шины, события и память — то, на что опирается игра. */
#include "check.h"
#include <string.h>
#include "d3sound/d3sound.h"
#include "platform.h"

#define FS 48000
#define STEP 800                              /* кадр 1/60 с */

static const d3s_vec3 UP = {0, 1, 0}, AHEAD = {0, 0, -1};
static d3s_vec3 v3(double x, double y, double z) { d3s_vec3 v; v.x = (float)x; v.y = (float)y; v.z = (float)z; return v; }
static double db(double a, double b) { return 10 * log10((a + 1e-30) / (b + 1e-30)); }

static d3s_engine *make(int voices, int active) {
  d3s_config c = d3s_config_default();
  d3s_engine *e = NULL;
  c.worker_threads = 0;
  c.sim_budget_ms = 0;
  c.field_slots = 0;
  c.reflection_voices = 0;
  c.max_voices = (uint32_t)voices;
  c.active_voices = (uint32_t)active;
  CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
  d3s_engine_set_reverb(e, D3S_REVERB_OFF);
  d3s_engine_set_listener(e, v3(0, 0, 0), AHEAD, UP);
  return e;
}

static d3s_sound *tone_at(double hz, int frames, int rate, int channels) {
  float *x = (float *)malloc((size_t)frames * (size_t)channels * sizeof(float));
  d3s_sound *s;
  int i;
  for (i = 0; i < frames * channels; i++) x[i] = (float)(0.25 * sin(2 * 3.14159265358979 * hz * (i / channels) / rate));
  s = d3s_sound_create(x, (uint32_t)frames, (uint32_t)channels, (uint32_t)rate);
  free(x);
  return s;
}

static d3s_voice_params at(d3s_sound *s, double z, int loop) {
  d3s_voice_params p = d3s_voice_params_default();
  p.sound = s;
  p.position = v3(0, 0, z);
  p.loop = loop;
  return p;
}

static double run(d3s_engine *e, int frames, float *keep) {
  static float buf[STEP * 2];
  double sum = 0;
  int i;
  for (; frames > 0; frames--) {
    d3s_engine_update(e, 1.0f / 60);
    d3s_engine_render(e, buf, STEP);
    for (i = 0; i < STEP * 2; i++) sum += buf[i] * buf[i];
    if (keep) { memcpy(keep, buf, sizeof buf); keep += STEP * 2; }
  }
  return sum;
}

static void test_events(void) {
  d3s_engine *e = make(2, 2);
  d3s_sound *s = tone_at(440, 4800, FS, 1), *loop = tone_at(440, 4800, FS, 1);
  d3s_voice_params p = at(s, -2, 0);
  d3s_voice a, b, c, d;
  d3s_event q;
  int frames;
  p.user = 7;
  a = d3s_voice_play(e, &p);
  for (frames = 0; !d3s_engine_poll_event(e, &q) && frames < 100; frames++) run(e, 1, NULL);
  CHECK(q.voice == a && q.reason == D3S_END_FINISHED && q.user == 7, "событие конца");
  CHECK(frames >= 7 && frames <= 9, "звук 0.1 с кончился на кадре %d", frames);
  CHECK(!d3s_engine_poll_event(e, &q), "второе событие на тот же голос");

  /* места заняты: тише и не важнее — уступает; неважному новичку — отказ */
  p = at(loop, -2, 1); p.user = 1; a = d3s_voice_play(e, &p);
  p = at(loop, -9, 1); p.user = 2; b = d3s_voice_play(e, &p);
  run(e, 5, NULL);
  p = at(loop, -3, 1); p.priority = 100;
  CHECK(!d3s_voice_play(e, &p), "неважный вытеснил важного");
  p.priority = 128; p.user = 3;
  c = d3s_voice_play(e, &p);
  CHECK(c && !d3s_voice_is_playing(e, b) && d3s_voice_is_playing(e, a), "уступить должен тихий");
  run(e, 3, NULL);
  CHECK(d3s_engine_poll_event(e, &q) && q.voice == b && q.reason == D3S_END_STOLEN && q.user == 2, "событие вытеснения");
  /* важный далёкий остаётся, хотя он тише */
  d3s_voice_set_priority(e, a, 10);
  d3s_voice_set_position(e, c, v3(0, 0, -50));
  p.priority = 128;
  d = d3s_voice_play(e, &p);
  CHECK(d && d3s_voice_is_playing(e, c) && !d3s_voice_is_playing(e, a), "важность главнее громкости");
  run(e, 3, NULL);
  CHECK(d3s_engine_poll_event(e, &q) && q.voice == a && q.reason == D3S_END_STOLEN, "вытеснен неважный");
  d3s_voice_stop(e, d);
  run(e, 4, NULL);
  CHECK(d3s_engine_poll_event(e, &q) && q.voice == d && q.reason == D3S_END_STOPPED, "событие остановки");
  /* запущен и остановлен до первого update */
  d = d3s_voice_play(e, &p);
  d3s_voice_stop(e, d);
  CHECK(d3s_engine_poll_event(e, &q) && q.voice == d && q.reason == D3S_END_STOPPED && !d3s_engine_poll_event(e, &q), "остановлен до начала");
  d3s_sound_destroy(s);
  d3s_sound_destroy(loop);
  d3s_engine_destroy(e);
}

/* Очередь выстрелов: голосов всегда хватает, каждому ровно одно событие. */
static void test_burst(void) {
  d3s_engine *e = make(8, 4);
  d3s_sound *s = tone_at(300, 3000, FS, 1);
  d3s_voice_params p = at(s, -3, 0);
  d3s_event q;
  d3s_stats st;
  int i, k, played = 0, events = 0;
  for (i = 0; i < 200; i++) {
    for (k = 0; k < 3; k++) { p.position.x = (float)(k + i % 5); played += d3s_voice_play(e, &p) != 0; }
    run(e, 1, NULL);
    while (d3s_engine_poll_event(e, &q)) events++;
  }
  run(e, 20, NULL);
  while (d3s_engine_poll_event(e, &q)) events++;
  d3s_engine_get_stats(e, &st);
  CHECK(played == 600 && events == played && st.voices == 0, "запущено %d, событий %d, осталось %u", played, events, st.voices);
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

/* Число потоков меняется на ходу; расчёты из очереди не теряются. */
static void test_workers(void) {
  static const uint32_t threads[6] = {3, 0, 1, 4, 0, 2};
  static float out[STEP * 2];
  d3s_config c = d3s_config_default();
  d3s_scene *room = d3s_scene_create();
  d3s_room r = {8, 9, 3, D3S_MAT_BRICK, D3S_MAT_PARQUET, D3S_MAT_PLASTER};
  d3s_sound *s = tone_at(300, 4800, FS, 1);
  d3s_engine *e = NULL;
  d3s_stats st;
  int i, k, f;
  c.worker_threads = 0;
  CHECK(d3s_scene_set_room(room, &r) == D3S_OK && d3s_engine_create(&c, &e) == D3S_OK, "движок");
  d3s_engine_set_scene(e, room);
  for (i = 0; i < 6; i++) { d3s_voice_params p = at(s, i - 3.0, 1); p.position.x = (float)i - 2.5f; p.position.y = 1; d3s_voice_play(e, &p); }
  for (k = 0; k < 6; k++) {
    CHECK(d3s_engine_set_workers(e, threads[k], threads[k] ? 50.0f : 0.0f) == D3S_OK, "потоков %u", threads[k]);
    for (f = 0; f < 5; f++) { d3s_engine_update(e, 0.7f); d3s_engine_render(e, out, STEP); }
  }
  CHECK(d3s_engine_set_workers(e, 0, 0) == D3S_OK, "без потоков");
  d3s_engine_update(e, 0.01f);
  d3s_engine_get_stats(e, &st);
  CHECK(st.sims_running == 0 && st.sims_done >= 5, "расчётов %u, висит %u", st.sims_done, st.sims_running);
  CHECK(d3s_engine_set_workers(e, 1000, 0) == D3S_ERR_ARGUMENT && d3s_engine_set_workers(e, 1, NAN) == D3S_ERR_ARGUMENT, "неверные параметры");
  d3s_engine_destroy(e);
  d3s_sound_destroy(s);
  d3s_scene_destroy(room);
}

static void test_fade(void) {
  static float out[60 * STEP * 2];
  d3s_engine *e = make(4, 4);
  d3s_sound *s = tone_at(480, 4800, FS, 1);
  d3s_voice_params p = at(s, -100, 1);         /* 0.3 с звука в пути */
  d3s_voice v = d3s_voice_play(e, &p);
  d3s_event q;
  double level[12], full;
  int i, k;
  run(e, 40, NULL);
  full = sqrt(run(e, 6, NULL) / 6);
  d3s_voice_fade_out(e, v, 0.5f);
  CHECK(!d3s_voice_is_playing(e, v), "затухающий считается остановленным");
  run(e, 40, out);
  for (k = 0; k < 6; k++) {
    double sum = 0;
    for (i = k * 6 * STEP * 2; i < (k + 1) * 6 * STEP * 2; i++) sum += out[i] * out[i];
    level[k] = sqrt(sum / 6) / full;
  }
  for (k = 0; k < 5; k++) CHECK_NEAR(level[k], 0.9 - 0.2 * k, 0.04, 0, "затухание, %d-я десятая: %.2f", k, level[k]);
  CHECK(level[5] < 0.01, "после затухания %.3f", level[5]);
  CHECK(d3s_engine_poll_event(e, &q) && q.reason == D3S_END_STOPPED, "событие затухания");
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

static void test_buses(void) {
  d3s_engine *e = make(4, 4);
  d3s_sound *s = tone_at(480, FS, FS, 1);
  d3s_voice_params p = at(s, -2, 1);
  d3s_voice v;
  d3s_voice_info a, b;
  double full;
  p.bus = 3;
  v = d3s_voice_play(e, &p);
  run(e, 10, NULL);
  full = run(e, 6, NULL);
  d3s_engine_set_bus_gain(e, 3, 0.5f);
  run(e, 1, NULL);
  CHECK_NEAR(db(run(e, 6, NULL), full), -6.02, 0.05, 0, "шина вполовину");
  d3s_engine_set_bus_gain(e, 2, 0);
  CHECK_NEAR(db(run(e, 6, NULL), full), -6.02, 0.05, 0, "чужая шина");
  d3s_engine_set_bus_gain(e, 3, 1);
  d3s_engine_set_bus_paused(e, 3, 1);
  run(e, 2, NULL);
  d3s_voice_get_info(e, v, &a);
  CHECK(run(e, 30, NULL) < 1e-9, "на паузе звучит");
  d3s_voice_get_info(e, v, &b);
  CHECK(a.played == b.played && a.played > 0.1, "на паузе время идёт: %g → %g", a.played, b.played);
  d3s_engine_set_bus_paused(e, 3, 0);
  run(e, 2, NULL);
  CHECK_NEAR(db(run(e, 6, NULL), full), 0, 0.1, 0, "после паузы");
  p.bus = D3S_BUSES;
  CHECK(!d3s_voice_play(e, &p), "несуществующая шина");
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

/* Молчащий голос идёт вместе со временем и вступает с нужного места. */
static void test_sleeping(void) {
  static float a[90 * STEP * 2], b[90 * STEP * 2];
  int k;
  double err = 0, power = 0;
  for (k = 0; k < 2; k++) {
    d3s_engine *e = make(4, k ? 1 : 4);
    d3s_sound *s = tone_at(480, 31337, FS, 1), *hum = tone_at(100, FS, FS, 1);
    d3s_voice_params p = at(s, -4, 1), h = at(hum, -1, 1);
    d3s_voice v = d3s_voice_play(e, &p), loud = d3s_voice_play(e, &h);
    d3s_voice_info info;
    d3s_stats st;
    run(e, 40, NULL);
    d3s_voice_get_info(e, v, &info);
    d3s_engine_get_stats(e, &st);
    CHECK(info.active == !k && st.voices == 2 && st.active_voices == (k ? 1u : 2u), "спит: %d, считаются %u", !info.active, st.active_voices);
    CHECK_NEAR(info.played, 40.0 / 60, 0.011, 0, "сыграно %g с", info.played);
    d3s_voice_fade_out(e, loud, 0);
    run(e, 40, k ? b : a);
    d3s_voice_get_info(e, v, &info);
    CHECK(info.active, "не проснулся");
    d3s_sound_destroy(s);
    d3s_sound_destroy(hum);
    d3s_engine_destroy(e);
  }
  for (k = 10 * STEP * 2; k < 40 * STEP * 2; k++) { err += pow(a[k] - b[k], 2); power += a[k] * a[k]; }
  CHECK(power > 1 && db(err, power) < -60, "проснулся не там: разница %.1f дБ", db(err, power));
}

/* Без звукового устройства события приходят в те же кадры. */
static void test_dry(void) {
  int end[2][6], k, i;
  for (k = 0; k < 2; k++) {
    d3s_engine *e = make(8, 3);
    d3s_sound *s = tone_at(700, 20011, 44100, 1);
    d3s_voice v[6];
    int frame;
    for (i = 0; i < 6; i++) {
      d3s_voice_params p = at(s, -3 - i * 30.0, 0);
      p.pitch = 1 + 0.13f * (float)i;
      v[i] = d3s_voice_play(e, &p);
      end[k][i] = -1;
    }
    for (frame = 0; frame < 150; frame++) {
      static float buf[STEP * 2];
      d3s_event q;
      if (frame == 12) d3s_voice_stop(e, v[1]);
      d3s_voice_set_position(e, v[2], v3(frame * 0.2, 0, -5));
      d3s_voice_set_pitch(e, v[0], 1 + 0.002f * (float)frame);
      d3s_engine_update(e, 1.0f / 60);
      d3s_engine_render(e, k ? NULL : buf, STEP);
      while (d3s_engine_poll_event(e, &q)) for (i = 0; i < 6; i++) if (q.voice == v[i]) end[k][i] = frame;
    }
    d3s_sound_destroy(s);
    d3s_engine_destroy(e);
  }
  for (i = 0; i < 6; i++) CHECK(end[0][i] > 0 && end[0][i] == end[1][i], "голос %d: конец на кадре %d, без звука %d", i, end[0][i], end[1][i]);
}

/* Третья разность: на гладком тоне мала, на щелчке подскакивает. */
static double edge(const float *x, int n) {
  double most = 0;
  int i;
  for (i = 3; i < n; i++) most = fmax(most, fabs(x[2 * i] - 3.0 * x[2 * i - 2] + 3.0 * x[2 * i - 4] - x[2 * i - 6]));
  return most;
}

/* Звук, который кончился, места не занимает, даже если update ещё не было. */
static void test_finished_place(void) {
  d3s_engine *e = make(2, 2);
  d3s_sound *hum = tone_at(200, 4800, FS, 1), *shot = tone_at(900, 200, FS, 1);
  d3s_voice_params p = at(hum, -20, 1);
  static float buf[STEP * 2];
  d3s_voice ambient, a;
  int i;
  p.gain = 0.1f;
  ambient = d3s_voice_play(e, &p);
  p = at(shot, -1, 0);
  a = d3s_voice_play(e, &p);
  d3s_engine_update(e, 1.0f / 60);
  for (i = 0; i < 30 && d3s_voice_is_playing(e, a); i++) d3s_engine_render(e, buf, STEP);
  for (i = 0; i < 10; i++) d3s_engine_render(e, buf, STEP);
  CHECK(d3s_voice_play(e, &p), "место есть");
  run(e, 5, NULL);
  CHECK(d3s_voice_is_playing(e, ambient), "живой звук не вытеснен отзвучавшим");
  d3s_sound_destroy(hum);
  d3s_sound_destroy(shot);
  d3s_engine_destroy(e);
}

/* За паузу слушатель подошёл: звук продолжается с того же тона, а не съезжает к нему. */
static void test_resume(void) {
  d3s_engine *e = make(2, 2);
  d3s_sound *s = tone_at(1000, 48000, FS, 1);
  d3s_voice_params p = at(s, -20, 1);
  static float buf[STEP * 2];
  d3s_voice id = d3s_voice_play(e, &p);
  int f, i, crossings = 0;
  run(e, 20, NULL);
  d3s_voice_set_paused(e, id, 1);
  for (f = 0; f < 120; f++) { d3s_engine_set_listener(e, v3(0, 0, -f / 12.0), AHEAD, UP); run(e, 1, NULL); }
  d3s_voice_set_paused(e, id, 0);
  run(e, 1, NULL);
  for (f = 0; f < 6; f++) {
    d3s_engine_update(e, 1.0f / 60);
    d3s_engine_render(e, buf, STEP);
    for (i = 1; i < STEP; i++) crossings += buf[2 * i] > 0 && buf[2 * i - 2] <= 0;
  }
  CHECK(abs(crossings - 100) <= 2, "после паузы 1000 Гц слышны как %d", crossings * 10);
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

/* Хвост зала не ждёт, пока вернётся звуковое устройство: он тот же, что у движка, который звучал. */
static void test_tail_while_dry(void) {
  int mode, k, i;
  for (mode = D3S_REVERB_FDN; mode <= D3S_REVERB_CONVOLUTION; mode++) {
    double wet = 0, late[2];
    for (k = 0; k < 2; k++) {
      d3s_config c = d3s_config_default();
      d3s_engine *e = NULL;
      d3s_scene *s = d3s_scene_create();
      d3s_room r = {20, 30, 10, D3S_MAT_CONCRETE, D3S_MAT_CONCRETE, D3S_MAT_CONCRETE};
      d3s_sound *x = tone_at(500, 24000, FS, 1);
      d3s_voice_params p = at(x, -2, 0);
      static float buf[STEP * 2];
      c.worker_threads = 0; c.sim_budget_ms = 0; c.sim_rays = 64; c.max_voices = 4;
      d3s_scene_set_room(s, &r);
      CHECK(d3s_engine_create(&c, &e) == D3S_OK, "движок");
      d3s_engine_set_scene(e, s);
      d3s_engine_set_reverb(e, (d3s_reverb_mode)mode);
      p.position.y = 1.5f;
      d3s_engine_set_listener(e, v3(0, 1.5, 0), AHEAD, UP);
      d3s_voice_play(e, &p);
      wet = run(e, 40, NULL);
      for (i = 0; i < 45; i++) { d3s_engine_update(e, 1.0f / 60); d3s_engine_render(e, k ? NULL : buf, STEP); }
      late[k] = run(e, 20, NULL);
      d3s_sound_destroy(x);
      d3s_scene_destroy(s);
      d3s_engine_destroy(e);
    }
    CHECK(wet > 1 && late[0] > 0 && late[0] < 0.5 * wet && fabs(db(late[1], late[0])) < 0.5, "режим %d: хвост через 0.75 с %.1f дБ, без устройства %.1f дБ", mode,
          db(late[0], wet), db(late[1], wet));
  }
}

typedef struct { double phase, step; int left, channels; } source;
static uint32_t pull(void *user, float *out, uint32_t frames) {
  source *s = (source *)user;
  uint32_t i;
  int c;
  for (i = 0; i < frames && s->left > 0; i++, s->left--) {
    for (c = 0; c < s->channels; c++) *out++ = (float)(0.25 * sin(s->phase));
    s->phase += s->step;
  }
  return i;
}

/* Высоту потока меняют на ходу: без щелчка. */
static void test_stream_bend(void) {
  static float buf[4 * STEP * 2];
  int flat;
  for (flat = 0; flat < 2; flat++) {
    d3s_engine *e = make(2, 2);
    d3s_voice_params q = at(NULL, -2, 0);
    d3s_voice id;
    source src;
    double calm;
    src.phase = 0; src.step = 2 * 3.14159265358979 * 500 / FS; src.left = FS; src.channels = 1 + flat;
    q.stream = pull; q.stream_user = &src; q.stream_channels = (uint32_t)src.channels; q.flat = flat;
    id = d3s_voice_play(e, &q);
    run(e, 6, NULL);
    run(e, 4, buf);
    calm = edge(buf, 4 * STEP);
    d3s_voice_set_pitch(e, id, 1.02f);
    run(e, 4, buf);
    CHECK(edge(buf, 4 * STEP) < 1.5 * calm, "щелчок при смене высоты: %.2g против %.2g", edge(buf, 4 * STEP), calm);
    d3s_engine_destroy(e);
  }
}

/* Поток другой частоты и высоты звучит как такой же звук из памяти. */
static void test_streams(void) {
  static const int rates[4] = {48000, 24000, 96000, 11025};
  static const float pitches[3] = {1, 0.7f, 1.6f};
  static float out[2][40 * STEP * 2];
  int r, p, flat, k, i;
  for (r = 0; r < 4; r++) for (p = 0; p < 3; p++) for (flat = 0; flat < 2; flat++) {
    double err = 0, power = 0;
    int ended[2] = {-1, -1};
    for (k = 0; k < 2; k++) {
      d3s_engine *e = make(4, 4);
      const int frames = rates[r] / 5;
      d3s_sound *s = tone_at(600, frames, rates[r], 1 + flat);
      d3s_voice_params q = at(s, -2, 0);
      source src;
      d3s_event ev;
      int f;
      src.phase = 0; src.step = 2 * 3.14159265358979 * 600 / rates[r]; src.left = frames; src.channels = 1 + flat;
      q.pitch = pitches[p];
      q.flat = flat;
      if (k) { q.sound = NULL; q.stream = pull; q.stream_user = &src; q.stream_rate = (uint32_t)rates[r]; q.stream_channels = (uint32_t)src.channels; }
      CHECK(d3s_voice_play(e, &q), "голос");
      for (f = 0; f < 40; f++) {
        run(e, 1, out[k] + f * STEP * 2);
        if (d3s_engine_poll_event(e, &ev)) ended[k] = f;
      }
      d3s_sound_destroy(s);
      d3s_engine_destroy(e);
    }
    for (i = 0; i < 40 * STEP * 2; i++) { err += pow(out[0][i] - out[1][i], 2); power += pow(out[0][i], 2); }
    CHECK(power > 10 && db(err, power) < -80, "поток %d Гц, высота %.1f: разница %.1f дБ", rates[r], pitches[p], db(err, power));
    CHECK(ended[0] > 0 && abs(ended[0] - ended[1]) <= 1, "поток %d Гц, высота %.1f: конец %d и %d", rates[r], pitches[p], ended[0], ended[1]);
  }
}

static void test_reach(void) {
  d3s_engine *e = make(4, 4);
  d3s_sound *s = tone_at(1000, FS, FS, 1);
  d3s_voice_params p = at(s, -7, 1);
  d3s_voice v;
  double near_one, edge, back;
  int k;
  /* предельная дальность: до 80% пути ничего не меняется, у края — тишина */
  v = d3s_voice_play(e, &p);
  run(e, 20, NULL);
  near_one = run(e, 6, NULL);
  d3s_voice_set_distances(e, v, 0, 10);
  run(e, 10, NULL);
  CHECK_NEAR(db(run(e, 6, NULL), near_one), 0, 0.01, 0, "в 7 м из 10");
  d3s_voice_set_distances(e, v, 0, 7.0f / 0.9f);        /* середина спада: 0.5 */
  run(e, 10, NULL);
  CHECK_NEAR(db(run(e, 6, NULL), near_one), -6.02, 0.05, 0, "середина спада");
  d3s_voice_set_distances(e, v, 0, 7);
  run(e, 10, NULL);
  edge = run(e, 6, NULL);
  CHECK(edge < 1e-9, "за пределом слышно: %g", edge);
  /* ближе min_distance громкость не растёт */
  d3s_voice_set_distances(e, v, 14, 0);
  run(e, 40, NULL);
  CHECK_NEAR(db(run(e, 6, NULL), near_one), -6.02, 0.3, 0, "min_distance вдвое дальше источника");
  d3s_voice_fade_out(e, v, 0);

  /* направленный источник спиной: низ его огибает, верх остаётся впереди */
  for (k = 0; k < 2; k++) {
    d3s_sound *x = tone_at(k ? 6000 : 125, FS, FS, 1);
    p = at(x, -7, 1);
    p.directivity = D3S_CARDIOID;
    p.forward = v3(0, 0, 1);
    v = d3s_voice_play(e, &p);
    run(e, 20, NULL);
    near_one = run(e, 6, NULL);
    d3s_voice_set_direction(e, v, v3(0, 0, -1));
    run(e, 20, NULL);
    back = db(near_one, run(e, 6, NULL));
    CHECK(k ? back > 9 : back > 0.5 && back < 4, "%d Гц спиной тише на %.1f дБ", k ? 6000 : 125, back);
    d3s_voice_fade_out(e, v, 0);
    run(e, 3, NULL);
    d3s_sound_destroy(x);
  }
  d3s_sound_destroy(s);
  d3s_engine_destroy(e);
}

/* Свой коллайдер прозрачен по группе, чужой — нет; источник в стене слышен. */
static void test_groups(void) {
  d3s_engine *e = make(4, 4);
  d3s_scene *s = d3s_scene_create();
  d3s_sound *x = tone_at(1000, FS, FS, 1);
  d3s_voice_params p = at(x, -5, 1);
  d3s_object o;
  d3s_voice own, other;
  d3s_voice_info a, b;
  memset(&o, 0, sizeof o);
  o.position = v3(0, 0, -4); o.size = v3(1, 1, 1); o.group = 5;
  d3s_scene_add_object(s, &o);
  d3s_engine_set_scene(e, s);
  p.group = 5; own = d3s_voice_play(e, &p);
  p.group = 6; other = d3s_voice_play(e, &p);
  run(e, 2, NULL);
  d3s_voice_get_info(e, own, &a);
  d3s_voice_get_info(e, other, &b);
  CHECK(a.occlusion_db == 0 && b.occlusion_db > 5, "своя группа %.1f дБ, чужая %.1f дБ", a.occlusion_db, b.occlusion_db);
  d3s_engine_set_listener_group(e, 5);
  run(e, 2, NULL);
  d3s_voice_get_info(e, other, &b);
  CHECK(b.occlusion_db == 0, "тело слушателя глушит на %.1f дБ", b.occlusion_db);
  d3s_sound_destroy(x);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
}

static int first_sound(const float *x, int n) {
  int i;
  for (i = 0; i < n; i++) if (fabsf(x[i * 2]) > 1e-3f) return i;
  return -1;
}

static void test_propagation(void) {
  static float out[60 * STEP * 2];
  d3s_sound *s = tone_at(1000, FS, FS, 1);
  int k;
  for (k = 0; k < 2; k++) {
    d3s_engine *e = make(4, 4);
    d3s_voice_params p = at(s, -34, 1);
    d3s_voice v;
    int f, i, crossings = 0;
    d3s_engine_set_propagation(e, k, 0);       /* без доплера, с задержкой и без */
    v = d3s_voice_play(e, &p);
    for (f = 0; f < 60; f++) { d3s_voice_set_position(e, v, v3(0, 0, -34 + f * 0.5)); run(e, 1, out + f * STEP * 2); }
    i = first_sound(out, FS);
    CHECK(k ? abs(i - 4800) < 60 : i >= 0 && i < 120, "задержка %s: звук на отсчёте %d", k ? "включена" : "выключена", i);
    for (i = 12000; i < 36000; i++) crossings += out[i * 2] < 0 && out[i * 2 + 2] >= 0;
    CHECK(abs(crossings - 500) <= 1, "без доплера тон ушёл: %d периодов вместо 500", crossings);
    d3s_engine_destroy(e);
  }
  d3s_sound_destroy(s);
}

/* ---------------- память ---------------- */

static struct { d3s_atomic_int blocks, bytes, calls, fail_at; d3s_atomic_int peak; } mem;

static void *count_alloc(size_t size, void *user) {
  size_t *p;
  int now;
  (void)user;
  if (d3s_add(&mem.calls, 1) == d3s_load(&mem.fail_at)) return NULL;
  p = (size_t *)malloc(size + 16);
  if (!p) return NULL;
  p[0] = size;
  d3s_add(&mem.blocks, 1);
  now = d3s_add(&mem.bytes, (int)size);
  if (now > d3s_load(&mem.peak)) d3s_store(&mem.peak, now);
  return (char *)p + 16;
}
static void count_free(void *q, void *user) {
  size_t *p;
  (void)user;
  if (!q) return;
  p = (size_t *)((char *)q - 16);
  d3s_add(&mem.blocks, -1);
  d3s_add(&mem.bytes, -(int)p[0]);
  free(p);
}

static d3s_scene *small_scene(void) {
  static const float tri[] = {-5, 0, 5, 5, 0, 5, 0, 0, -5, -5, 3, -3, 0, 0, -3, 5, 3, -3};
  d3s_scene *s = d3s_scene_create();
  d3s_mesh_desc m;
  d3s_object o;
  d3s_portal q;
  if (!s) return NULL;
  memset(&m, 0, sizeof m);
  memset(&o, 0, sizeof o);
  m.positions = tri; m.vertex_count = 6; m.triangle_count = 2;
  o.position = v3(1, 1, -1); o.size = v3(1, 1, 1);
  q.center = v3(0, 1, -3); q.half_width = v3(1, 0, 0); q.half_height = v3(0, 1, 0);
  d3s_scene_set_mesh(s, &m);
  d3s_scene_add_object(s, &o);
  d3s_scene_add_portal(s, &q);
  return s;
}

/* Короткая жизнь движка; при нехватке памяти любая часть может не получиться. */
static int short_life(void) {
  d3s_config c = d3s_config_default();
  d3s_engine *e = NULL;
  d3s_scene *s = small_scene();
  float x[32] = {1}, out[600 * 2];
  d3s_sound *snd = d3s_sound_create(x, 32, 1, FS);
  source src = {0, 0.1, 2000, 1};
  int f, good;
  c.worker_threads = 0; c.sim_rays = 32; c.sim_seconds = 0.2f; c.field_slots = 2; c.max_voices = 3; c.block_size = 128;
  good = d3s_engine_create(&c, &e) == D3S_OK;
  CHECK(good == (e != NULL), "ошибка без движка");
  if (e) {
    d3s_voice_params p = d3s_voice_params_default();
    if (s) d3s_engine_set_scene(e, s);
    p.position = v3(1, 1, -4);
    p.sound = snd;
    if (snd) d3s_voice_play(e, &p);
    p.sound = NULL; p.stream = pull; p.stream_user = &src; p.pitch = 1.1f;
    d3s_voice_play(e, &p);
    for (f = 0; f < 4; f++) {
      int i;
      d3s_engine_update(e, 0.3f);
      d3s_engine_render(e, out, 600);
      for (i = 0; i < 1200; i++) if (!isfinite(out[i])) { CHECK(0, "NaN при нехватке памяти"); break; }
    }
  }
  d3s_sound_destroy(snd);
  d3s_scene_destroy(s);
  d3s_engine_destroy(e);
  return d3s_load(&mem.calls);
}

static void test_memory(void) {
  int total, i;
  d3s_set_allocator(count_alloc, count_free, NULL);
  d3s_store(&mem.fail_at, -1);
  {
    d3s_config c = d3s_config_default();
    d3s_engine *e = NULL;
    d3s_scene *s = d3s_scene_create();
    d3s_room r = {40, 60, 12, D3S_MAT_CONCRETE, D3S_MAT_CONCRETE, D3S_MAT_CONCRETE};   /* худший случай: гулко */
    d3s_sound *x = tone_at(300, 4800, FS, 1);
    d3s_voice_params p;
    d3s_stats st;
    int f;
    c.max_voices = 64; c.worker_threads = 0; c.sim_rays = 64;
    CHECK(d3s_scene_set_room(s, &r) == D3S_OK && d3s_engine_create(&c, &e) == D3S_OK, "движок");
    d3s_engine_set_scene(e, s);
    for (i = 0; i < 64; i++) { p = at(x, (i * 53 % 17) * 3.4 - 28, 1); p.position.x = (float)(i * 37 % 13) * 3 - 18; p.position.y = 1.5f; d3s_voice_play(e, &p); }
    for (f = 0; f < 60; f++) run(e, 1, NULL);
    d3s_engine_get_stats(e, &st);
    CHECK(st.field_slots == c.field_slots, "занято полей %u из %u", st.field_slots, c.field_slots);
    printf("  память: 64 голоса, 8 полей — %.1f МБ, пик %.1f МБ\n", d3s_load(&mem.bytes) / 1048576.0, d3s_load(&mem.peak) / 1048576.0);
    CHECK(d3s_load(&mem.peak) < 48 << 20, "память %.1f МБ", d3s_load(&mem.peak) / 1048576.0);
    d3s_sound_destroy(x);
    d3s_scene_destroy(s);
    d3s_engine_destroy(e);
  }
  CHECK(d3s_load(&mem.blocks) == 0 && d3s_load(&mem.bytes) == 0, "утечка: %d блоков, %d байт", d3s_load(&mem.blocks), d3s_load(&mem.bytes));
  d3s_store(&mem.calls, 0);
  total = short_life();
  CHECK(total > 50, "выделений %d", total);
  for (i = 0; i <= total; i++) {
    d3s_store(&mem.calls, 0);
    d3s_store(&mem.fail_at, i);
    short_life();
    CHECK(d3s_load(&mem.blocks) == 0, "отказ в выделении %d: утечка %d блоков", i, d3s_load(&mem.blocks));
    if (d3s_load(&mem.blocks)) break;
  }
  printf("  отказ памяти проверен в %d местах\n", total);
  d3s_set_allocator(NULL, NULL, NULL);
}

int main(void) {
  test_events();
  test_burst();
  test_workers();
  test_fade();
  test_buses();
  test_sleeping();
  test_dry();
  test_streams();
  test_stream_bend();
  test_finished_place();
  test_resume();
  test_tail_while_dry();
  test_reach();
  test_groups();
  test_propagation();
  test_memory();
  return check_done("voices");
}

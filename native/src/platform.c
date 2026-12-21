#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif
#include "platform.h"
#include "d3sound/d3sound.h"
#include <stdlib.h>
#include <string.h>

static void *default_alloc(size_t size, void *user) { (void)user; return malloc(size); }
static void default_free(void *p, void *user) { (void)user; free(p); }
static d3s_alloc_fn alloc_fn = default_alloc;
static d3s_free_fn free_fn = default_free;
static void *alloc_user;

void d3s_set_allocator(d3s_alloc_fn alloc, d3s_free_fn release, void *user) {
  const int own = alloc && release;
  alloc_fn = own ? alloc : default_alloc;
  free_fn = own ? release : default_free;
  alloc_user = own ? user : NULL;
}

void *d3s_alloc(size_t size) { return alloc_fn(size, alloc_user); }
void d3s_free(void *p) { if (p) free_fn(p, alloc_user); }

void *d3s_calloc(size_t count, size_t size) {
  void *p;
  if (size && count > SIZE_MAX / size) return NULL;
  p = d3s_alloc(count * size);
  if (p) memset(p, 0, count * size);
  return p;
}

void *d3s_grow(void *p, size_t old_size, size_t size) {
  void *n = d3s_alloc(size);
  if (!n) return NULL;
  if (p) memcpy(n, p, old_size < size ? old_size : size);
  d3s_free(p);
  return n;
}

#if defined(_WIN32)

static DWORD WINAPI thread_main(LPVOID p) {
  d3s_thread *t = (d3s_thread *)p;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  t->fn(t->arg);
  return 0;
}

int d3s_thread_start(d3s_thread *t, d3s_thread_fn fn, void *arg) {
  t->fn = fn;
  t->arg = arg;
  t->h = CreateThread(NULL, 0, thread_main, t, 0, NULL);
  return t->h ? 0 : -1;
}

void d3s_thread_join(d3s_thread *t) {
  WaitForSingleObject(t->h, INFINITE);
  CloseHandle(t->h);
}

int d3s_mutex_init(d3s_mutex *m) { InitializeCriticalSection(m); return 0; }
void d3s_mutex_destroy(d3s_mutex *m) { DeleteCriticalSection(m); }
void d3s_mutex_lock(d3s_mutex *m) { EnterCriticalSection(m); }
void d3s_mutex_unlock(d3s_mutex *m) { LeaveCriticalSection(m); }
int d3s_cond_init(d3s_cond *c) { InitializeConditionVariable(c); return 0; }
void d3s_cond_destroy(d3s_cond *c) { (void)c; }
void d3s_cond_wait(d3s_cond *c, d3s_mutex *m) { SleepConditionVariableCS(c, m, INFINITE); }
void d3s_cond_signal(d3s_cond *c) { WakeConditionVariable(c); }
void d3s_cond_broadcast(d3s_cond *c) { WakeAllConditionVariable(c); }

double d3s_now_ms(void) {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

void d3s_sleep_ms(int ms) { Sleep((DWORD)ms); }

#else

#include <time.h>
#if defined(__linux__)
#  include <sys/resource.h>
#  include <sys/syscall.h>
#  include <unistd.h>
#endif

static void *thread_main(void *p) {
  d3s_thread *t = (d3s_thread *)p;
#if defined(__linux__)
  /* в Linux nice действует на отдельный поток */
  (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 5);
#endif
  t->fn(t->arg);
  return NULL;
}

int d3s_thread_start(d3s_thread *t, d3s_thread_fn fn, void *arg) {
  t->fn = fn;
  t->arg = arg;
  return pthread_create(&t->h, NULL, thread_main, t);
}

void d3s_thread_join(d3s_thread *t) { pthread_join(t->h, NULL); }
int d3s_mutex_init(d3s_mutex *m) { return pthread_mutex_init(m, NULL); }
void d3s_mutex_destroy(d3s_mutex *m) { pthread_mutex_destroy(m); }
void d3s_mutex_lock(d3s_mutex *m) { pthread_mutex_lock(m); }
void d3s_mutex_unlock(d3s_mutex *m) { pthread_mutex_unlock(m); }
int d3s_cond_init(d3s_cond *c) { return pthread_cond_init(c, NULL); }
void d3s_cond_destroy(d3s_cond *c) { pthread_cond_destroy(c); }
void d3s_cond_wait(d3s_cond *c, d3s_mutex *m) { pthread_cond_wait(c, m); }
void d3s_cond_signal(d3s_cond *c) { pthread_cond_signal(c); }
void d3s_cond_broadcast(d3s_cond *c) { pthread_cond_broadcast(c); }

double d3s_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

void d3s_sleep_ms(int ms) {
  struct timespec t;
  t.tv_sec = ms / 1000;
  t.tv_nsec = (long)(ms % 1000) * 1000000;
  nanosleep(&t, NULL);
}

#endif

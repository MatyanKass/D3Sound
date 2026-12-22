/* Атомики, потоки и время: тонкая прослойка над GCC/Clang, MSVC, pthread и Win32. */
#ifndef D3S_PLATFORM_H
#define D3S_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  undef near                     /* макросы времён 16 бит мешают обычным именам */
#  undef far
#  undef small
#else
#  include <pthread.h>
#endif

#if defined(__SSE__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 1)
#  include <xmmintrin.h>
#  define D3S_HAS_SSE 1
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#  define D3S_RESTRICT __restrict
#else
#  define D3S_RESTRICT __restrict__
#endif

/* ---------------- память ---------------- */

/* Через распределитель из d3s_set_allocator; по умолчанию malloc и free. */
void *d3s_alloc(size_t size);
void *d3s_calloc(size_t count, size_t size);
void *d3s_grow(void *p, size_t old_size, size_t size);   /* p остаётся целым при неудаче */
void d3s_free(void *p);

/* ---------------- атомики: int32 и указатели ---------------- */

typedef struct { volatile int32_t v; } d3s_atomic_int;
typedef struct { void *volatile p; } d3s_atomic_ptr;

#if defined(__GNUC__) || defined(__clang__)

static inline int32_t d3s_load(const d3s_atomic_int *a) { return __atomic_load_n(&a->v, __ATOMIC_ACQUIRE); }
static inline void d3s_store(d3s_atomic_int *a, int32_t x) { __atomic_store_n(&a->v, x, __ATOMIC_RELEASE); }
static inline int32_t d3s_swap(d3s_atomic_int *a, int32_t x) { return __atomic_exchange_n(&a->v, x, __ATOMIC_ACQ_REL); }
static inline int32_t d3s_add(d3s_atomic_int *a, int32_t x) { return __atomic_add_fetch(&a->v, x, __ATOMIC_ACQ_REL); }
static inline void *d3s_swap_ptr(d3s_atomic_ptr *a, void *x) { return __atomic_exchange_n(&a->p, x, __ATOMIC_ACQ_REL); }
static inline void *d3s_load_ptr(const d3s_atomic_ptr *a) { return __atomic_load_n(&a->p, __ATOMIC_ACQUIRE); }

#else /* MSVC: Interlocked* — полный барьер на всех архитектурах */

static inline int32_t d3s_load(const d3s_atomic_int *a) { return (int32_t)InterlockedCompareExchange((volatile LONG *)&a->v, 0, 0); }
static inline int32_t d3s_swap(d3s_atomic_int *a, int32_t x) { return (int32_t)InterlockedExchange((volatile LONG *)&a->v, (LONG)x); }
static inline void d3s_store(d3s_atomic_int *a, int32_t x) { (void)d3s_swap(a, x); }
static inline int32_t d3s_add(d3s_atomic_int *a, int32_t x) { return (int32_t)InterlockedExchangeAdd((volatile LONG *)&a->v, (LONG)x) + x; }
static inline void *d3s_swap_ptr(d3s_atomic_ptr *a, void *x) { return InterlockedExchangePointer((PVOID volatile *)&a->p, x); }
static inline void *d3s_load_ptr(const d3s_atomic_ptr *a) { return InterlockedCompareExchangePointer((PVOID volatile *)&a->p, NULL, NULL); }

#endif

/* ---------------- потоки ---------------- */

typedef void (*d3s_thread_fn)(void *arg);

#if defined(_WIN32)
typedef struct { HANDLE h; d3s_thread_fn fn; void *arg; } d3s_thread;
typedef CRITICAL_SECTION d3s_mutex;
typedef CONDITION_VARIABLE d3s_cond;
#else
typedef struct { pthread_t h; d3s_thread_fn fn; void *arg; } d3s_thread;
typedef pthread_mutex_t d3s_mutex;
typedef pthread_cond_t d3s_cond;
#endif

/* Поток с пониженным приоритетом; t должен жить до join. 0 — успех. */
int d3s_thread_start(d3s_thread *t, d3s_thread_fn fn, void *arg);
void d3s_thread_join(d3s_thread *t);
int d3s_mutex_init(d3s_mutex *m);
void d3s_mutex_destroy(d3s_mutex *m);
void d3s_mutex_lock(d3s_mutex *m);
void d3s_mutex_unlock(d3s_mutex *m);
int d3s_cond_init(d3s_cond *c);
void d3s_cond_destroy(d3s_cond *c);
void d3s_cond_wait(d3s_cond *c, d3s_mutex *m);
void d3s_cond_signal(d3s_cond *c);
void d3s_cond_broadcast(d3s_cond *c);

double d3s_now_ms(void);
void d3s_sleep_ms(int ms);

/* ---------------- денормалы ---------------- */

/* Сброс денормалов в ноль: иначе затухающие хвосты тормозят в десятки раз. */
static inline uint32_t d3s_ftz_enter(void) {
#if defined(D3S_HAS_SSE)
  uint32_t old = _mm_getcsr();
  _mm_setcsr(old | 0x8040u);
  return old;
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
  uint64_t old;
  __asm__ __volatile__("mrs %0, fpcr" : "=r"(old));
  __asm__ __volatile__("msr fpcr, %0" : : "r"(old | (1ull << 24)));
  return (uint32_t)old;
#else
  return 0;
#endif
}

static inline void d3s_ftz_leave(uint32_t old) {
#if defined(D3S_HAS_SSE)
  _mm_setcsr(old);
#elif defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
  __asm__ __volatile__("msr fpcr, %0" : : "r"((uint64_t)old));
#else
  (void)old;
#endif
}

#endif

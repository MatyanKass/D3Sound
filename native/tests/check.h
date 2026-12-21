/* Минимальный тестовый каркас. */
#ifndef D3S_CHECK_H
#define D3S_CHECK_H
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static int check_count, check_failed;

#define CHECK(cond, ...) do { \
    check_count++; \
    if (!(cond)) { \
      check_failed++; \
      if (check_failed <= 40) { printf("ПРОВАЛ %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
    } \
  } while (0)

/* Допуск: абсолютный плюс относительный. */
#define CHECK_NEAR(a, b, abs_tol, rel_tol, ...) \
  CHECK(fabs((double)(a) - (double)(b)) <= (abs_tol) + (rel_tol) * fabs((double)(b)), __VA_ARGS__)

static int check_done(const char *name) {
  printf("%s: %d проверок, провалов %d\n", name, check_count, check_failed);
  return check_failed ? 1 : 0;
}
#endif

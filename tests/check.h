/* Tiny test helper. */
#ifndef TEST_CHECK_H
#define TEST_CHECK_H
#include <stdio.h>
#include <stdlib.h>
static int g_checks = 0;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define DONE(name) do { printf("ok %s (%d checks)\n", name, g_checks); return 0; } while (0)
/* Waits up to ms for a condition that another thread brings about. */
#define WAIT_FOR(c, ms) do { int t_ = 0; while (!(c) && t_ < (ms)) { usleep(2000); t_ += 2; } CHECK(c); } while (0)
#endif

/* Minimal C runtime shims for OpenH264 compiled with -fno-exceptions -fno-rtti.
 * Eliminates libc++ static constructors that crash on EntryNav1 glibc 2.15!
 */
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>

void *_Znwj(unsigned int n) { return malloc(n ? n : 1); }           /* operator new(size_t) */
void *_Znaj(unsigned int n) { return malloc(n ? n : 1); }           /* operator new[](size_t) */
void _ZdlPv(void *p) { free(p); }                                   /* operator delete(void*) */
void _ZdaPv(void *p) { free(p); }                                   /* operator delete[](void*) */
void _ZdlPvj(void *p, unsigned int n) { (void)n; free(p); }         /* sized delete */
void _ZdaPvj(void *p, unsigned int n) { (void)n; free(p); }         /* sized delete[] */
void __cxa_pure_virtual(void) { fprintf(stderr, "pure virtual call\n"); abort(); }
int __cxa_atexit(void (*f)(void *), void *a, void *d) { (void)f;(void)a;(void)d; return 0; }
int __cxa_guard_acquire(uint64_t *g) { return (*(volatile unsigned char *)g) == 0; }
void __cxa_guard_release(uint64_t *g) { *(volatile unsigned char *)g = 1; }
void __cxa_guard_abort(uint64_t *g) { (void)g; }
void *__dso_handle = 0;

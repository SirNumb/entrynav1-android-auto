/* Fake libilmClient.so, libEGL.so and libGLESv2.so in one. FAKE_GFX=nosurface | noegl
 * With FAKE_GFX_LOG=<file> it writes down each picture (its first brightness value), "show" and "hide". */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int vis, made, shows, uncommitted, y0 = -1, shown_y = -1;
static int64_t layer = -1;
#define G(v) __atomic_load_n(&(v), __ATOMIC_SEQ_CST)
#define S(v, x) __atomic_store_n(&(v), (x), __ATOMIC_SEQ_CST)
static int swap_ms;
void fake_swap_ms(int n) { S(swap_ms, n); }
int fake_visible(void) { return G(vis) && !G(uncommitted); }
int fake_surfaces(void) { return G(made); }
int fake_shows(void) { return G(shows); }
int fake_picture(void) { return G(shown_y); }
int fake_layer(void) { return (int)layer; }
static int mode(const char *m) { const char *e = getenv("FAKE_GFX"); return e && !strcmp(e, m); }
static void note(const char *what, int n) {
    const char *p = getenv("FAKE_GFX_LOG");
    FILE *f = p ? fopen(p, "a") : NULL;
    if (f) { fprintf(f, "%s %d\n", what, n); fclose(f); }
}
int ilm_init(void) { return 0; }
int ilm_destroy(void) { return 0; }
int ilm_commitChanges(void) { S(uncommitted, 0); return 0; }
int ilm_surfaceCreate(uint32_t n, uint32_t w, uint32_t h, uint32_t f, uint32_t *id) { (void)n; (void)f; (void)id; if (mode("nosurface") || w != 800 || h != 480) return 1; S(vis, 0); __atomic_add_fetch(&made, 1, __ATOMIC_SEQ_CST); return 0; }
int ilm_surfaceRemove(uint32_t id) { (void)id; S(vis, 0); __atomic_sub_fetch(&made, 1, __ATOMIC_SEQ_CST); return 0; }
int ilm_surfaceSetVisibility(uint32_t id, uint8_t v) { if (id != 0xAA01) abort(); if (v && !G(vis)) __atomic_add_fetch(&shows, 1, __ATOMIC_SEQ_CST); if (v != G(vis)) note(v ? "show" : "hide", 0);
    S(vis, v); S(uncommitted, 1); return 0; }
int ilm_getLayerIDs(int *n, uint32_t **ids) { *n = 2; *ids = calloc(2, 4); (*ids)[0] = 7; return 0; }
int ilm_layerAddSurface(uint32_t l, uint32_t s) { (void)s; layer = l; return 0; }
void *eglGetDisplay(void *d) { (void)d; return (void *)1; }
int eglInitialize(void *d, int *a, int *b) { (void)d; *a = 1; *b = 4; return 1; }
int eglBindAPI(unsigned a) { (void)a; return 1; }
int eglChooseConfig(void *d, const int *a, void **c, int n, int *got) { (void)d; (void)a; (void)n; *c = (void *)2; *got = 1; return 1; }
void *eglCreateWindowSurface(void *d, void *c, void *w, const int *a) { (void)d; (void)c; (void)w; (void)a; return mode("noegl") ? NULL : (void *)3; }
void *eglCreateContext(void *d, void *c, void *x, const int *a) { (void)d; (void)c; (void)x; (void)a; return (void *)4; }
int eglMakeCurrent(void *d, void *s, void *r, void *c) { (void)d; (void)s; (void)r; (void)c; return 1; }
int eglSwapBuffers(void *d, void *s) { (void)d; (void)s; usleep((unsigned)G(swap_ms) * 1000); S(shown_y, y0); note("picture", y0); return 1; }
int eglDestroySurface(void *d, void *s) { (void)d; (void)s; return 1; }
int eglDestroyContext(void *d, void *c) { (void)d; (void)c; return 1; }
static int unit;
static void tex(const void *p) { if (unit == 0 && p) y0 = *(const uint8_t *)p; }
void glViewport(int a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; }
void glActiveTexture(unsigned t) { unit = (int)t - 0x84C0; }
void glBindTexture(unsigned a, unsigned b) { (void)a; (void)b; }
void glPixelStorei(unsigned a, int b) { (void)a; (void)b; }
void glTexImage2D(unsigned t, int l, int i, int w, int h, int b, unsigned f, unsigned ty, const void *p) { (void)t; (void)l; (void)i; (void)w; (void)h; (void)b; (void)f; (void)ty; tex(p); }
void glTexSubImage2D(unsigned t, int l, int x, int y, int w, int h, unsigned f, unsigned ty, const void *p) { (void)t; (void)l; (void)x; (void)y; (void)w; (void)h; (void)f; (void)ty; tex(p); }
void glUniform1f(int a, float b) { (void)a; (void)b; }
void glUniform1i(int a, int b) { (void)a; (void)b; }
void glDrawArrays(unsigned a, int b, int c) { (void)a; (void)b; (void)c; }
void glGenTextures(int n, unsigned *t) { for (int i = 0; i < n; i++) t[i] = (unsigned)i + 1; }
void glTexParameteri(unsigned a, unsigned b, int c) { (void)a; (void)b; (void)c; }
unsigned glCreateShader(unsigned t) { return t; }
void glShaderSource(unsigned s, int n, const char *const *t, const int *l) { (void)s; (void)n; (void)t; (void)l; }
void glCompileShader(unsigned s) { (void)s; }
unsigned glCreateProgram(void) { return 1; }
void glAttachShader(unsigned p, unsigned s) { (void)p; (void)s; }
void glLinkProgram(unsigned p) { (void)p; }
void glUseProgram(unsigned p) { (void)p; }
int glGetAttribLocation(unsigned p, const char *n) { (void)p; (void)n; return 0; }
int glGetUniformLocation(unsigned p, const char *n) { (void)p; (void)n; return 0; }
void glGenBuffers(int n, unsigned *b) { (void)n; *b = 1; }
void glBindBuffer(unsigned a, unsigned b) { (void)a; (void)b; }
void glBufferData(unsigned a, intptr_t n, const void *p, unsigned u) { (void)a; (void)n; (void)p; (void)u; }
void glEnableVertexAttribArray(unsigned a) { (void)a; }
void glVertexAttribPointer(unsigned a, int n, unsigned t, unsigned char z, int s, const void *p) { (void)a; (void)n; (void)t; (void)z; (void)s; (void)p; }

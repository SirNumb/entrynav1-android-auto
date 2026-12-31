/* The hardware decoder wrapper against a strict fake component. */
#include "check.h"
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
typedef struct en1_h264_dec en1_h264_dec_t;
en1_h264_dec_t *en1_h264_create(void);
void en1_h264_destroy(en1_h264_dec_t *h);
int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *nal, size_t len, const uint8_t **y, const uint8_t **u,
                    const uint8_t **v, int *w, int *ht, int *sy, int *suv);
static const uint8_t *y, *u, *v;
static int w, h, sy, suv;
static int send(en1_h264_dec_t *d, int type, int val) {
    uint8_t n[64] = { 0, 0, 0, 1, (uint8_t)type, (uint8_t)val };
    return en1_h264_decode(d, n, sizeof(n), &y, &u, &v, &w, &h, &sy, &suv);
}
static int run(int pics) {
    en1_h264_dec_t *d = en1_h264_create();
    CHECK(d);
    int got = 0;
    CHECK(send(d, 0x67, 0) == 0); /* the size changes: port closed and opened */
    for (int i = 0; i < pics; i++) {
        if (!send(d, i ? 0x41 : 0x65, i & 0xFF)) continue;
        got++;
        CHECK(w == 640 && h == 360 && sy == 672 && suv == 336);
        CHECK(y[0] == y[sy * h - 1] && y[0] == u[0] && u[suv * h / 2 - 1] == v[0] && v[suv * h / 2 - 1] == y[0]);
        if (i == pics / 2) CHECK(send(d, 0x67, 0) == 0); /* and once more in the middle */
    }
    static uint8_t big[300000];
    CHECK(en1_h264_decode(d, big, sizeof(big), &y, &u, &v, &w, &h, &sy, &suv) == 0);
    CHECK(send(d, 0x41, 9)); /* still alive afterwards */
    en1_h264_destroy(d);
    return got;
}
int main(void) {
    void *l = dlopen("libnvomx.so", RTLD_NOW);
    CHECK(l);
    int (*errors)(void) = (int (*)(void))dlsym(l, "fake_omx_errors");
    setenv("FAKE_OMX", "noinit", 1);
    CHECK(!en1_h264_create());
    setenv("FAKE_OMX", "nohandle", 1);
    CHECK(!en1_h264_create());
    unsetenv("FAKE_OMX");
    int got = run(300);
    printf("  %d of 300 pictures\n", got);
    CHECK(got > 280);
    setenv("FAKE_OMX", "odd", 1);
    CHECK(run(100) > 85);
    CHECK(errors() == 0);
    en1_h264_destroy(NULL);
    DONE("hardware decoder wrapper");
}

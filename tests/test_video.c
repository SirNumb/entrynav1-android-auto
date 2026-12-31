/* Who has the screen, key frames after a gap, and a decoder that hangs. */
#include "aap_video.h"
#include "check.h"
#include <dlfcn.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
void aap_video_global_allow(int on);
void aap_video_global_hold(int on);
int aap_video_global_lost_picture(void);

/* Fake decoder: a picture whose brightness is byte 5 of the packet. */
typedef struct en1_h264_dec { int n; } en1_h264_dec_t;
static int hang, no_decoder, configs;
static uint8_t pic[800 * 480];
en1_h264_dec_t *en1_h264_create(void) { return no_decoder ? NULL : calloc(1, sizeof(en1_h264_dec_t)); }
void en1_h264_destroy(en1_h264_dec_t *h) { free(h); }
int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *n, size_t len, const uint8_t **y, const uint8_t **u,
                    const uint8_t **v, int *w, int *ht, int *sy, int *suv) {
    (void)h;
    while (__atomic_load_n(&hang, __ATOMIC_SEQ_CST)) usleep(1000);
    int t = n[4] & 0x1F;
    if (t == 7) __atomic_add_fetch(&configs, 1, __ATOMIC_SEQ_CST);
    if (len < 6 || (t != 1 && t != 5)) return 0;
    memset(pic, n[5], sizeof(pic));
    *y = *u = *v = pic; *w = 800; *ht = 480; *sy = 800; *suv = 400;
    return 1;
}

static int (*visible)(void), (*surfaces)(void), (*shows)(void), (*picture)(void), (*layer)(void);
static int64_t ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
static void nal(aap_video_sink_t *s, int type, int val) {
    uint8_t n[32] = { 0, 0, 0, 1, (uint8_t)type, (uint8_t)val, 1, 1 };
    CHECK(aap_video_sink_decode(s, n, sizeof(n)));
}
#define SPS 0x67
#define KEY 0x65
#define PIC 0x41
static void *toggler(void *a) {
    for (int i = 0; i < 400; i++) { aap_video_global_allow(0); CHECK(!visible()); aap_video_global_allow(1); usleep(300); }
    return a;
}

int main(void) {
    void *l = dlopen("libilmClient.so", RTLD_NOW);
    CHECK(l);
    visible = (int (*)(void))dlsym(l, "fake_visible"); surfaces = (int (*)(void))dlsym(l, "fake_surfaces");
    shows = (int (*)(void))dlsym(l, "fake_shows"); picture = (int (*)(void))dlsym(l, "fake_picture");
    layer = (int (*)(void))dlsym(l, "fake_layer");

    aap_video_global_allow(0); /* before there is anything */
    aap_video_global_allow(1);
    aap_video_sink_t *s = aap_video_sink_create();
    CHECK(aap_video_sink_open(s) && !aap_video_sink_failed(s) && surfaces() == 1 && layer() == -1);
    CHECK(!visible()); /* nothing drawn yet */
    nal(s, SPS, 0);
    nal(s, KEY, 10);
    WAIT_FOR(visible() && picture() == 10, 1000);

    /* The car takes the screen while the decoder hangs. */
    __atomic_store_n(&hang, 1, __ATOMIC_SEQ_CST);
    nal(s, PIC, 11);
    usleep(20000);
    int64_t t0 = ms();
    aap_video_global_allow(0);
    CHECK(!visible() && ms() - t0 < 50);
    __atomic_store_n(&hang, 0, __ATOMIC_SEQ_CST);
    usleep(50000);
    CHECK(!visible());
    aap_video_sink_set_visible(s, true); /* the phone cannot take it back */
    nal(s, KEY, 12);
    usleep(50000);
    CHECK(!visible());

    /* Decoder settings that come while hidden are not lost. */
    int c0 = __atomic_load_n(&configs, __ATOMIC_SEQ_CST);
    nal(s, SPS, 0);
    WAIT_FOR(__atomic_load_n(&configs, __ATOMIC_SEQ_CST) == c0 + 1, 1000);
    CHECK(!visible());

    /* Back: only from the next key frame on. */
    aap_video_global_allow(1);
    nal(s, PIC, 13);
    usleep(50000);
    CHECK(!visible());
    nal(s, KEY, 14);
    WAIT_FOR(visible() && picture() == 14, 1000);
    nal(s, PIC, 15);
    WAIT_FOR(picture() == 15, 1000);

    /* The car takes the screen while a picture is being drawn that would have been the first one. */
    void (*swap_ms)(int) = (void (*)(int))dlsym(l, "fake_swap_ms");
    aap_video_global_allow(0);
    aap_video_global_allow(1);
    swap_ms(100);
    nal(s, KEY, 30);
    usleep(40000);
    aap_video_global_allow(0);
    usleep(150000);
    CHECK(picture() == 30 && !visible());
    swap_ms(0);
    aap_video_global_allow(1);
    nal(s, KEY, 31);
    WAIT_FOR(visible() && picture() == 31, 1000);

    /* No key frame at all: after 3 s take what there is. */
    aap_video_global_allow(0);
    nal(s, PIC, 16);
    aap_video_global_allow(1);
    t0 = ms();
    while (!visible() && ms() - t0 < 5000) { nal(s, PIC, 17); usleep(20000); }
    CHECK(visible() && ms() - t0 > 2800);

    /* The phone gives the screen up, and a short focus change of ours is not seen. */
    aap_video_sink_set_visible(s, false);
    CHECK(!visible());
    aap_video_sink_set_visible(s, true);
    nal(s, KEY, 18);
    WAIT_FOR(visible(), 1000);
    aap_video_global_hold(1);
    aap_video_sink_set_visible(s, false);
    CHECK(visible());
    aap_video_sink_set_visible(s, true);
    aap_video_global_hold(0);

    /* A decoder that hangs for long: the caller goes on, and a key frame is asked for. */
    CHECK(!aap_video_global_lost_picture());
    __atomic_store_n(&hang, 1, __ATOMIC_SEQ_CST);
    t0 = ms();
    for (int i = 0; i < 60; i++) nal(s, PIC, 20);
    CHECK(ms() - t0 < 1000 && aap_video_global_lost_picture());
    __atomic_store_n(&hang, 0, __ATOMIC_SEQ_CST);
    usleep(100000);
    nal(s, KEY, 21);
    CHECK(!aap_video_global_lost_picture());
    WAIT_FOR(picture() == 21, 1000);

    /* Taking and giving the screen from another thread, pictures all the time. */
    pthread_t t;
    pthread_create(&t, NULL, toggler, NULL);
    for (int i = 0; i < 1500; i++) { nal(s, i % 5 ? PIC : KEY, i & 0xFF); usleep(100); }
    pthread_join(t, NULL);
    nal(s, KEY, 77);
    WAIT_FOR(visible() && picture() == 77, 1000);
    CHECK(shows() > 5);

    /* Broken packets. */
    uint8_t junk[5] = { 0, 0, 1 };
    for (size_t n = 0; n <= sizeof(junk); n++) aap_video_sink_decode(s, junk, n);
    aap_video_sink_decode(s, NULL, 5);

    aap_video_sink_close(s);
    CHECK(!visible() && surfaces() == 0);
    aap_video_sink_destroy(s);
    aap_video_global_allow(0);
    aap_video_global_allow(1);

    /* A second session, on a given layer. */
    setenv("EN1_ILM_LAYER", "7", 1);
    s = aap_video_sink_create();
    CHECK(aap_video_sink_open(s) && layer() == 7);
    nal(s, KEY, 1);
    WAIT_FOR(visible(), 1000);
    aap_video_sink_destroy(s);
    CHECK(!visible() && surfaces() == 0);

    /* No decoder, no surface, no EGL: reported, not hidden, and nothing is left behind. */
    for (int k = 0; k < 3; k++) {
        no_decoder = k == 0;
        setenv("FAKE_GFX", k == 1 ? "nosurface" : k == 2 ? "noegl" : "", 1);
        s = aap_video_sink_create();
        CHECK(!aap_video_sink_open(s) && aap_video_sink_failed(s) && surfaces() == 0);
        nal(s, KEY, 1);
        aap_video_sink_destroy(s);
    }
    DONE("picture");
}

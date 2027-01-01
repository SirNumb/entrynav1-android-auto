/* Fake libasound.so.2. Files in the current folder: asound.names = devices that can be opened,
 * asound.pcm = what was played, asound.empty = one letter for each time the device ran empty.
 * As after the real snd_pcm_set_params(), playing starts with a full buffer, and capture with snd_pcm_start(). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define BUF 1920 /* 40 ms */
typedef struct { int capture, rate, ch, fail_once; double t0; long done; FILE *f; int started; char wait[BUF * 4]; } pcm_t;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
int snd_pcm_open(void **p, const char *name, int stream, int mode) {
    char line[64], want[64];
    int ok = 0;
    (void)mode;
    FILE *f = fopen("asound.names", "r");
    snprintf(want, sizeof(want), "%s\n", name);
    while (f && fgets(line, sizeof(line), f)) if (!strcmp(line, want)) ok = 1;
    if (f) fclose(f);
    f = fopen("asound.tried", "a");
    if (f) { fprintf(f, "%s\n", name); fclose(f); }
    if (!ok) return -ENOENT;
    pcm_t *h = calloc(1, sizeof(*h));
    h->capture = stream;
    if (!stream) h->f = fopen("asound.pcm", "ab");
    *p = h;
    return 0;
}
int snd_pcm_set_params(void *p, int fmt, int acc, unsigned ch, unsigned rate, int soft, unsigned lat) {
    pcm_t *h = p;
    (void)soft; (void)lat;
    h->rate = (int)rate; h->ch = (int)ch;
    return fmt == 2 && acc == 3 ? 0 : -EINVAL;
}
/* Frames the device could take or give now. */
static long room(pcm_t *h) {
    if (!h->started) return h->capture ? 0 : BUF - h->done;
    long clock = (long)((now() - h->t0) * h->rate);
    return h->capture ? clock - h->done : BUF - (h->done - clock);
}
long snd_pcm_writei(void *p, const void *b, unsigned long n) {
    pcm_t *h = p;
    long r = room(h);
    if (r > BUF) {
        FILE *f = fopen("asound.empty", "a");
        if (f) { fputc('x', f); fclose(f); }
        h->done = h->started = 0;
        return -EPIPE;
    }
    if (r <= 0) return -EAGAIN;
    if (r > 333) r = 333;                                /* short writes are normal */
    if ((unsigned long)r > n) r = (long)n;
    if (h->started) fwrite(b, 4, (size_t)r, h->f);
    else memcpy(h->wait + h->done * 4, b, (size_t)r * 4);
    h->done += r;
    if (!h->started && h->done >= BUF) { h->started = 1; h->t0 = now(); fwrite(h->wait, 4, BUF, h->f); }
    fflush(h->f);
    return r;
}
long snd_pcm_readi(void *p, void *b, unsigned long n) {
    pcm_t *h = p;
    long r = room(h);
    if (r <= 0) return -EAGAIN;
    if (r > 70) r = 70;
    if ((unsigned long)r > n) r = (long)n;
    int16_t *s = b;
    for (long i = 0; i < r; i++) s[i] = (int16_t)(h->done + i);
    h->done += r;
    return r;
}
int snd_pcm_start(void *p) { pcm_t *h = p; h->started = 1; h->t0 = now(); return 0; }
int snd_pcm_recover(void *p, int e, int s) { (void)p; (void)e; (void)s; return 0; }
int snd_pcm_wait(void *p, int ms) { (void)p; (void)ms; usleep(3000); return 1; }
int snd_pcm_close(void *p) { pcm_t *h = p; if (h->f) fclose(h->f); free(h); return 0; }

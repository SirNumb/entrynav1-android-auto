/* Sound through the fake ALSA library and through the QEMU port, and the microphone. */
#define _GNU_SOURCE
#include "aap_audio.h"
#include "aap_microphone.h"
#include "check.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int16_t pcm[48000 * 2 * 8];
static size_t load(void) {
    FILE *f = fopen("asound.pcm", "rb");
    if (!f) return 0;
    size_t n = fread(pcm, 4, sizeof(pcm) / 4, f);
    fclose(f);
    return n;
}
static void names(const char *t) { FILE *f = fopen("asound.names", "w"); fputs(t, f); fclose(f); unlink("asound.pcm"); unlink("asound.tried"); }
static int64_t ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

static int64_t next, late; /* play(): time of the next chunk, and the longest delay. Late chunks leave gaps. */
/* Cut, not deleted: the fake library keeps the file open. */
static void restart(void) { CHECK(truncate("asound.pcm", 0) == 0); next = ms(); late = 0; }
static long ran_empty(void) { struct stat st; return stat("asound.empty", &st) == 0 ? (long)st.st_size : 0; }
/* n chunks of a constant level, in real time. Odd address: the frames in the receive buffer are not aligned. */
static void play(aap_audio_sink_t *s, int rate, int ch, int level, int chunks, int pace) {
    static uint8_t raw[4097];
    int frames = rate / 50; /* 20 ms */
    for (int i = 0; i < frames * ch; i++) { int16_t v = (int16_t)level; memcpy(raw + 1 + i * 2, &v, 2); }
    for (int i = 0; i < chunks; i++) {
        CHECK(aap_audio_sink_write(s, raw + 1, (size_t)(frames * ch * 2)));
        if (pace) { /* by the clock, or the test would run slower than the music */
            next += 20;
            while (ms() < next) usleep(1000);
            if (ms() - next > late) late = ms() - next;
        }
    }
}
static size_t count(size_t n, int level) { size_t c = 0; for (size_t i = 0; i < n; i++) c += pcm[i * 2] == level && pcm[i * 2 + 1] == level; return c; }

static int mic_n, mic_bytes_ok = 1, mic_next = -1;
static void on_mic(aap_session_t *s, uint64_t ts, const uint8_t *d, size_t len) {
    int16_t v[160];
    (void)s;
    if (len != 320 || ts == 0) { mic_bytes_ok = 0; return; }
    memcpy(v, d, len);
    for (int i = 0; i < 160; i++) { if (mic_next >= 0 && v[i] != (int16_t)mic_next) mic_bytes_ok = 0; mic_next = (int16_t)(v[i] + 1); }
    __atomic_add_fetch(&mic_n, 1, __ATOMIC_SEQ_CST);
}

int main(int argc, char **argv) {
    if (argc > 1) { /* QEMU port: a FIFO that is read slowly */
        int left[2], fd = open("aud.fifo", O_RDWR | O_NONBLOCK);
        setenv("EN1_AUD_DEV", "aud.fifo", 1);
        fcntl(fd, F_SETPIPE_SZ, 4096);
        aap_audio_sink_t *m = aap_audio_sink_create("m", 48000, 2);
        CHECK(aap_audio_sink_open(m));
        int bad = 0, total = 0;
        for (int k = 0; k < 300; k++) {
            int16_t f[1000][2], got[333];
            for (int i = 0; i < 1000; i++) { f[i][0] = 111; f[i][1] = 222; }
            CHECK(aap_audio_sink_write(m, (uint8_t *)f, sizeof(f)));
            ssize_t r = read(fd, got, sizeof(got) - (size_t)(k % 2)); /* also odd amounts */
            for (ssize_t i = 0; i < r; i++, total++) {
                left[total % 2] = ((uint8_t *)got)[i];
                if (total % 2 == 1) { int v = left[0] | left[1] << 8; if (v != ((total / 2) % 2 ? 222 : 111)) bad++; }
            }
        }
        CHECK(total > 50000 && bad == 0); /* left and right never swap */
        aap_audio_sink_destroy(m);
        DONE("sound, QEMU port");
    }

    /* Without EN1_ALSA_DEV the usual names are tried in order. */
    names("TDM1_O_ENT\nTDM2_O_ENT1\n");
    aap_audio_sink_t *media = aap_audio_sink_create("m", 48000, 2);
    aap_audio_sink_t *voice = aap_audio_sink_create("g", 16000, 1);
    aap_audio_sink_t *sys = aap_audio_sink_create("s", 16000, 1);
    CHECK(aap_audio_sink_open(media) && aap_audio_sink_open(voice) && aap_audio_sink_open(sys));
    next = ms();
    play(media, 48000, 2, 8000, 25, 1);
    usleep(300000);
    size_t n = load();
    CHECK(count(n, 8000) == 960 * 25); /* every frame, although the device takes them in pieces */
    char tried[64] = {0};
    FILE *f = fopen("asound.tried", "r");
    CHECK(f && fread(tried, 1, 63, f) > 0 && !strcmp(tried, "default\nTDM1_O_ENT\n"));
    fclose(f);

    /* One packet comes 60 ms late: nobody hears it. */
    long gaps = 1; /* on a busy PC the mixer can be held up too, so one good run counts */
    for (int tries = 0; tries < 8 && gaps; tries++) {
        usleep(500000);
        restart();
        play(media, 48000, 2, 8000, 6, 1);
        gaps = ran_empty();
        usleep(60000);
        play(media, 48000, 2, 8000, 10, 1);
        gaps = ran_empty() - gaps;
    }
    CHECK(gaps == 0);

    /* A prompt over music: the music goes down and comes back up, the prompt is complete. */
    for (int tries = 0; tries < 8; tries++) {
        usleep(500000);
        restart();
        long empty = ran_empty();
        play(media, 48000, 2, 8000, 10, 1);
        for (int i = 0; i < 25; i++) { play(media, 48000, 2, 8000, 1, 0); play(voice, 16000, 1, 1000, 1, 1); }
        play(media, 48000, 2, 8000, 60, 1);
        usleep(200000);
        empty = ran_empty() - empty; /* once is normal, after the pause */
        if (late <= 40 && empty <= 1) break;
        printf("  this PC is busy (%d ms late, device ran empty %ld times), once more\n", (int)late, empty);
    }
    n = load();
    size_t full = count(n, 8000), both = count(n, 3000), low = count(n, 2000);
    printf("  music alone %zu, ducked with voice %zu, ducked %zu frames\n", full, both, low);
    CHECK(both > 960 * 18 && full > 960 * 40 && low > 960 * 10);
    int jump = 0;
    for (size_t i = 960; i + 1 < n; i++) if (abs(pcm[i * 2 + 2] - pcm[i * 2]) > 2000 && pcm[i * 2] && pcm[i * 2 + 2]) { jump++; printf("  jump at %zu: %d to %d\n", i, pcm[i * 2], pcm[i * 2 + 2]); }
    CHECK(jump == 0);

    /* The end of a prompt is played even when the music stops in the middle. */
    restart();
    usleep(500000);
    play(voice, 16000, 1, 500, 2, 0); /* 40 ms, shorter than the stock at the start */
    usleep(400000);
    n = load();
    CHECK(count(n, 500) >= 1920 - 3);

    /* A click that is shorter than the buffer of the device. */
    usleep(500000);
    restart();
    play(voice, 16000, 1, 600, 1, 0);
    usleep(400000);
    CHECK(count(load(), 600) >= 960 - 3);

    /* Stop: what is waiting is dropped. */
    usleep(300000);
    restart();
    play(media, 48000, 2, 77, 40, 0);
    aap_audio_sink_flush(media);
    usleep(200000);
    CHECK(count(load(), 77) < 960 * 10);
    aap_audio_sink_destroy(media);
    aap_audio_sink_destroy(voice);
    aap_audio_sink_destroy(sys);

    /* No device: nothing blocks, and only the given name is tried. */
    names("default\n");
    setenv("EN1_ALSA_DEV", "wrong", 1);
    media = aap_audio_sink_create("m", 48000, 2);
    aap_audio_sink_t *odd = aap_audio_sink_create("o", 44100, 2);
    CHECK(aap_audio_sink_open(media) && aap_audio_sink_open(odd));
    int64_t t0 = ms();
    play(media, 48000, 2, 1, 500, 0);
    play(odd, 44100, 2, 1, 2, 0);
    CHECK(ms() - t0 < 500);
    usleep(100000);
    CHECK(load() == 0);
    aap_audio_sink_destroy(media);
    aap_audio_sink_destroy(odd);
    CHECK(ms() - t0 < 2000);

    /* Microphone: off without a name, else 10 ms blocks without gaps, and silent after stop. */
    aap_microphone_t *mic = aap_microphone_create("default");
    CHECK(!aap_microphone_start(mic, NULL, on_mic) && !aap_microphone_is_capturing(mic));
    setenv("EN1_ALSA_MIC", "wrong", 1);
    aap_microphone_start(mic, NULL, on_mic);
    usleep(50000);
    CHECK(mic_n == 0);
    setenv("EN1_ALSA_MIC", "default", 1);
    CHECK(aap_microphone_start(mic, NULL, on_mic) && aap_microphone_is_capturing(mic));
    WAIT_FOR(__atomic_load_n(&mic_n, __ATOMIC_SEQ_CST) >= 40, 2000);
    aap_microphone_stop(mic);
    int at = mic_n;
    usleep(100000);
    CHECK(mic_n == at && mic_bytes_ok && !aap_microphone_is_capturing(mic));
    mic_next = -1;
    CHECK(aap_microphone_start(mic, NULL, on_mic));
    aap_microphone_destroy(mic);
    DONE("sound, ALSA and microphone");
}

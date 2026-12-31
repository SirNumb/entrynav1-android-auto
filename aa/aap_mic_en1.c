/* Microphone for the Assistant: ALSA capture (dlopen, no link-time dependency) -> micro_aap.
 *
 * Off unless EN1_ALSA_MIC names the capture device. Which device carries the car's microphone on a real
 * EntryNav1 is not known yet, and a wrong one would send some other sound to the phone.
 */
#include "aap_microphone.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MIC_RATE    16000
#define MIC_FRAMES  160     /* 10 ms, 320 bytes: micro_aap takes at most 502 bytes at once */

struct aap_microphone {
    int run;
    int started;
    pthread_t thr;
    aap_session_t *session;
    aap_microphone_data_cb_t cb;
};

static int (*m_open)(void **, const char *, int, int);
static int (*m_set_params)(void *, int, int, unsigned int, unsigned int, int, unsigned int);
static long (*m_readi)(void *, void *, unsigned long);
static int (*m_start)(void *);
static int (*m_recover)(void *, int, int);
static int (*m_wait)(void *, int);
static int (*m_close)(void *);

static int mic_load(void) {
    static void *dl = NULL;
    if (dl) return 1;
    void *h = dlopen("libasound.so.2", RTLD_LAZY);
    if (!h) return 0;
    m_open       = dlsym(h, "snd_pcm_open");
    m_set_params = dlsym(h, "snd_pcm_set_params");
    m_readi      = dlsym(h, "snd_pcm_readi");
    m_start      = dlsym(h, "snd_pcm_start");
    m_recover    = dlsym(h, "snd_pcm_recover");
    m_wait       = dlsym(h, "snd_pcm_wait");
    m_close      = dlsym(h, "snd_pcm_close");
    if (!m_open || !m_set_params || !m_readi || !m_start || !m_recover || !m_wait || !m_close) { dlclose(h); return 0; }
    dl = h;
    return 1;
}

static aap_microphone_t *g_mic = NULL; /* the one that is on; main thread only */

static int mic_running(aap_microphone_t *m) { return __atomic_load_n(&m->run, __ATOMIC_RELAXED); }

static void *mic_thread(void *arg) {
    aap_microphone_t *m = (aap_microphone_t *)arg;
    const char *name = getenv("EN1_ALSA_MIC");
    int16_t buf[MIC_FRAMES];
    size_t have = 0;
    void *pcm = NULL;
    int errors = 0;

    /* SND_PCM_STREAM_CAPTURE=1, SND_PCM_NONBLOCK=1 */
    if (m_open(&pcm, name, 1, 1) != 0 || !pcm) {
        fprintf(stderr, "[AA-MIC] cannot open '%s'\n", name);
        return NULL;
    }
    /* SND_PCM_FORMAT_S16_LE=2, SND_PCM_ACCESS_RW_INTERLEAVED=3, mono, soft_resample=1, 100ms */
    if (m_set_params(pcm, 2, 3, 1, MIC_RATE, 1, 100000) != 0) {
        fprintf(stderr, "[AA-MIC] '%s' cannot do 16 kHz mono\n", name);
        m_close(pcm);
        return NULL;
    }
    /* Reading does not start the device: set_params makes it wait for a read as large as its whole buffer. */
    if (m_start(pcm) != 0) errors = 20;
    while (mic_running(m) && errors < 20) {
        long r = m_readi(pcm, buf + have, MIC_FRAMES - have);
        if (r == -EAGAIN || r == 0) {
            if (m_wait(pcm, 100) < 0) { errors++; usleep(5000); }
            continue;
        }
        if (r < 0) {
            errors++;
            if (m_recover(pcm, (int)r, 1) != 0 || m_start(pcm) != 0) break;
            have = 0;
            continue;
        }
        errors = 0;
        have += (size_t)r;
        if (have < MIC_FRAMES) continue;
        have = 0;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (mic_running(m))
            m->cb(m->session, (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u,
                  (const uint8_t *)buf, sizeof(buf));
    }
    if (mic_running(m)) fprintf(stderr, "[AA-MIC] capture device failed\n");
    m_close(pcm);
    return NULL;
}

aap_microphone_t *aap_microphone_create(const char *device_name) {
    (void)device_name;
    return (aap_microphone_t *)calloc(1, sizeof(struct aap_microphone));
}

void aap_microphone_stop(aap_microphone_t *m) {
    if (!m || !m->started) return;
    __atomic_store_n(&m->run, 0, __ATOMIC_RELAXED);
    pthread_join(m->thr, NULL);
    m->started = 0;
    if (g_mic == m) g_mic = NULL;
    printf("[AA-MIC] off\n");
}

/* Before aap_session_destroy(): micro_aap frees the encryption first and stops the microphone last. */
void aap_microphone_global_stop(void) { aap_microphone_stop(g_mic); }

void aap_microphone_destroy(aap_microphone_t *m) {
    aap_microphone_stop(m);
    free(m);
}

bool aap_microphone_start(aap_microphone_t *m, aap_session_t *s, aap_microphone_data_cb_t cb) {
    const char *name = getenv("EN1_ALSA_MIC");
    if (!m || !cb) return false;
    aap_microphone_stop(m);
    if (!name || !*name || !mic_load()) {
        printf("[AA-MIC] the phone asks for the microphone, but none is set (EN1_ALSA_MIC)\n");
        return false;
    }
    m->session = s;
    m->cb = cb;
    __atomic_store_n(&m->run, 1, __ATOMIC_RELAXED);
    m->started = pthread_create(&m->thr, NULL, mic_thread, m) == 0;
    if (m->started) { g_mic = m; printf("[AA-MIC] on (%s)\n", name); }
    return m->started != 0;
}

bool aap_microphone_is_capturing(const aap_microphone_t *m) {
    return m && m->started && __atomic_load_n(&m->run, __ATOMIC_RELAXED);
}

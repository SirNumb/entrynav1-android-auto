/* EntryNav1 Android Auto PCM audio sink.
 * Streams 48 kHz, 16-bit, stereo interleaved PCM to the host speaker bridge
 * over virtio-serial port "en1.aud" (auto-discovered via /sys/class/virtio-ports).
 * 16 kHz mono guidance/system audio is linearly upsampled 3x to 48 kHz stereo
 * so all three Android Auto audio channels share one clean glitch-free output.
 */
#include "aap_audio.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Ring buffer for mixing 16 kHz guidance/system prompts over 48 kHz media (16384 stereo frames = ~341ms). */
#define MIX_RING_SAMPLES (16384 * 2)

struct aap_audio_sink {
    uint32_t sample_rate;
    uint32_t channels;
    int open;
    int16_t last_sample;
    int16_t *resample_buf;
    size_t resample_cap;
};

static pthread_mutex_t g_aud_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_aud_fd = -1;
static int g_aud_ref = 0;

/* Dynamic ALSA (libasound.so.2) backend for real EntryNav1 hardware (zero link-time dep) */
static void *g_alsa_dl = NULL;
static void *g_alsa_pcm = NULL;
static int (*p_snd_pcm_open)(void **, const char *, int, int) = NULL;
static int (*p_snd_pcm_set_params)(void *, int, int, unsigned int, unsigned int, int, unsigned int) = NULL;
static long (*p_snd_pcm_writei)(void *, const void *, unsigned long) = NULL;
static int (*p_snd_pcm_recover)(void *, int, int) = NULL;
static int (*p_snd_pcm_close)(void *) = NULL;
static int16_t g_mix_ring[MIX_RING_SAMPLES];
static size_t g_mix_rd = 0;
static size_t g_mix_wr = 0;
static size_t g_mix_cnt = 0;
static int64_t g_last_media_ms = 0;
static int16_t *g_mix_tmp = NULL;
static size_t g_mix_tmp_cap = 0;

static int64_t aud_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static inline int16_t clamp_s16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static void mix_ring_push_locked(const int16_t *src, size_t n_samples) {
    for (size_t i = 0; i < n_samples; i++) {
        if (g_mix_cnt == MIX_RING_SAMPLES) {
            g_mix_rd = (g_mix_rd + 1) % MIX_RING_SAMPLES;
            g_mix_cnt--;
        }
        g_mix_ring[g_mix_wr] = src[i];
        g_mix_wr = (g_mix_wr + 1) % MIX_RING_SAMPLES;
        g_mix_cnt++;
    }
}

static int find_aud_device(char *out, size_t out_sz) {
    const char *env = getenv("EN1_AUD_DEV");
    if (env && *env) {
        strncpy(out, env, out_sz - 1);
        out[out_sz - 1] = 0;
        return 1;
    }
    DIR *d = opendir("/sys/class/virtio-ports");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char np[256];
        snprintf(np, sizeof(np), "/sys/class/virtio-ports/%s/name", de->d_name);
        FILE *f = fopen(np, "r");
        if (!f) continue;
        char name[64] = {0};
        if (fgets(name, sizeof(name), f)) {
            name[strcspn(name, "\r\n")] = 0;
            if (strcmp(name, "en1.aud") == 0) {
                fclose(f);
                closedir(d);
                snprintf(out, out_sz, "/dev/%s", de->d_name);
                return 1;
            }
        }
        fclose(f);
    }
    closedir(d);
    return 0;
}

static void aud_open_shared_locked(void) {
    if (g_aud_fd >= 0 || g_alsa_pcm != NULL) return;
    /* 1. QEMU / IDEmu virtio-serial host audio bridge (en1.aud) */
    char dev[128] = {0};
    if (find_aud_device(dev, sizeof(dev))) {
        int fd = open(dev, O_WRONLY | O_NOCTTY | O_NONBLOCK);
        if (fd >= 0) {
            struct termios t;
            if (tcgetattr(fd, &t) == 0) {
                cfmakeraw(&t);
                tcsetattr(fd, TCSANOW, &t);
            }
            g_aud_fd = fd;
            printf("[AA-AUD] opened QEMU audio bridge %s (48kHz 16-bit stereo)\n", dev);
            fflush(stdout);
            return;
        }
    }
    /* 2. Real EntryNav1 hardware ALSA backend via dlopen("libasound.so.2") */
    if (!g_alsa_dl) g_alsa_dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!g_alsa_dl) g_alsa_dl = dlopen("libasound.so", RTLD_LAZY);
    if (!g_alsa_dl) return;
    p_snd_pcm_open       = dlsym(g_alsa_dl, "snd_pcm_open");
    p_snd_pcm_set_params = dlsym(g_alsa_dl, "snd_pcm_set_params");
    p_snd_pcm_writei     = dlsym(g_alsa_dl, "snd_pcm_writei");
    p_snd_pcm_recover    = dlsym(g_alsa_dl, "snd_pcm_recover");
    p_snd_pcm_close      = dlsym(g_alsa_dl, "snd_pcm_close");
    if (!p_snd_pcm_open || !p_snd_pcm_set_params || !p_snd_pcm_writei || !p_snd_pcm_close) return;

    const char *env_dev = getenv("EN1_ALSA_DEV");
    const char *cands[6] = { env_dev, "default", "TDM1_O_ENT", "TDM2_O_ENT1", "plughw:0,0", NULL };
    for (int i = 0; cands[i] != NULL; i++) {
        if (!cands[i][0]) continue;
        void *pcm = NULL;
        /* SND_PCM_STREAM_PLAYBACK=0, SND_PCM_NONBLOCK=1 */
        if (p_snd_pcm_open(&pcm, cands[i], 0, 1) == 0 && pcm) {
            /* SND_PCM_FORMAT_S16_LE=2, SND_PCM_ACCESS_RW_INTERLEAVED=3, 2ch, 48000Hz, soft_resample=1, 40ms */
            if (p_snd_pcm_set_params(pcm, 2, 3, 2, 48000, 1, 40000) == 0) {
                g_alsa_pcm = pcm;
                printf("[AA-AUD] opened ALSA PCM '%s' (48kHz 16-bit stereo)\n", cands[i]);
                fflush(stdout);
                return;
            }
            p_snd_pcm_close(pcm);
        }
    }
}

static void aud_write_nonblock_locked(const uint8_t *buf, size_t len) {
    if (!buf || len == 0) return;
    if (g_aud_fd >= 0) {
        size_t off = 0;
        while (off < len) {
            ssize_t n = write(g_aud_fd, buf + off, len - off);
            if (n > 0) {
                off += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            /* Drop gracefully on EAGAIN so audio backpressure never stalls video! */
            break;
        }
        return;
    }
    if (g_alsa_pcm && p_snd_pcm_writei) {
        unsigned long frames = (unsigned long)(len / 4);
        if (frames == 0) return;
        long r = p_snd_pcm_writei(g_alsa_pcm, buf, frames);
        if (r < 0 && r != -EAGAIN && p_snd_pcm_recover) {
            if (p_snd_pcm_recover(g_alsa_pcm, (int)r, 1) == 0) {
                p_snd_pcm_writei(g_alsa_pcm, buf, frames);
            }
        }
    }
}

aap_audio_sink_t *aap_audio_sink_create(const char *device_name, uint32_t sample_rate, uint32_t channels) {
    (void)device_name;
    aap_audio_sink_t *s = (aap_audio_sink_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->sample_rate = sample_rate ? sample_rate : 48000;
    s->channels = channels ? channels : 2;
    pthread_mutex_lock(&g_aud_lock);
    g_aud_ref++;
    pthread_mutex_unlock(&g_aud_lock);
    return s;
}

void aap_audio_sink_destroy(aap_audio_sink_t *s) {
    if (!s) return;
    free(s->resample_buf);
    free(s);
    pthread_mutex_lock(&g_aud_lock);
    if (--g_aud_ref <= 0) {
        if (g_aud_fd >= 0) { close(g_aud_fd); g_aud_fd = -1; }
        if (g_alsa_pcm && p_snd_pcm_close) { p_snd_pcm_close(g_alsa_pcm); g_alsa_pcm = NULL; }
        free(g_mix_tmp); g_mix_tmp = NULL; g_mix_tmp_cap = 0;
        g_mix_rd = g_mix_wr = g_mix_cnt = 0;
        g_last_media_ms = 0;
        g_aud_ref = 0;
    }
    pthread_mutex_unlock(&g_aud_lock);
}

bool aap_audio_sink_open(aap_audio_sink_t *s) {
    if (!s) return false;
    s->open = 1;
    pthread_mutex_lock(&g_aud_lock);
    aud_open_shared_locked();
    pthread_mutex_unlock(&g_aud_lock);
    return true;
}

void aap_audio_sink_close(aap_audio_sink_t *s) {
    if (s) s->open = 0;
}

void aap_audio_sink_flush(aap_audio_sink_t *s) {
    if (s) s->last_sample = 0;
}

void aap_audio_sink_prepare(aap_audio_sink_t *s) {
    (void)s;
}

bool aap_audio_sink_write(aap_audio_sink_t *s, const uint8_t *pcm_data, size_t pcm_len) {
    if (!s || !pcm_data || pcm_len == 0) return false;
    if (s->sample_rate == 48000 && s->channels == 2) {
        size_t bytes = pcm_len & ~(size_t)3;
        if (bytes == 0) return true;
        pthread_mutex_lock(&g_aud_lock);
        g_last_media_ms = aud_now_ms();
        if (g_mix_cnt == 0) {
            /* Zero-copy fast path when only media is playing */
            aud_write_nonblock_locked(pcm_data, bytes);
        } else {
            /* Mix guidance/system ring over media with ~-12 dB music ducking */
            size_t n_samples = bytes / 2;
            if (g_mix_tmp_cap < n_samples) {
                int16_t *nb = (int16_t *)realloc(g_mix_tmp, n_samples * sizeof(int16_t));
                if (nb) { g_mix_tmp = nb; g_mix_tmp_cap = n_samples; }
            }
            if (g_mix_tmp && g_mix_tmp_cap >= n_samples) {
                const int16_t *in = (const int16_t *)pcm_data;
                for (size_t i = 0; i < n_samples; i++) {
                    if (g_mix_cnt > 0) {
                        int32_t guide = g_mix_ring[g_mix_rd];
                        g_mix_rd = (g_mix_rd + 1) % MIX_RING_SAMPLES;
                        g_mix_cnt--;
                        g_mix_tmp[i] = clamp_s16((in[i] >> 2) + guide);
                    } else {
                        g_mix_tmp[i] = in[i];
                    }
                }
                aud_write_nonblock_locked((const uint8_t *)g_mix_tmp, n_samples * sizeof(int16_t));
            } else {
                aud_write_nonblock_locked(pcm_data, bytes);
            }
        }
        pthread_mutex_unlock(&g_aud_lock);
        return true;
    }
    if (s->sample_rate == 16000 && s->channels == 1) {
        size_t n_in = pcm_len / 2;
        if (n_in == 0) return true;
        size_t n_out_samples = n_in * 3 * 2; /* 3x upsample * 2ch */
        if (s->resample_cap < n_out_samples) {
            int16_t *nb = (int16_t *)realloc(s->resample_buf, n_out_samples * sizeof(int16_t));
            if (!nb) return false;
            s->resample_buf = nb;
            s->resample_cap = n_out_samples;
        }
        const int16_t *in = (const int16_t *)pcm_data;
        int16_t prev = s->last_sample;
        int16_t *out = s->resample_buf;
        for (size_t i = 0; i < n_in; i++) {
            int32_t cur = in[i];
            int16_t a = (int16_t)((prev * 2 + cur) / 3);
            int16_t b = (int16_t)((prev + cur * 2) / 3);
            int16_t c = (int16_t)cur;
            *out++ = a; *out++ = a;
            *out++ = b; *out++ = b;
            *out++ = c; *out++ = c;
            prev = (int16_t)cur;
        }
        s->last_sample = prev;
        pthread_mutex_lock(&g_aud_lock);
        int64_t now = aud_now_ms();
        if (g_last_media_ms > 0 && (now - g_last_media_ms) < 250) {
            /* Media is actively playing: enqueue for sample-accurate ducked mix */
            mix_ring_push_locked(s->resample_buf, n_out_samples);
        } else {
            /* No media playing: output guidance/system prompt immediately */
            aud_write_nonblock_locked((const uint8_t *)s->resample_buf, n_out_samples * sizeof(int16_t));
        }
        pthread_mutex_unlock(&g_aud_lock);
        return true;
    }
    return true;
}

void aap_audio_sink_set_eq(aap_audio_sink_t *s, int bass_db, int mid_db, int treble_db, bool loudness) {
    (void)s; (void)bass_db; (void)mid_db; (void)treble_db; (void)loudness;
}

size_t aap_audio_sink_queued_buffers(const aap_audio_sink_t *s) {
    (void)s;
    return 0;
}

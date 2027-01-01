/* EntryNav1 Android Auto PCM audio sink.
 *
 * On a real unit (ALSA): the session only puts its data into a buffer per channel. A thread of its own
 * mixes them (music is turned down while the phone speaks) and writes to the sound device, so a slow or
 * missing device never holds up the picture, the controller or the connection.
 *
 * In QEMU: streams 48 kHz, 16-bit, stereo interleaved PCM to the host speaker bridge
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
    /* ALSA only: stereo frames waiting for the mixer thread */
    int16_t *ring;
    size_t rd, cnt;
    int playing;            /* 0 = still collecting PREFILL_FRAMES */
    int64_t last_ms;        /* last data from the phone */
    unsigned long dropped;
    int odd_format;         /* told already */
};

static pthread_mutex_t g_aud_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_aud_fd = -1;
static int g_aud_ref = 0;

/* Dynamic ALSA (libasound.so.2) backend for real EntryNav1 hardware (zero link-time dep) */
static void *g_alsa_dl = NULL;
static void *g_alsa_pcm = NULL; /* mixer thread only */
static int (*p_snd_pcm_open)(void **, const char *, int, int) = NULL;
static int (*p_snd_pcm_set_params)(void *, int, int, unsigned int, unsigned int, int, unsigned int) = NULL;
static long (*p_snd_pcm_writei)(void *, const void *, unsigned long) = NULL;
static int (*p_snd_pcm_recover)(void *, int, int) = NULL;
static int (*p_snd_pcm_wait)(void *, int) = NULL;
static int (*p_snd_pcm_close)(void *) = NULL;

#define OUT_RATE        48000
#define MIX_FRAMES      480                  /* 10 ms */
#define RING_FRAMES     OUT_RATE             /* 1 s per channel */
#define DEVICE_MS       40                   /* the device fills its own buffer at once at the start */
#define PREFILL_MS      (DEVICE_MS + 60)     /* so 60 ms are left for packets that come late */
#define PREFILL_FRAMES  (OUT_RATE * PREFILL_MS / 1000)
#define DUCK_HOLD_MS    400                  /* music stays down this long after the last word */
#define GAIN_ONE        32768
#define GAIN_DUCKED     (GAIN_ONE / 4)       /* about -12 dB */
#define GAIN_STEP       10                   /* per frame: about 50 ms from one level to the other */
#define ALSA_RETRY_MS   5000

/* All of this under g_aud_lock. */
static pthread_t g_mixer;
static int g_mixer_ok = 0;
static int g_mixer_stop = 0;
static pthread_cond_t g_mixer_cv = PTHREAD_COND_INITIALIZER;
static aap_audio_sink_t *g_sinks[4];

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
        char np[300];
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

static void aud_open_qemu_locked(void) {
    if (g_aud_fd >= 0) return;
    /* QEMU / IDEmu virtio-serial host audio bridge (en1.aud) */
    char dev[300] = {0};
    if (!find_aud_device(dev, sizeof(dev))) return;
    int fd = open(dev, O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        tcsetattr(fd, TCSANOW, &t);
    }
    g_aud_fd = fd;
    printf("[AA-AUD] opened QEMU audio bridge %s (48kHz 16-bit stereo)\n", dev);
    fflush(stdout);
}

static void aud_write_nonblock_locked(const uint8_t *buf, size_t len) {
    /* Rest of a frame that was cut off by the last write. It must go first, or left and right swap. */
    static uint8_t rest[4];
    static size_t rest_len = 0;
    if (!buf || len == 0 || g_aud_fd < 0) return;
    if (rest_len > 0) {
        ssize_t n = write(g_aud_fd, rest, rest_len);
        if (n < 0) return;
        rest_len -= (size_t)n;
        memmove(rest, rest + n, rest_len);
        if (rest_len > 0) return;
    }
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
    if (off < len && off % 4) {
        rest_len = 4 - off % 4;
        memcpy(rest, buf + off, rest_len);
    }
}

/* Plays what is left of a prompt when the music has stopped in the middle of it. */
static void mix_ring_flush_locked(void) {
    while (g_mix_cnt > 0) {
        size_t n = MIX_RING_SAMPLES - g_mix_rd;
        if (n > g_mix_cnt) n = g_mix_cnt;
        aud_write_nonblock_locked((const uint8_t *)&g_mix_ring[g_mix_rd], n * sizeof(int16_t));
        g_mix_rd = (g_mix_rd + n) % MIX_RING_SAMPLES;
        g_mix_cnt -= n;
    }
}

/* ---- Real unit: ALSA and the mixer thread ---- */

static int alsa_load(void) {
    if (g_alsa_dl) return p_snd_pcm_open != NULL;
    g_alsa_dl = dlopen("libasound.so.2", RTLD_LAZY);
    if (!g_alsa_dl) g_alsa_dl = dlopen("libasound.so", RTLD_LAZY);
    if (!g_alsa_dl) return 0;
    p_snd_pcm_set_params = dlsym(g_alsa_dl, "snd_pcm_set_params");
    p_snd_pcm_writei     = dlsym(g_alsa_dl, "snd_pcm_writei");
    p_snd_pcm_recover    = dlsym(g_alsa_dl, "snd_pcm_recover");
    p_snd_pcm_wait       = dlsym(g_alsa_dl, "snd_pcm_wait");
    p_snd_pcm_close      = dlsym(g_alsa_dl, "snd_pcm_close");
    if (p_snd_pcm_set_params && p_snd_pcm_writei && p_snd_pcm_close)
        p_snd_pcm_open   = dlsym(g_alsa_dl, "snd_pcm_open");
    return p_snd_pcm_open != NULL;
}

static void *alsa_open(void) {
    /* With EN1_ALSA_DEV only that one is tried: a wrong name must not end up on another output. */
    static const char *const kDefaults[] = { "default", "TDM1_O_ENT", "TDM2_O_ENT1", "plughw:0,0" };
    const char *env = getenv("EN1_ALSA_DEV");
    int n = (env && *env) ? 1 : (int)(sizeof(kDefaults) / sizeof(kDefaults[0]));
    for (int i = 0; i < n; i++) {
        const char *name = (env && *env) ? env : kDefaults[i];
        void *pcm = NULL;
        /* SND_PCM_STREAM_PLAYBACK=0, SND_PCM_NONBLOCK=1 */
        if (p_snd_pcm_open(&pcm, name, 0, 1) != 0 || !pcm) continue;
        /* SND_PCM_FORMAT_S16_LE=2, SND_PCM_ACCESS_RW_INTERLEAVED=3, 2ch, 48000Hz, soft_resample=1 */
        if (p_snd_pcm_set_params(pcm, 2, 3, 2, OUT_RATE, 1, DEVICE_MS * 1000) == 0) {
            printf("[AA-AUD] opened ALSA PCM '%s' (48kHz 16-bit stereo)\n", name);
            fflush(stdout);
            return pcm;
        }
        p_snd_pcm_close(pcm);
    }
    return NULL;
}

/* 0 = the device is broken. */
static int alsa_write(void *pcm, const int16_t *buf, unsigned long frames) {
    int tries = 0;
    while (frames > 0) {
        long r = p_snd_pcm_writei(pcm, buf, frames);
        if (r > 0) {
            buf += r * 2;
            frames -= (unsigned long)r;
            tries = 0;
            continue;
        }
        if (++tries > 20) return 0;
        if (r == 0 || r == -EAGAIN) {
            /* The device is full: this is what keeps the time. */
            if (!p_snd_pcm_wait || p_snd_pcm_wait(pcm, 100) < 0) usleep(5000);
        } else if (!p_snd_pcm_recover || p_snd_pcm_recover(pcm, (int)r, 1) != 0) {
            return 0;
        }
    }
    return 1;
}

static void ring_put_locked(aap_audio_sink_t *s, const uint8_t *pcm, size_t frames) {
    if (frames > RING_FRAMES) {
        pcm += (frames - RING_FRAMES) * 4;
        frames = RING_FRAMES;
    }
    if (s->cnt + frames > RING_FRAMES) {
        /* Oldest first, so the sound never lags more than the buffer. */
        size_t drop = s->cnt + frames - RING_FRAMES;
        s->rd = (s->rd + drop) % RING_FRAMES;
        s->cnt -= drop;
        if (s->dropped == 0) printf("[AA-AUD] sound device is too slow, dropping sound\n");
        s->dropped += drop;
    }
    size_t wr = (s->rd + s->cnt) % RING_FRAMES;
    size_t first = RING_FRAMES - wr < frames ? RING_FRAMES - wr : frames;
    memcpy(s->ring + wr * 2, pcm, first * 4);
    memcpy(s->ring, pcm + first * 4, (frames - first) * 4);
    s->cnt += frames;
    s->last_ms = aud_now_ms();
    pthread_cond_signal(&g_mixer_cv);
}

static int is_media(const aap_audio_sink_t *s) { return s->sample_rate == 48000 && s->channels == 2; }

/* Mixes the next 10 ms. 0 = nothing to play. */
static int mix_locked(int16_t *out, int *gain, int64_t *voice_ms) {
    int64_t now = aud_now_ms();
    int any = 0;
    for (int i = 0; i < 4; i++) {
        aap_audio_sink_t *s = g_sinks[i];
        if (!s || !s->ring) continue;
        /* Wait for a little stock at the start, but play a short sound that is complete already. */
        if (!s->playing && s->cnt > 0 && (s->cnt >= PREFILL_FRAMES || now - s->last_ms >= PREFILL_MS)) s->playing = 1;
        if (s->cnt == 0) s->playing = 0;
        if (!s->playing) continue;
        any = 1;
        if (!is_media(s)) *voice_ms = now;
    }
    if (!any) return 0;
    int target = (*voice_ms > 0 && now - *voice_ms < DUCK_HOLD_MS) ? GAIN_DUCKED : GAIN_ONE;
    for (int f = 0; f < MIX_FRAMES; f++) {
        int32_t l = 0, r = 0;
        if (*gain < target) { *gain += GAIN_STEP; if (*gain > target) *gain = target; }
        else if (*gain > target) { *gain -= GAIN_STEP; if (*gain < target) *gain = target; }
        for (int i = 0; i < 4; i++) {
            aap_audio_sink_t *s = g_sinks[i];
            if (!s || !s->playing || s->cnt == 0) continue;
            int32_t a = s->ring[s->rd * 2], b = s->ring[s->rd * 2 + 1];
            s->rd = (s->rd + 1) % RING_FRAMES;
            s->cnt--;
            if (is_media(s)) { a = a * *gain / GAIN_ONE; b = b * *gain / GAIN_ONE; }
            l += a;
            r += b;
        }
        out[f * 2] = clamp_s16(l);
        out[f * 2 + 1] = clamp_s16(r);
    }
    return 1;
}

static void *mixer_thread(void *arg) {
    int16_t block[MIX_FRAMES * 2];
    int gain = GAIN_ONE;
    int64_t voice_ms = 0, next_open = 0;
    int told = 0;
    int pad = 0; /* blocks of silence still to write after the last sound */
    (void)arg;
    pthread_mutex_lock(&g_aud_lock);
    while (!g_mixer_stop) {
        if (mix_locked(block, &gain, &voice_ms)) {
            pad = DEVICE_MS / 10;
        } else if (pad > 0 && g_alsa_pcm) {
            /* The device only starts with a full buffer. Without this a short sound would wait in it. */
            memset(block, 0, sizeof(block));
            pad--;
        } else {
            int waiting = 0;
            for (int i = 0; i < 4; i++) waiting |= g_sinks[i] && g_sinks[i]->cnt > 0;
            if (waiting) {
                pthread_mutex_unlock(&g_aud_lock);
                usleep(5000);
                pthread_mutex_lock(&g_aud_lock);
            } else {
                pthread_cond_wait(&g_mixer_cv, &g_aud_lock);
            }
            continue;
        }
        pthread_mutex_unlock(&g_aud_lock);
        /* The device is only touched without the lock: opening it can take long. */
        if (!g_alsa_pcm && aud_now_ms() >= next_open) {
            g_alsa_pcm = alsa_open();
            next_open = aud_now_ms() + ALSA_RETRY_MS;
            if (!g_alsa_pcm && !told) {
                fprintf(stderr, "[AA-AUD] no ALSA device could be opened, see EN1_ALSA_DEV\n");
                told = 1;
            }
        }
        if (!g_alsa_pcm) {
            usleep(MIX_FRAMES * 1000 / (OUT_RATE / 1000));
        } else if (!alsa_write(g_alsa_pcm, block, MIX_FRAMES)) {
            fprintf(stderr, "[AA-AUD] ALSA device failed, opening it again\n");
            p_snd_pcm_close(g_alsa_pcm);
            g_alsa_pcm = NULL;
        }
        pthread_mutex_lock(&g_aud_lock);
    }
    pthread_mutex_unlock(&g_aud_lock);
    if (g_alsa_pcm) { p_snd_pcm_close(g_alsa_pcm); g_alsa_pcm = NULL; }
    return NULL;
}

aap_audio_sink_t *aap_audio_sink_create(const char *device_name, uint32_t sample_rate, uint32_t channels) {
    (void)device_name;
    aap_audio_sink_t *s = (aap_audio_sink_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->sample_rate = sample_rate ? sample_rate : 48000;
    s->channels = channels ? channels : 2;
    pthread_mutex_lock(&g_aud_lock);
    g_aud_ref++;
    for (int i = 0; i < 4; i++) if (!g_sinks[i]) { g_sinks[i] = s; break; }
    pthread_mutex_unlock(&g_aud_lock);
    return s;
}

void aap_audio_sink_destroy(aap_audio_sink_t *s) {
    if (!s) return;
    pthread_mutex_lock(&g_aud_lock);
    for (int i = 0; i < 4; i++) if (g_sinks[i] == s) g_sinks[i] = NULL;
    int last = (--g_aud_ref <= 0);
    int join = last && g_mixer_ok;
    if (join) {
        g_mixer_stop = 1;
        g_mixer_ok = 0;
        pthread_cond_signal(&g_mixer_cv);
    }
    if (last) {
        if (g_aud_fd >= 0) { close(g_aud_fd); g_aud_fd = -1; }
        free(g_mix_tmp); g_mix_tmp = NULL; g_mix_tmp_cap = 0;
        g_mix_rd = g_mix_wr = g_mix_cnt = 0;
        g_last_media_ms = 0;
        g_aud_ref = 0;
    }
    pthread_mutex_unlock(&g_aud_lock);
    if (join) pthread_join(g_mixer, NULL);
    free(s->ring);
    free(s->resample_buf);
    free(s);
}

bool aap_audio_sink_open(aap_audio_sink_t *s) {
    if (!s) return false;
    s->open = 1;
    pthread_mutex_lock(&g_aud_lock);
    aud_open_qemu_locked();
    if (g_aud_fd < 0 && alsa_load()) {
        if (!s->ring) s->ring = (int16_t *)malloc(RING_FRAMES * 4);
        if (!g_mixer_ok) {
            g_mixer_stop = 0;
            g_mixer_ok = pthread_create(&g_mixer, NULL, mixer_thread, NULL) == 0;
        }
    }
    pthread_mutex_unlock(&g_aud_lock);
    return true;
}

void aap_audio_sink_close(aap_audio_sink_t *s) {
    if (s) s->open = 0;
}

/* The phone stopped this channel: what is still waiting is not wanted any more. */
void aap_audio_sink_flush(aap_audio_sink_t *s) {
    if (!s) return;
    pthread_mutex_lock(&g_aud_lock);
    s->last_sample = 0;
    s->cnt = 0;
    s->playing = 0;
    pthread_mutex_unlock(&g_aud_lock);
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
        if (s->ring) {
            ring_put_locked(s, pcm_data, bytes / 4);
            pthread_mutex_unlock(&g_aud_lock);
            return true;
        }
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
                for (size_t i = 0; i < n_samples; i++) {
                    int16_t in_i;
                    memcpy(&in_i, pcm_data + i * 2, 2); /* the frame need not be aligned */
                    if (g_mix_cnt > 0) {
                        int32_t guide = g_mix_ring[g_mix_rd];
                        g_mix_rd = (g_mix_rd + 1) % MIX_RING_SAMPLES;
                        g_mix_cnt--;
                        g_mix_tmp[i] = clamp_s16((in_i >> 2) + guide);
                    } else {
                        g_mix_tmp[i] = in_i;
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
        int16_t prev = s->last_sample;
        int16_t *out = s->resample_buf;
        for (size_t i = 0; i < n_in; i++) {
            int16_t in_i;
            memcpy(&in_i, pcm_data + i * 2, 2);
            int32_t cur = in_i;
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
        if (s->ring) {
            ring_put_locked(s, (const uint8_t *)s->resample_buf, n_out_samples / 2);
            pthread_mutex_unlock(&g_aud_lock);
            return true;
        }
        int64_t now = aud_now_ms();
        if (g_last_media_ms > 0 && (now - g_last_media_ms) < 250) {
            /* Media is actively playing: enqueue for sample-accurate ducked mix */
            mix_ring_push_locked(s->resample_buf, n_out_samples);
        } else {
            /* No media playing: output guidance/system prompt immediately, after what is still waiting */
            mix_ring_flush_locked();
            aud_write_nonblock_locked((const uint8_t *)s->resample_buf, n_out_samples * sizeof(int16_t));
        }
        pthread_mutex_unlock(&g_aud_lock);
        return true;
    }
    if (!s->odd_format) {
        fprintf(stderr, "[AA-AUD] no sound for this channel: %u Hz, %u channels\n", s->sample_rate, s->channels);
        s->odd_format = 1;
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

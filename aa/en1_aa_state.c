/* Shared state of en1_aa, see en1_aa_state.h. */
#define _GNU_SOURCE
#include "en1_aa_state.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

extern void aap_video_global_allow(int on);

#define EV_SLOTS 64

static int g_wake[2] = {-1, -1};

static pthread_mutex_t g_ev_lk = PTHREAD_MUTEX_INITIALIZER;
static en1_event_t g_ev[EV_SLOTS];
static int g_ev_head = 0;
static int g_ev_cnt = 0;

static pthread_mutex_t g_scr_lk = PTHREAD_MUTEX_INITIALIZER;
static int g_want = 1;
static int g_car = 0;

int64_t en1_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int en1_state_init(void) {
    if (g_wake[0] >= 0) return 0;
    return pipe2(g_wake, O_NONBLOCK | O_CLOEXEC);
}

int en1_wake_fd(void) { return g_wake[0]; }

/* Async-signal-safe. A full pipe is fine: the main thread wakes up anyway. */
void en1_wake(void) {
    int e = errno;
    if (g_wake[1] >= 0) (void)!write(g_wake[1], "w", 1);
    errno = e;
}

void en1_wake_drain(void) {
    char b[64];
    while (g_wake[0] >= 0 && read(g_wake[0], b, sizeof(b)) > 0) {}
}

int en1_event_push(int kind, int value) {
    int ok = 1;
    pthread_mutex_lock(&g_ev_lk);
    en1_event_t *last = g_ev_cnt ? &g_ev[(g_ev_head + g_ev_cnt - 1) % EV_SLOTS] : NULL;
    if (last && last->kind == kind && kind != EN1_EV_KEY) {
        /* Knob steps add up. For night and audio only the newest value counts. */
        last->value = (kind == EN1_EV_ROTARY) ? last->value + value : value;
    } else if (g_ev_cnt < EV_SLOTS) {
        en1_event_t *e = &g_ev[(g_ev_head + g_ev_cnt) % EV_SLOTS];
        e->kind = kind;
        e->value = value;
        g_ev_cnt++;
    } else {
        ok = 0;
    }
    pthread_mutex_unlock(&g_ev_lk);
    en1_wake();
    return ok;
}

int en1_event_pop(en1_event_t *out) {
    int ok = 0;
    pthread_mutex_lock(&g_ev_lk);
    if (g_ev_cnt > 0) {
        *out = g_ev[g_ev_head];
        g_ev_head = (g_ev_head + 1) % EV_SLOTS;
        g_ev_cnt--;
        ok = 1;
    }
    pthread_mutex_unlock(&g_ev_lk);
    return ok;
}

/* want, car: 1, 0, or -1 = as it is. The video call stays under the lock, so two threads cannot apply
 * their results in the wrong order. */
static int screen_set(int want, int car) {
    pthread_mutex_lock(&g_scr_lk);
    int before = g_want && !g_car, old_car = g_car;
    if (want >= 0) g_want = want;
    if (car >= 0) g_car = car;
    int now = g_want && !g_car;
    if (now != before) aap_video_global_allow(now);
    int car_changed = (g_car != old_car);
    pthread_mutex_unlock(&g_scr_lk);
    en1_wake();
    return car_changed;
}

void en1_screen_want(int on) { screen_set(on != 0, -1); }

void en1_screen_car(int on) {
    if (screen_set(-1, on != 0)) printf("[en1_aa] car %s the screen\n", on ? "needs" : "gives back");
}

int en1_screen_shown(void) {
    pthread_mutex_lock(&g_scr_lk);
    int r = g_want && !g_car;
    pthread_mutex_unlock(&g_scr_lk);
    return r;
}

int en1_screen_wanted(void) {
    pthread_mutex_lock(&g_scr_lk);
    int r = g_want;
    pthread_mutex_unlock(&g_scr_lk);
    return r;
}

int en1_screen_car_needs(void) {
    pthread_mutex_lock(&g_scr_lk);
    int r = g_car;
    pthread_mutex_unlock(&g_scr_lk);
    return r;
}

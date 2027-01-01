/* Native HU_ENTRYNAV Android Auto client (en1_aa).
 * Pure C + mbedTLS 3.6.3 + nanopb + micro_aap — zero Qt, zero Boost, zero OpenSSL.
 * Exact verified Tegra 2 ABI: ARMv7 Cortex-A9 VFPv3-D16 (no NEON), glibc 2.15, hard-float.
 *
 * Transport (identical bytes end-to-end!):
 *   en1_aa --usb                (phone on the USB port, AOA 2.0)
 *   en1_aa --tcp <ip>:5277      (real EntryNav1 car or QEMU with TCP/IP)
 *   en1_aa --dev /dev/vport0p6  (QEMU dev bench bridged straight to host adb 127.0.0.1:5277)
 *
 * Threads: this one owns the session. Controller and control socket run beside it and leave
 * their events in en1_aa_state.c. Taking the picture off the screen does not wait for this thread.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include "aap_session.h"
#include "en1_aa_ctl.h"
#include "en1_aa_input.h"
#include "en1_aa_state.h"
#include "en1_crash.h"
#include "en1_usb_aoa.h"

extern unsigned long aap_video_get_nal_count(void);
extern unsigned long aap_video_get_nal_bytes(void);
extern void aap_video_global_hold(int on);
extern int aap_video_global_lost_picture(void);
extern void aap_microphone_global_stop(void);

/* Limits until the picture starts. The phone may show questions to the user after the login. */
#define LOGIN_MS        30000
#define LOGIN_OLD_MS    8000   /* phone was in accessory mode already: it may still be in an old session */
#define START_MS        180000
#define KEYFRAME_GAP_MS 500
#define KEYFRAME_MIN_MS 10000  /* ask for a fresh picture at most this often */
#define SETTLED_MS      30000  /* a session this long counts as a good one */
#define GONE_MS         60000  /* no phone for this long: the next one starts with short pauses again */

/* What other programs asked for on the control socket. It also holds for the sessions to come. */
typedef struct {
    int night;  /* -1 = not known, leave it to the phone */
    int audio;  /* 0 = the phone has to be quiet */
} wishes_t;

typedef enum { END_STOPPED, END_CLOSED, END_DEAD } end_t; /* END_DEAD: the phone stopped answering */

static volatile int g_running = 1;
static volatile sig_atomic_t g_vis_req = -1; /* 1=show, 0=hide, -1=none */

static void on_sig(int s) { (void)s; g_running = 0; en1_wake(); }
static void on_usr1(int s) { (void)s; g_vis_req = 1; en1_wake(); } /* Instant bring-to-front */
static void on_usr2(int s) { (void)s; g_vis_req = 0; en1_wake(); } /* Hide to background (keep nav & audio alive) */

/* connect() with a time limit. The socket is blocking again afterwards, as micro_aap needs it. */
static int connect_limited(int fd, const struct sockaddr_in *a, int ms) {
    int fl = fcntl(fd, F_GETFL), err = 0;
    socklen_t el = sizeof(err);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    if (connect(fd, (const struct sockaddr *)a, sizeof(*a)) != 0) {
        if (errno != EINPROGRESS) return -1;
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        int64_t end = en1_now_ms() + ms;
        while (g_running && en1_now_ms() < end && poll(&p, 1, 200) <= 0) {}
        if (!(p.revents & (POLLOUT | POLLERR | POLLHUP))) { errno = ETIMEDOUT; return -1; }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0) return -1;
        if (err) { errno = err; return -1; }
    }
    return fcntl(fd, F_SETFL, fl);
}

static int open_tcp(const char *hostport) {
    char host[128] = "127.0.0.1";
    int port = 5277;
    const char *colon = strchr(hostport, ':');
    if (colon) {
        size_t hl = (size_t)(colon - hostport);
        if (hl >= sizeof(host)) hl = sizeof(host) - 1;
        memcpy(host, hostport, hl); host[hl] = 0;
        port = atoi(colon + 1);
        if (port < 1 || port > 65535) { fprintf(stderr, "[en1_aa] bad port in %s\n", hostport); return -1; }
    } else {
        strncpy(host, hostport, sizeof(host) - 1);
    }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { perror("socket"); return -1; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) <= 0) { close(fd); return -1; }
    if (connect_limited(fd, &a, 5000) != 0) {
        fprintf(stderr, "[en1_aa] connect %s:%d failed: %s\n", host, port, strerror(errno));
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    /* A phone that is gone must not block a write for ever. */
    struct timeval tv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    printf("[en1_aa] connected TCP %s:%d (fd=%d)\n", host, port, fd);
    return fd;
}

static int open_dev(const char *path) {
    int fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) { fprintf(stderr, "[en1_aa] open %s failed: %s\n", path, strerror(errno)); return -1; }
    struct termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &t);
    }
    printf("[en1_aa] opened stream device %s (fd=%d)\n", path, fd);
    return fd;
}

/* What this program last told the phone about the screen, and the request for a fresh picture. */
typedef struct {
    int told;          /* 1 = the phone may send its picture */
    int cycling;       /* picture was called off for a moment to get a key frame */
    int64_t cycle_ms;
} focus_t;

/* Keeps the phone in step with the screen. Only en1_aa_state.c decides who has the screen: the phone
 * may give it up (its own "exit" entry), but it never takes it. */
static void step_focus(aap_session_t *s, focus_t *f, int64_t now) {
    int shown = en1_screen_shown();
    if (f->cycling) {
        if (shown && now - f->cycle_ms < KEYFRAME_GAP_MS) return;
        if (shown) aap_session_request_video_focus(s, true);
        f->cycling = 0;
        f->told = shown;
        aap_video_global_hold(0);
        return;
    }
    if (shown != f->told) {
        aap_session_request_video_focus(s, shown != 0);
        f->told = shown;
        printf("[en1_aa] %s\n", shown ? "resumed to foreground (VideoFocus=PROJECTED)"
                                      : "hidden to background (VideoFocus=NATIVE, audio & nav still live)");
        return;
    }
    int native = aap_session_is_video_focus_native(s);
    if (shown && native) {
        printf("[en1_aa] the phone gives the screen back\n");
        f->told = 0;
        en1_screen_want(0);
    } else if (!shown && !native) {
        aap_session_request_video_focus(s, false);
    } else if (shown && aap_video_global_lost_picture() &&
               (f->cycle_ms == 0 || now - f->cycle_ms >= KEYFRAME_MIN_MS)) {
        printf("[en1_aa] picture data lost, asking the phone for a fresh one\n");
        f->cycling = 1;
        f->cycle_ms = now;
        aap_video_global_hold(1);
        aap_session_request_video_focus(s, false);
    }
}

/* s = NULL: there is no session, only remember. */
static void run_event(aap_session_t *s, const en1_event_t *ev, wishes_t *w) {
    if (ev->kind == EN1_EV_NIGHT) w->night = ev->value;
    if (ev->kind == EN1_EV_AUDIO) w->audio = ev->value;
    if (!s) return;
    switch (ev->kind) {
        case EN1_EV_KEY:    if (en1_screen_shown()) aap_session_send_key(s, (uint32_t)ev->value); break;
        case EN1_EV_ROTARY: if (en1_screen_shown()) aap_session_send_rotary(s, ev->value); break;
        case EN1_EV_AUDIO:  aap_session_send_audio_focus(s, ev->value != 0); break;
        case EN1_EV_NIGHT:  aap_session_set_night_mode(s, ev->value != 0); break;
    }
}

/* One session from the first byte to the end. Takes over fd. */
static end_t run_session(int fd, int adopted, wishes_t *w, int64_t stop_at, int64_t *ran_ms) {
    end_t end = END_STOPPED;
    focus_t focus = { .told = 1 }; /* micro_aap asks for the picture on its own at the start */
    int64_t t0 = en1_now_ms(), running_since = 0;
    int last_state = -1;

    en1_crash_mark("session");

    *ran_ms = 0;
    aap_session_t *s = aap_session_create(fd);
    if (!s) {
        fprintf(stderr, "[en1_aa] aap_session_create failed\n");
        close(fd);
        return END_DEAD;
    }
    if (w->night >= 0) aap_session_set_night_mode(s, w->night != 0);

    while (g_running) {
        struct pollfd p[2] = { { .fd = fd, .events = POLLIN }, { .fd = en1_wake_fd(), .events = POLLIN } };
        int64_t now = en1_now_ms();
        int pr = poll(p, 2, 100);
        if (pr > 0 && p[1].revents) en1_wake_drain();
        if (g_vis_req >= 0) {
            int want = (int)g_vis_req;
            g_vis_req = -1;
            en1_screen_want(want);
        }
        if (pr > 0 && (p[0].revents & POLLIN)) {
            if (!aap_session_process_incoming(s)) {
                printf("[en1_aa] transport closed or session error\n");
                end = END_CLOSED;
                break;
            }
        } else if (pr > 0 && (p[0].revents & (POLLHUP | POLLERR | POLLNVAL))) {
            printf("[en1_aa] transport hangup/error\n");
            end = END_CLOSED;
            break;
        }
        aap_session_tick(s);

        now = en1_now_ms();
        int st = (int)aap_session_get_state(s);
        if (st != last_state) {
            printf("[en1_aa] state=%d (%s) NALs=%lu bytes=%lu\n",
                   st, aap_session_get_status_message(s),
                   aap_video_get_nal_count(), aap_video_get_nal_bytes());
            last_state = st;
            en1_crash_state(st);
            en1_ctl_set_state(st);
        }
        /* micro_aap only notes the end (goodbye, silence, no decoder). Nobody else ends the loop. */
        if (st == AAP_SESSION_STATE_DISCONNECTED || st == AAP_SESSION_STATE_ERROR) {
            end = END_DEAD;
            break;
        }
        if (st == AAP_SESSION_STATE_RUNNING) {
            if (!running_since) {
                running_since = now;
                if (!w->audio) aap_session_send_audio_focus(s, false); /* micro_aap takes it only from now on */
            }
            step_focus(s, &focus, now);
        } else {
            int login = st < AAP_SESSION_STATE_SERVICE_DISCOVERY;
            int64_t limit = login ? (adopted ? LOGIN_OLD_MS : LOGIN_MS) : START_MS;
            if (!running_since && now - t0 > limit) {
                printf("[en1_aa] the phone does not go on (state=%d after %d s)\n", st, (int)((now - t0) / 1000));
                end = END_DEAD;
                break;
            }
        }
        en1_event_t ev;
        while (en1_event_pop(&ev)) run_event(s, &ev, w);
        if (stop_at > 0 && now >= stop_at) { g_running = 0; break; }
    }
    if (running_since) *ran_ms = en1_now_ms() - running_since + 1; /* never 0 when there was a picture */
    aap_video_global_hold(0);
    en1_ctl_set_state(-1);
    aap_microphone_global_stop(); /* its thread uses the session */
    aap_session_destroy(s); /* closes fd */
    return end;
}

/* Keys for a session that is not there are dropped, wishes are kept. */
static void drop_events(wishes_t *w) {
    en1_event_t ev;
    while (en1_event_pop(&ev)) run_event(NULL, &ev, w);
}

/* Sleep that ends early when the program is to stop. */
static void nap(int ms, wishes_t *w) {
    int64_t end = en1_now_ms() + ms;
    while (g_running && en1_now_ms() < end) {
        struct pollfd p = { .fd = en1_wake_fd(), .events = POLLIN };
        if (poll(&p, 1, 100) > 0) en1_wake_drain();
        if (g_vis_req >= 0) { int want = (int)g_vis_req; g_vis_req = -1; en1_screen_want(want); }
        drop_events(w);
    }
}

int main(int argc, char **argv) {
    const char *tcp_target = NULL;
    const char *dev_path = NULL;
    const char *ctl_path = NULL;
    int use_usb = 0;
    int reconnect = 0;
    int bad = 0;
    const char *pid_file = NULL;
    const char *log_file = NULL;
    int max_sec = 0;
    int menu_mode = EN1_MENU_HIDE;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--tcp") && i + 1 < argc) tcp_target = argv[++i];
        else if (!strcmp(argv[i], "--dev") && i + 1 < argc) dev_path = argv[++i];
        else if (!strcmp(argv[i], "--usb")) use_usb = 1;
        else if (!strcmp(argv[i], "--reconnect")) reconnect = 1;
        else if (!strcmp(argv[i], "--background")) g_vis_req = 0;
        else if (!strcmp(argv[i], "--ctl") && i + 1 < argc) ctl_path = argv[++i];
        else if (!strcmp(argv[i], "--menu") && i + 1 < argc) {
            i++;
            if (!strcmp(argv[i], "home")) menu_mode = EN1_MENU_HOME;
            else if (strcmp(argv[i], "hide")) bad = 1;
        }
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) max_sec = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--daemon") && i + 2 < argc) { pid_file = argv[++i]; log_file = argv[++i]; }
        else { fprintf(stderr, "[en1_aa] unknown option %s\n", argv[i]); bad = 1; }
    }
    if (bad || (!tcp_target && !dev_path && !use_usb)) {
        fprintf(stderr,
                "Usage: en1_aa --usb | --tcp <ip>:5277 | --dev /dev/vport0p6\n"
                "  --reconnect          wait for the phone and start again after the session ends\n"
                "  --background         start without taking the screen (SIGUSR1 or \"show\" brings it up)\n"
                "  --menu hide|home     MENU: iDrive at once (default) | Android Auto home, twice = iDrive\n"
                "  --ctl <path>         control socket, see en1_aa_ctl.h\n"
                "  --seconds <n>        stop after n seconds\n"
                "  --daemon <pid> <log> run in the background\n");
        return 2;
    }

    if (pid_file && log_file) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid > 0) {
            FILE *pf = fopen(pid_file, "w");
            if (pf) { fprintf(pf, "%d\n", (int)pid); fclose(pf); }
            return 0;
        }
        setsid();
        /* Close all inherited fds (especially en1_devd pipe/virtio-serial fds!) */
        for (int k = 3; k < 256; k++) close(k);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); if (dn > 0) close(dn); }
        int lf = open(log_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    }

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    en1_crash_install("en1_aa");
    if (en1_state_init() != 0) { perror("[en1_aa] pipe"); return 1; }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGUSR1, on_usr1);
    signal(SIGUSR2, on_usr2);
    signal(SIGPIPE, SIG_IGN);
    if (g_vis_req == 0) { g_vis_req = -1; en1_screen_want(0); }

    if (ctl_path && !en1_ctl_start(ctl_path)) return 1;
    en1_input_start(menu_mode);

    int64_t stop_at = max_sec > 0 ? en1_now_ms() + (int64_t)max_sec * 1000 : 0;
    wishes_t wishes = { .night = -1, .audio = 1 };
    int64_t gone_since = 0;
    int wait_ms = 2000;
    int rc = 1, told_waiting = 0, second_try = 0;
    en1_crash_mark("startup");
    while (g_running) {
        en1_crash_mark("connecting");
        int fd = use_usb ? en1_usb_aoa_open(&g_running) : (tcp_target ? open_tcp(tcp_target) : open_dev(dev_path));
        if (fd >= 0) {
            int adopted = use_usb && en1_usb_aoa_was_adopted();
            int64_t ran_ms = 0;
            told_waiting = 0;
            gone_since = 0;
            drop_events(&wishes);
            end_t end = run_session(fd, adopted, &wishes, stop_at, &ran_ms);
            printf("[en1_aa] stopping: NALs=%lu bytes=%lu\n",
                   aap_video_get_nal_count(), aap_video_get_nal_bytes());
            if (use_usb) en1_usb_aoa_close(end == END_DEAD);
            rc = (ran_ms > 0 || end == END_STOPPED) ? 0 : 1;
            /* A phone that sat in an old session was reset now. It deserves one more try. */
            if (!reconnect) {
                if (!(adopted && end == END_DEAD && ran_ms == 0 && !second_try)) break;
                second_try = 1;
            }
            wait_ms = ran_ms >= SETTLED_MS ? 2000 : (wait_ms < 30000 ? wait_ms * 2 : 60000);
            nap(wait_ms, &wishes);
        } else {
            if (!reconnect && !second_try) break;
            if (second_try && ++second_try > 5) break;
            if (!told_waiting) printf("[en1_aa] waiting for the phone\n");
            told_waiting = 1;
            en1_crash_mark("waiting");
            /* Right after a failed session the phone is often away for a moment. That is no fresh start. */
            if (!gone_since) gone_since = en1_now_ms();
            if (en1_now_ms() - gone_since >= GONE_MS) wait_ms = 2000;
            nap(2000, &wishes);
        }
        if (stop_at > 0 && en1_now_ms() >= stop_at) break;
    }
    g_running = 0;
    en1_input_stop();
    en1_ctl_stop();
    return rc;
}

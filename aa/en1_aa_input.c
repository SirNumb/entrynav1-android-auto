/* iDrive controller, read from BMW's vmostctl.
 *
 * vmostctl --reg-shadow=E5.01 only listens: iDrive still gets the same messages.
 *   E5.01.C10.C.<7 bytes>  knob:   [2] counter (FF = not valid) [3..4] position
 *   E5.01.C20.C.<7 bytes>  button: [2] counter (FF = not valid) [3] 1 = pressed [4] direction [5] group [6] bits
 */
#define _GNU_SOURCE
#include "en1_aa_input.h"
#include "en1_aa_state.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define KEY_HOME        3
#define KEY_BACK        4
#define KEY_DPAD_UP     19
#define KEY_DPAD_DOWN   20
#define KEY_DPAD_LEFT   21
#define KEY_DPAD_RIGHT  22
#define KEY_DPAD_CENTER 23

#define MENU_TWICE_MS   700
#define KNOB_JUMP       64    /* more steps than this at once: not the driver, take it as a new start */

static int g_run = 0;
static int g_menu_mode = EN1_MENU_HIDE;
static pthread_t g_thr;
static int g_thr_ok = 0;

/* "E5.01.<function>.<op>.<hex bytes>" -> function and bytes. */
static int parse_msg(const char *line, unsigned *fkt, uint8_t *b, int max) {
    const char *p = strcasestr(line, "e5.01.");
    unsigned op = 0;
    char hx[128] = {0};
    int n = 0;
    if (!p || sscanf(p + 6, "%x.%x.%127s", fkt, &op, hx) != 3) return 0;
    while (n < max && hx[n * 2] && hx[n * 2 + 1]) {
        unsigned v = 0;
        if (sscanf(hx + n * 2, "%2x", &v) != 1) break;
        b[n++] = (uint8_t)v;
    }
    return n;
}

static void menu_pressed(en1_input_state_t *st, int64_t now_ms) {
    if (st->menu_mode == EN1_MENU_HOME &&
        !(st->menu_ms > 0 && now_ms - st->menu_ms <= MENU_TWICE_MS)) {
        st->menu_ms = now_ms;
        en1_event_push(EN1_EV_KEY, KEY_HOME);
        return;
    }
    st->menu_ms = 0;
    en1_screen_want(0); /* sound and navigation go on */
}

void en1_input_controller_line(en1_input_state_t *st, const char *line, int shown, int64_t now_ms) {
    unsigned fkt = 0;
    uint8_t b[8] = {0};
    int n = parse_msg(line, &fkt, b, 8);
    if (fkt == 0xC10 && n >= 5) {
        if (b[2] == 0xFF) { st->have_pos = 0; return; }
        uint16_t pos = (uint16_t)((b[3] << 8) | b[4]);
        int fresh = !st->have_pos;
        int delta = (int16_t)(uint16_t)(pos - st->last_pos);
        st->last_pos = pos;
        st->have_pos = 1;
        if (!fresh && shown && delta != 0 && delta >= -KNOB_JUMP && delta <= KNOB_JUMP)
            en1_event_push(EN1_EV_ROTARY, delta);
    } else if (fkt == 0xC20 && n >= 7 && b[3] == 1 && b[2] != 0xFF) {
        int dir = b[4], group = b[5], bits = b[6];
        if (!shown) return; /* iDrive has the screen, so the controller belongs to iDrive */
        if (group == 0x1E && (bits & 0x01)) en1_event_push(EN1_EV_KEY, KEY_DPAD_CENTER);
        else if (group == 0x1D && dir == 1) en1_event_push(EN1_EV_KEY, KEY_DPAD_UP);
        else if (group == 0x1D && dir == 4) en1_event_push(EN1_EV_KEY, KEY_DPAD_DOWN);
        else if (group == 0x1D && dir == 8) en1_event_push(EN1_EV_KEY, KEY_DPAD_LEFT);
        else if (group == 0x1D && dir == 2) en1_event_push(EN1_EV_KEY, KEY_DPAD_RIGHT);
        else if (group == 0x00 && (bits & 0x02)) en1_event_push(EN1_EV_KEY, KEY_BACK);
        else if (group == 0x00 && (bits & 0x01)) menu_pressed(st, now_ms);
    }
}

/* Starts vmostctl on a terminal of its own, so that it writes each line at once. */
static pid_t start_vmostctl(const char *bin, int *out_fd) {
    char sname[128] = {0};
    int pfd[2] = {-1, -1};
    int mfd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    int use_pty = mfd >= 0 && grantpt(mfd) == 0 && unlockpt(mfd) == 0 &&
                  ptsname_r(mfd, sname, sizeof(sname)) == 0;
    if (!use_pty) {
        if (mfd >= 0) close(mfd);
        if (pipe2(pfd, O_CLOEXEC) != 0) return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {
        /* Only async-signal-safe calls here: other threads were running. */
        setsid();
        int fd = use_pty ? open(sname, O_RDWR) : pfd[1];
        if (fd >= 0) {
            if (use_pty) dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
        }
        /* The phone's USB device and the sound must not stay open in here. */
        for (int k = 3; k < 256; k++) close(k);
        signal(SIGPIPE, SIG_DFL);
        execl(bin, "vmostctl", "--reg-shadow=E5.01", "-w", "3600", (char *)NULL);
        _exit(127);
    }
    if (!use_pty) close(pfd[1]);
    int rfd = use_pty ? mfd : pfd[0];
    if (pid < 0) { close(rfd); return -1; }
    *out_fd = rfd;
    return pid;
}

static void stop_child(pid_t pid) {
    kill(pid, SIGTERM);
    for (int i = 0; i < 20; i++) {
        if (waitpid(pid, NULL, WNOHANG) != 0) return;
        usleep(50000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

static int running(void) { return __atomic_load_n(&g_run, __ATOMIC_RELAXED); }

static void read_lines(int rfd, en1_input_state_t *st) {
    char rbuf[512], line[512];
    int pos = 0;
    while (running()) {
        struct pollfd pfd = { .fd = rfd, .events = POLLIN };
        int pr = poll(&pfd, 1, 200);
        if (pr == 0 || (pr < 0 && errno == EINTR)) continue;
        ssize_t r = read(rfd, rbuf, sizeof(rbuf));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return;
        for (ssize_t k = 0; k < r; k++) {
            char ch = rbuf[k];
            if (ch == '\r') continue;
            if (ch != '\n') { if (pos < (int)sizeof(line) - 1) line[pos++] = ch; continue; }
            line[pos] = 0;
            pos = 0;
            en1_input_controller_line(st, line, en1_screen_shown(), en1_now_ms());
        }
    }
}

static void *vmost_thread(void *arg) {
    (void)arg;
    const char *bin = getenv("EN1_VMOSTCTL");
    en1_input_state_t st;
    int wait_ms = 200;
    memset(&st, 0, sizeof(st));
    st.menu_mode = g_menu_mode;
    if (!bin || !*bin) bin = "/usr/bin/vmostctl";

    while (running()) {
        int rfd = -1;
        int64_t t0 = en1_now_ms();
        pid_t pid = start_vmostctl(bin, &rfd);
        if (pid > 0) {
            read_lines(rfd, &st);
            close(rfd);
            stop_child(pid);
        }
        if (!running()) break;
        /* vmostctl ends every hour and is started again at once. When it cannot run at all, the pause
         * grows, so that it does not start process after process for the whole drive. */
        if (en1_now_ms() - t0 >= 5000) { wait_ms = 200; continue; }
        if (wait_ms == 200) printf("[en1_aa] %s ended early, trying again\n", bin);
        wait_ms = wait_ms < 15000 ? wait_ms * 2 : 30000;
        for (int w = 0; w < wait_ms && running(); w += 100) usleep(100000);
    }
    return NULL;
}

int en1_input_start(int menu_mode) {
    g_menu_mode = menu_mode;
    __atomic_store_n(&g_run, 1, __ATOMIC_RELAXED);
    g_thr_ok = pthread_create(&g_thr, NULL, vmost_thread, NULL) == 0;
    if (!g_thr_ok) fprintf(stderr, "[en1_aa] no thread for the controller\n");
    return g_thr_ok;
}

void en1_input_stop(void) {
    __atomic_store_n(&g_run, 0, __ATOMIC_RELAXED);
    if (g_thr_ok) pthread_join(g_thr, NULL);
    g_thr_ok = 0;
}

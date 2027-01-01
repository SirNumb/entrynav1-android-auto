/* Local control socket, see en1_aa_ctl.h. */
#define _GNU_SOURCE
#include "en1_aa_ctl.h"
#include "en1_aa_state.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define MAX_CLIENTS 8

typedef struct {
    int fd;
    size_t len;
    char buf[128];
} client_t;

static int g_run = 0;
static int g_state = -1;
static int g_srv = -1;
static pthread_t g_thr;
static struct sockaddr_un g_addr;

void en1_ctl_set_state(int session_state) { __atomic_store_n(&g_state, session_state, __ATOMIC_RELAXED); }

static int on_off(const char *s) { return !strcmp(s, "on") ? 1 : !strcmp(s, "off") ? 0 : -1; }

void en1_ctl_command(const char *line, char *answer, size_t sz) {
    char cmd[16] = {0}, arg[16] = {0}, extra = 0;
    int n = sscanf(line, "%15s %15s %c", cmd, arg, &extra);
    int sw = on_off(arg), val = 0, ok = 1;
    char tail = 0;
    if (n == 1 && !strcmp(cmd, "show")) en1_screen_want(1);
    else if (n == 1 && !strcmp(cmd, "hide")) en1_screen_want(0);
    else if (n == 1 && !strcmp(cmd, "status")) {
        snprintf(answer, sz, "shown=%d wanted=%d car=%d state=%d\n", en1_screen_shown(), en1_screen_wanted(),
                 en1_screen_car_needs(), __atomic_load_n(&g_state, __ATOMIC_RELAXED));
        return;
    }
    else if (n == 2 && !strcmp(cmd, "car") && sw >= 0) en1_screen_car(sw);
    else if (n == 2 && !strcmp(cmd, "night") && sw >= 0) ok = en1_event_push(EN1_EV_NIGHT, sw);
    else if (n == 2 && !strcmp(cmd, "audio") && sw >= 0) ok = en1_event_push(EN1_EV_AUDIO, sw);
    else if (n == 2 && !strcmp(cmd, "key") && sscanf(arg, "%d%c", &val, &tail) == 1 && val > 0 && val < 0x20000)
        ok = en1_event_push(EN1_EV_KEY, val);
    else if (n == 2 && !strcmp(cmd, "rotary") && sscanf(arg, "%d%c", &val, &tail) == 1 && val != 0 && val >= -64 && val <= 64)
        ok = en1_event_push(EN1_EV_ROTARY, val);
    else {
        snprintf(answer, sz, "err unknown command\n");
        return;
    }
    snprintf(answer, sz, ok ? "ok\n" : "err busy\n");
}

/* 0 = close this client. */
static int serve(client_t *c) {
    ssize_t r = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);
    if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 1;
    if (r <= 0) return 0;
    c->len += (size_t)r;
    c->buf[c->len] = 0;
    char *nl;
    while ((nl = strchr(c->buf, '\n')) != NULL) {
        char answer[96];
        *nl = 0;
        en1_ctl_command(c->buf, answer, sizeof(answer));
        size_t used = (size_t)(nl + 1 - c->buf);
        c->len -= used;
        memmove(c->buf, nl + 1, c->len + 1);
        /* Never wait for a client that does not read: the next command may be about the camera. */
        if (send(c->fd, answer, strlen(answer), MSG_NOSIGNAL | MSG_DONTWAIT) < 0) return 0;
    }
    return c->len < sizeof(c->buf) - 1; /* a line that long is no command */
}

static void *ctl_thread(void *arg) {
    client_t cl[MAX_CLIENTS];
    int n = 0;
    (void)arg;
    while (__atomic_load_n(&g_run, __ATOMIC_RELAXED)) {
        struct pollfd p[MAX_CLIENTS + 1];
        for (int i = 0; i < n; i++) { p[i].fd = cl[i].fd; p[i].events = POLLIN; p[i].revents = 0; }
        p[n].fd = g_srv;
        p[n].events = POLLIN;
        p[n].revents = 0;
        if (poll(p, (nfds_t)n + 1, 200) <= 0) continue;
        int fresh = (p[n].revents & POLLIN) != 0;
        for (int i = n - 1; i >= 0; i--) {
            if (p[i].revents && !serve(&cl[i])) {
                close(cl[i].fd);
                cl[i] = cl[--n];
            }
        }
        if (fresh) {
            int fd = accept4(g_srv, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0 && n == MAX_CLIENTS) {
                /* The oldest one goes: a forgotten connection must not lock out the camera. */
                close(cl[0].fd);
                memmove(&cl[0], &cl[1], sizeof(cl[0]) * (MAX_CLIENTS - 1));
                n--;
            }
            if (fd >= 0) { memset(&cl[n], 0, sizeof(cl[n])); cl[n++].fd = fd; }
        }
    }
    while (n > 0) close(cl[--n].fd);
    return NULL;
}

int en1_ctl_start(const char *path) {
    struct stat sb;
    memset(&g_addr, 0, sizeof(g_addr));
    g_addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(g_addr.sun_path)) { fprintf(stderr, "[en1_aa] --ctl: path too long\n"); return 0; }
    strcpy(g_addr.sun_path, path);
    /* Remove only what an earlier run left, never a normal file. */
    if (lstat(path, &sb) == 0 && S_ISSOCK(sb.st_mode)) unlink(path);
    g_srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (g_srv < 0) { perror("[en1_aa] --ctl socket"); return 0; }
    mode_t old = umask(0177);
    int ok = bind(g_srv, (struct sockaddr *)&g_addr, sizeof(g_addr)) == 0;
    umask(old);
    if (ok) ok = listen(g_srv, 4) == 0;
    g_run = 1;
    if (ok) ok = pthread_create(&g_thr, NULL, ctl_thread, NULL) == 0;
    if (!ok) {
        fprintf(stderr, "[en1_aa] --ctl %s failed: %s\n", path, strerror(errno));
        close(g_srv);
        g_srv = -1;
        return 0;
    }
    printf("[en1_aa] control socket %s\n", path);
    return 1;
}

void en1_ctl_stop(void) {
    if (g_srv < 0) return;
    __atomic_store_n(&g_run, 0, __ATOMIC_RELAXED);
    pthread_join(g_thr, NULL);
    close(g_srv);
    g_srv = -1;
    unlink(g_addr.sun_path);
}

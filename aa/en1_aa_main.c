/* Native HU_ENTRYNAV Android Auto client (en1_aa).
 * Pure C + mbedTLS 3.6.3 + nanopb + micro_aap — zero Qt, zero Boost, zero OpenSSL.
 * Exact verified Tegra 2 ABI: ARMv7 Cortex-A9 VFPv3-D16 (no NEON), glibc 2.15, hard-float.
 *
 * Transport (identical bytes end-to-end!):
 *   en1_aa --tcp <ip>:5277      (real EntryNav1 car or QEMU with TCP/IP)
 *   en1_aa --dev /dev/vport0p6  (QEMU dev bench bridged straight to host adb 127.0.0.1:5277)
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "aap_session.h"

extern unsigned long aap_video_get_nal_count(void);
extern unsigned long aap_video_get_nal_bytes(void);
extern void aap_video_global_set_visible(int v);
extern int en1_usb_aoa_open(void);
extern void en1_usb_aoa_close(void);

static volatile int g_running = 1;
static volatile sig_atomic_t g_aa_visible = 1;
static volatile sig_atomic_t g_vis_req = -1; /* 1=show, 0=hide, -1=none */
static aap_session_t *g_session = NULL;
static pid_t g_vmost_pid = -1;
static int g_have_pos = 0;
static uint16_t g_last_pos = 0;

static void on_sig(int s) { (void)s; g_running = 0; }
static void on_usr1(int s) { (void)s; g_vis_req = 1; } /* Instant bring-to-front */
static void on_usr2(int s) { (void)s; g_vis_req = 0; } /* Hide to background (keep nav & audio alive) */

/* Forward real BMW vmostd 0xE5.01 iDrive rotary/button events into Android Auto Input channel.
 * Auto-respawns vmostctl when its -w 3600 window expires so long drives never lose controls. */
static void *vmost_input_thread(void *arg) {
    (void)arg;
    while (g_running) {
        int mfd = posix_openpt(O_RDWR | O_NOCTTY);
        int use_pty = (mfd >= 0 && grantpt(mfd) == 0 && unlockpt(mfd) == 0);
        int pfd[2] = {-1, -1};
        char sname[128] = {0};
        if (use_pty && ptsname_r(mfd, sname, sizeof(sname)) != 0) use_pty = 0;
        if (!use_pty) {
            if (mfd >= 0) { close(mfd); mfd = -1; }
            if (pipe(pfd) != 0) { usleep(200000); continue; }
        }
        pid_t pid = fork();
        if (pid == 0) {
            if (use_pty) {
                close(mfd); setsid();
                int sfd = open(sname, O_RDWR);
                if (sfd >= 0) { dup2(sfd, 0); dup2(sfd, 1); dup2(sfd, 2); if (sfd > 2) close(sfd); }
            } else {
                close(pfd[0]); dup2(pfd[1], 1); dup2(pfd[1], 2); close(pfd[1]);
            }
            execl("/usr/bin/vmostctl", "vmostctl", "--reg-shadow=E5.01", "-w", "3600", (char *)NULL);
            _exit(127);
        }
        int rfd = use_pty ? mfd : pfd[0];
        if (!use_pty) close(pfd[1]);
        g_vmost_pid = pid;

        char rbuf[512];
        char line[512];
        int pos = 0;
        while (g_running) {
            ssize_t r = read(rfd, rbuf, sizeof(rbuf));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            for (ssize_t k = 0; k < r; k++) {
                char ch = rbuf[k];
                if (ch == '\r') continue;
                if (ch != '\n') { if (pos < (int)sizeof(line) - 1) line[pos++] = ch; continue; }
                line[pos] = 0; pos = 0;
                char *p = strcasestr(line, "e5.01.");
                if (!p || !g_session) continue;
                unsigned int fid = 0, op = 0;
                char hx[128] = {0};
                if (sscanf(p + 6, "%x.%x.%127s", &fid, &op, hx) >= 3) {
                    unsigned int b[8] = {0};
                    int nb = 0;
                    for (int i = 0; hx[i * 2] && hx[i * 2 + 1] && nb < 8; i++) {
                        unsigned int v = 0;
                        if (sscanf(hx + i * 2, "%2x", &v) != 1) break;
                        b[nb++] = v;
                    }
                    if (fid == 0xC10 && nb >= 5) {
                        uint16_t cur = (uint16_t)((b[3] << 8) | b[4]);
                        if (g_have_pos && g_aa_visible) {
                            int16_t delta = (int16_t)(cur - g_last_pos);
                            if (delta != 0) aap_session_send_rotary(g_session, delta > 0 ? 1 : -1);
                        }
                        g_last_pos = cur; g_have_pos = 1;
                    } else if (fid == 0xC20 && nb >= 7 && b[3] == 1) {
                        int dir = b[4], field = b[5], bits = b[6];
                        if (!g_aa_visible) continue; /* While in background, all iDrive clicks go to BMW HmiMain3D */
                        if (field == 0x1E && (bits & 0x01))      aap_session_send_key(g_session, 23); /* DPAD_CENTER */
                        else if (field == 0x1D && dir == 1)      aap_session_send_key(g_session, 19); /* DPAD_UP */
                        else if (field == 0x1D && dir == 4)      aap_session_send_key(g_session, 20); /* DPAD_DOWN */
                        else if (field == 0x1D && dir == 8)      aap_session_send_key(g_session, 21); /* DPAD_LEFT */
                        else if (field == 0x1D && dir == 2)      aap_session_send_key(g_session, 22); /* DPAD_RIGHT */
                        else if (field == 0x00 && (bits & 0x02)) aap_session_send_key(g_session, 4);  /* BACK */
                        else if (field == 0x00 && (bits & 0x01)) { g_vis_req = 0; }                   /* MENU -> background (keep AA alive!) */
                    }
                }
            }
        }
        close(rfd);
        if (g_vmost_pid > 0) {
            kill(g_vmost_pid, SIGTERM);
            waitpid(g_vmost_pid, NULL, 0);
            g_vmost_pid = -1;
        }
        if (g_running) usleep(200000);
    }
    return NULL;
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
    } else {
        strncpy(host, hostport, sizeof(host) - 1);
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &a.sin_addr) <= 0) { close(fd); return -1; }
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        fprintf(stderr, "[en1_aa] connect %s:%d failed: %s\n", host, port, strerror(errno));
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    printf("[en1_aa] connected TCP %s:%d (fd=%d)\n", host, port, fd);
    return fd;
}

static int open_dev(const char *path) {
    int fd = open(path, O_RDWR | O_NOCTTY);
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

int main(int argc, char **argv) {
    const char *tcp_target = NULL;
    const char *dev_path = NULL;
    int use_usb = 0;
    const char *pid_file = NULL;
    const char *log_file = NULL;
    int max_sec = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--tcp") && i + 1 < argc) tcp_target = argv[++i];
        else if (!strcmp(argv[i], "--dev") && i + 1 < argc) dev_path = argv[++i];
        else if (!strcmp(argv[i], "--usb")) use_usb = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) max_sec = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--daemon") && i + 2 < argc) { pid_file = argv[++i]; log_file = argv[++i]; }
    }
    if (!tcp_target && !dev_path && !use_usb) {
        fprintf(stderr, "Usage: en1_aa --usb | --tcp <ip>:5277 | --dev /dev/vport0p6 [--seconds N] [--daemon <pid> <log>]\n");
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
        int lf = open(log_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGUSR1, on_usr1);
    signal(SIGUSR2, on_usr2);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    fprintf(stderr, "[en1_aa] step 1: opening stream\n");
    int fd = use_usb ? en1_usb_aoa_open() : (tcp_target ? open_tcp(tcp_target) : open_dev(dev_path));
    if (fd < 0) return 1;

    fprintf(stderr, "[en1_aa] step 2: aap_session_create(fd=%d)\n", fd);
    g_session = aap_session_create(fd);
    fprintf(stderr, "[en1_aa] step 3: g_session=%p\n", (void *)g_session);
    if (!g_session) {
        fprintf(stderr, "[en1_aa] aap_session_create failed\n");
        close(fd);
        return 1;
    }

    pthread_t vt;
    pthread_create(&vt, NULL, vmost_input_thread, NULL);

    time_t t0 = time(NULL);
    int last_state = -1;
    while (g_running) {
        if (g_vis_req >= 0) {
            int want = (int)g_vis_req;
            g_vis_req = -1;
            g_aa_visible = want;
            aap_video_global_set_visible(want);
            aap_session_request_video_focus(g_session, want != 0);
            printf("[en1_aa] %s\n", want ? "resumed to foreground (VideoFocus=PROJECTED, 0ms)" : "hidden to background (VideoFocus=NATIVE, audio & nav still live)");
            fflush(stdout);
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 100);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            if (!aap_session_process_incoming(g_session)) {
                printf("[en1_aa] transport closed or session error\n");
                break;
            }
        } else if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR))) {
            printf("[en1_aa] transport hangup/error\n");
            break;
        }
        aap_session_tick(g_session);
        int st = (int)aap_session_get_state(g_session);
        if (st != last_state) {
            printf("[en1_aa] state=%d (%s) NALs=%lu bytes=%lu\n",
                   st, aap_session_get_status_message(g_session),
                   aap_video_get_nal_count(), aap_video_get_nal_bytes());
            fflush(stdout);
            last_state = st;
        }
        if (max_sec > 0 && (int)(time(NULL) - t0) >= max_sec) break;
    }

    printf("[en1_aa] stopping: NALs=%lu bytes=%lu\n",
           aap_video_get_nal_count(), aap_video_get_nal_bytes());
    g_running = 0;
    if (g_vmost_pid > 0) kill(g_vmost_pid, SIGTERM);
    pthread_join(vt, NULL);
    aap_session_destroy(g_session);
    g_session = NULL;
    if (use_usb) en1_usb_aoa_close();
    return 0;
}

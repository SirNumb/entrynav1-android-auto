/* Native BMW EntryNav1 menu launcher for Android Auto (en1_aa_menu).
 * Connects straight to BMW's real dlt-daemon (127.0.0.1:3490) and watches
 * HmiMain3D's genuine activity state transitions:
 *   default (--services): "Starting activity COnlineActivitySelection" (state 725 = BMW Services)
 *   --mm:            "Starting activity CMultimediaActivitySelection" (state 617 = Multimedia menu / MEDIA button)
 *   --aux:           "Starting activity CMultimediaActivity_CID_CT_CDMM_EX_AUX_HU" (state 1997 = Multimedia -> AUX front)
 *   --both:          also watches the BMW Services one
 * Everything after "--" goes to en1_aa, for example on a real unit:
 *   en1_aa_menu -- --usb --reconnect
 * Without it en1_aa gets the QEMU port (--dev).
 * Flushes DLT's startup history buffer during the first 1s after connecting so it
 * only triggers on live iDrive clicks.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "en1_crash.h"

#ifndef EN1_DLT_PORT
#define EN1_DLT_PORT 3490
#endif
#ifndef EN1_AA_FILES
#define EN1_AA_FILES "/tmp/en1_aa" /* + .pid, .log */
#endif

static volatile int g_running = 1;
static pid_t g_child = -1;
static int64_t g_child_ms = 0; /* when it was started */
static char **g_aa_args = NULL; /* after "--", NULL-terminated */

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_sig(int s) {
    (void)s;
    g_running = 0;
    if (g_child > 0) kill(g_child, SIGTERM);
}

static int find_aa_dev(char *out, size_t sz) {
    const char *env = getenv("EN1_AA_DEV");
    if (env && *env) {
        strncpy(out, env, sz - 1);
        out[sz - 1] = 0;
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
            if (strcmp(name, "en1.aa") == 0) {
                fclose(f);
                closedir(d);
                snprintf(out, sz, "/dev/%s", de->d_name);
                return 1;
            }
        }
        fclose(f);
    }
    closedir(d);
    return 0;
}

static const char *find_aa_bin(void) {
    static const char *const kBins[] = { "/tmp/en1_aa", "/usr/bin/en1_aa", "/tmp/en1_aa_hw", "/usr/bin/en1_aa_hw" };
    const char *env = getenv("EN1_AA_BIN");
    if (env && *env) return access(env, X_OK) == 0 ? env : NULL;
    for (size_t i = 0; i < sizeof(kBins) / sizeof(kBins[0]); i++)
        if (access(kBins[i], X_OK) == 0) return kBins[i];
    return NULL;
}

/* A pid file can be older than the last restart, and its number may belong to any program now. */
static int is_en1_aa(int pid) {
    char path[64], cmd[256] = {0};
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(cmd, 1, sizeof(cmd) - 1, f);
    fclose(f);
    return n > 0 && strstr(cmd, "en1_aa") != NULL && strstr(cmd, "en1_aa_menu") == NULL;
}

static int connect_dlt(void) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(EN1_DLT_PORT);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void launch_aa(const char *aa_dev) {
    /* If Android Auto is already running in the background, bring it straight to front (SIGUSR1, 0ms)! */
    if (g_child > 0) {
        /* Right after the start it does not listen yet, and the signal would end it. It comes up anyway. */
        if (now_ms() - g_child_ms >= 2000) {
            kill(g_child, SIGUSR1);
            printf("[en1_menu] en1_aa runs (pid=%d) -> sent SIGUSR1 to show it\n", (int)g_child);
        }
        return;
    }
    FILE *pf = fopen(EN1_AA_FILES ".pid", "r");
    if (pf) {
        int existing = 0;
        int got = fscanf(pf, "%d", &existing) == 1;
        fclose(pf);
        if (got && existing > 1 && is_en1_aa(existing) && kill(existing, SIGUSR1) == 0) {
            printf("[en1_menu] en1_aa already live (pid=%d) -> sent SIGUSR1 to show immediately\n", existing);
            return;
        }
    }
    const char *bin = find_aa_bin();
    if (!bin) {
        fprintf(stderr, "[en1_menu] en1_aa binary not found!\n");
        return;
    }

    char *args[32] = { (char *)bin };
    int n = 1;
    if (g_aa_args) {
        while (g_aa_args[n - 1] && n < 31) { args[n] = g_aa_args[n - 1]; n++; }
    } else {
        args[n++] = (char *)"--dev";
        args[n++] = (char *)aa_dev;
    }
    args[n] = NULL;
    printf("[en1_menu] menu entry clicked -> launching %s %s\n", bin, g_aa_args ? "with its own options" : aa_dev);
    pid_t pid = fork();
    if (pid == 0) {
        for (int k = 3; k < 256; k++) close(k);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); if (dn > 0) close(dn); }
        int lf = open(EN1_AA_FILES ".log", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
        execv(bin, args);
        _exit(127);
    }
    if (pid > 0) {
        g_child = pid;
        g_child_ms = now_ms();
        FILE *wp = fopen(EN1_AA_FILES ".pid", "w");
        if (wp) { fprintf(wp, "%d\n", (int)pid); fclose(wp); }
    }
}

/* Simple byte-stream substring matcher (works across raw DLT binary frames without parsing overhead) */
static int feed_match(const char *needle, size_t nlen, size_t *pos, const unsigned char *buf, ssize_t len) {
    for (ssize_t i = 0; i < len; i++) {
        unsigned char c = buf[i];
        if (c == (unsigned char)needle[*pos]) {
            (*pos)++;
            if (*pos == nlen) {
                *pos = 0;
                return 1;
            }
        } else {
            *pos = (c == (unsigned char)needle[0]) ? 1 : 0;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *pid_file = NULL;
    const char *log_file = NULL;
    int mode_aux = 0;
    int mode_services = 1; /* default: click visible "Android Auto" menu entry (state 725, formerly BMW Services) */
    int also_services = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { g_aa_args = &argv[i + 1]; break; }
        if (!strcmp(argv[i], "--daemon") && i + 2 < argc) { pid_file = argv[++i]; log_file = argv[++i]; }
        else if (!strcmp(argv[i], "--aux")) { mode_aux = 1; mode_services = 0; }
        else if (!strcmp(argv[i], "--mm")) { mode_aux = 0; mode_services = 0; }
        else if (!strcmp(argv[i], "--services")) { mode_services = 1; mode_aux = 0; }
        else if (!strcmp(argv[i], "--both")) { also_services = 1; }
    }
    if (pid_file && log_file) {
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid > 0) {
            FILE *pf = fopen(pid_file, "w");
            if (pf) { fprintf(pf, "%d\n", (int)pid); fclose(pf); }
            return 0;
        }
        setsid();
        for (int k = 3; k < 256; k++) close(k);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); if (dn > 0) close(dn); }
        int lf = open(log_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    en1_crash_install("en1_aa_menu");
    en1_crash_mark("startup");

    char aa_dev[300] = "/dev/vport0p6";
    find_aa_dev(aa_dev, sizeof(aa_dev));
    const char *needle_main = mode_services
        ? "Starting activity COnlineActivitySelection"
        : (mode_aux
            ? "Starting activity CMultimediaActivity_CID_CT_CDMM_EX_AUX_HU"
            : "Starting activity CMultimediaActivitySelection");
    const char *label_main = mode_services
        ? "Android Auto (725)"
        : (mode_aux ? "Multimedia->AUX front (1997)" : "Multimedia (617)");
    const char *needle_svc = "Starting activity COnlineActivitySelection";
    size_t nlen_main = strlen(needle_main), nlen_svc = strlen(needle_svc);
    size_t mpos_main = 0, mpos_svc = 0;
    int64_t last_exit = -10000;
    printf("[en1_menu] watching BMW DLT (127.0.0.1:3490) for %s%s, aa_dev=%s\n",
           label_main, also_services ? " + BMW Services (725)" : "", aa_dev);

    while (g_running) {
        int fd = connect_dlt();
        if (fd < 0) {
            sleep(1);
            continue;
        }
        printf("[en1_menu] connected to dlt-daemon :3490 (flushing history)\n");
        en1_crash_mark("watching");
        int64_t conn_t = now_ms();
        mpos_main = 0; mpos_svc = 0;
        unsigned char buf[4096];
        while (g_running) {
            /* Reap finished en1_aa child */
            if (g_child > 0) {
                int st = 0;
                pid_t r = waitpid(g_child, &st, WNOHANG);
                if (r == g_child) {
                    printf("[en1_menu] en1_aa exited (pid=%d, status=%d) -> back to BMW menu\n",
                           (int)g_child, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
                    g_child = -1;
                    unlink(EN1_AA_FILES ".pid");
                    last_exit = now_ms();
                }
            }
            struct pollfd p = { .fd = fd, .events = POLLIN };
            if (poll(&p, 1, 500) <= 0) continue; /* so that a finished en1_aa is noticed without any log line */
            ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            int hit_main = feed_match(needle_main, nlen_main, &mpos_main, buf, n);
            int hit_svc = also_services && feed_match(needle_svc, nlen_svc, &mpos_svc, buf, n);
            /* Ignore DLT replay backlog for the first second after connecting */
            if (now_ms() - conn_t < 1000) continue;
            if (hit_main || hit_svc) {
                if (g_child > 0 || now_ms() - last_exit >= 2000) {
                    printf("[en1_menu] trigger=%s\n", hit_main ? label_main : "BMW Services (725)");
                    find_aa_dev(aa_dev, sizeof(aa_dev));
                    launch_aa(aa_dev);
                }
            }
        }
        close(fd);
        if (g_running) sleep(1);
    }
    if (g_child > 0) {
        kill(g_child, SIGTERM);
        waitpid(g_child, NULL, 0);
    }
    return 0;
}

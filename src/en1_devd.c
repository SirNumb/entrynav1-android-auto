/* Lightweight EntryNav1 dev daemon for real-time native app development.
 * Supports either:
 *   en1_devd --dev /dev/vport0p5   (virtio-serial chardev bridged by QEMU to host 127.0.0.1:9001)
 *   en1_devd [port] [--any]        (TCP socket, e.g. on real EntryNav1 or QEMU virtio-net)
 * There is no password and RUN has all rights, so the TCP socket only listens on 127.0.0.1. --any opens
 * it to the whole network: for a bench only, never in a car.
 * Protocol (line-oriented):
 *   PING\n                      -> PONG\n
 *   PUT <path> <len>\n<bytes>   -> OK <len>\n   (writes file atomically, chmod 0755)
 *   RUN <shell cmd>\n           -> streams combined stdout+stderr, then "\n[exit=N]\n"
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <pthread.h>

static ssize_t read_one(int fd, int is_sock, void *buf, size_t n) {
    return is_sock ? recv(fd, buf, n, 0) : read(fd, buf, n);
}

static void write_all(int fd, int is_sock, const void *p, size_t n) {
    const char *s = (const char *)p;
    while (n > 0) {
        ssize_t w = is_sock ? send(fd, s, n, MSG_NOSIGNAL) : write(fd, s, n);
        if (w <= 0) {
            if (w < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(1000); continue; }
            break;
        }
        s += w; n -= (size_t)w;
    }
}

static int read_line(int fd, int is_sock, char *buf, int max) {
    int n = 0;
    while (n < max - 1) {
        char c;
        ssize_t r = read_one(fd, is_sock, &c, 1);
        if (r <= 0) {
            if (r < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(1000); continue; }
            return -1;
        }
        if (c == '\r') continue;
        if (c == '\n') break;
        buf[n++] = c;
    }
    buf[n] = 0;
    return n;
}

static int handle_one_cmd(int fd, int is_sock) {
    char line[1024];
    if (read_line(fd, is_sock, line, sizeof(line)) < 0) return -1;
    if (!line[0]) return 0;

    if (!strcmp(line, "PING")) {
        write_all(fd, is_sock, "PONG\n", 5);
    } else if (!strncmp(line, "PUT ", 4)) {
        char path[512] = {0};
        long size = -1;
        if (sscanf(line + 4, "%511s %ld", path, &size) != 2 || size < 0 || size > 64 * 1024 * 1024) {
            write_all(fd, is_sock, "ERR bad args\n", 13);
        } else {
            char tmp[528];
            snprintf(tmp, sizeof(tmp), "%s.tmp", path);
            int f = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
            if (f < 0) {
                char msg[128]; int m = snprintf(msg, sizeof(msg), "ERR open %s\n", strerror(errno));
                write_all(fd, is_sock, msg, (size_t)m);
            } else {
                char buf[16384];
                long left = size;
                int ok = 1;
                while (left > 0) {
                    ssize_t want = left > (long)sizeof(buf) ? (ssize_t)sizeof(buf) : (ssize_t)left;
                    ssize_t r = read_one(fd, is_sock, buf, (size_t)want);
                    if (r <= 0) {
                        if (r < 0 && (errno == EAGAIN || errno == EINTR)) { usleep(1000); continue; }
                        ok = 0; break;
                    }
                    ssize_t o = 0;
                    while (o < r) {
                        ssize_t w = write(f, buf + o, (size_t)(r - o));
                        if (w <= 0) { ok = 0; break; }
                        o += w;
                    }
                    if (!ok) break;
                    left -= r;
                }
                close(f);
                if (ok) {
                    chmod(tmp, 0755);
                    rename(tmp, path);
                    char msg[64]; int m = snprintf(msg, sizeof(msg), "OK %ld\n", size);
                    write_all(fd, is_sock, msg, (size_t)m);
                } else {
                    unlink(tmp);
                    write_all(fd, is_sock, "ERR truncated\n", 14);
                }
            }
        }
    } else if (!strncmp(line, "RUN ", 4)) {
        const char *cmd = line + 4;
        int pfd[2];
        if (pipe(pfd) == 0) {
            pid_t pid = fork();
            if (pid < 0) {
                close(pfd[0]);
                close(pfd[1]);
                write_all(fd, is_sock, "ERR fork\n", 9);
                return 0;
            }
            if (pid == 0) {
                close(pfd[0]);
                dup2(pfd[1], 1);
                dup2(pfd[1], 2);
                close(pfd[1]);
                execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
                _exit(127);
            }
            close(pfd[1]);
            char buf[4096];
            ssize_t r;
            while ((r = read(pfd[0], buf, sizeof(buf))) > 0) {
                write_all(fd, is_sock, buf, (size_t)r);
            }
            close(pfd[0]);
            int st = 0;
            waitpid(pid, &st, 0);
            char msg[64];
            int m = snprintf(msg, sizeof(msg), "\n[exit=%d]\n", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
            write_all(fd, is_sock, msg, (size_t)m);
        } else {
            write_all(fd, is_sock, "ERR pipe\n", 9);
        }
    } else {
        write_all(fd, is_sock, "ERR unknown\n", 12);
    }
    return 0;
}

static void *handle_sock(void *arg) {
    int cfd = (int)(intptr_t)arg;
    handle_one_cmd(cfd, 1);
    close(cfd);
    return NULL;
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc >= 3 && !strcmp(argv[1], "--dev")) {
        const char *dev = argv[2];
        for (;;) {
            int fd = open(dev, O_RDWR | O_NOCTTY);
            if (fd < 0) { usleep(200000); continue; }
            fprintf(stderr, "[en1_devd] listening on %s\n", dev);
            while (handle_one_cmd(fd, 0) == 0) {}
            close(fd);
            usleep(100000);
        }
    }
    int port = 9001, any = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--any")) any = 1;
        else port = atoi(argv[i]);
    }
    if (port < 1 || port > 65535) { fprintf(stderr, "[en1_devd] bad port\n"); return 2; }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { perror("socket"); return 1; }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(any ? INADDR_ANY : INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("bind"); return 1; }
    if (listen(s, 8) < 0) { perror("listen"); return 1; }
    fprintf(stderr, "[en1_devd] listening on %s:%d\n", any ? "0.0.0.0" : "127.0.0.1", port);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        pthread_t t;
        if (pthread_create(&t, NULL, handle_sock, (void *)(intptr_t)c) == 0)
            pthread_detach(t);
        else
            close(c);
    }
}

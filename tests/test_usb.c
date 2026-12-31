/* USB: which devices are asked, the switch, the bridge, stalls, unplugging. The kernel side is faked. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define EN1_SYSFS_USB "usbfake/sys"
#define EN1_DEV_USB   "usbfake/dev"
static int fake_ioctl(int fd, unsigned long req, void *arg);
static int fake_poll(struct pollfd *p, nfds_t n, int ms);
#define ioctl fake_ioctl
#define poll fake_poll
#undef TX_STALL_MS
#include "../aa/en1_usb_aoa.c"
#undef ioctl
#undef poll
#include "check.h"

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static struct usbdevfs_urb *in_q[16], *done_q[32];
static int in_n, done_n;
static uint8_t to_phone[1 << 20], from_phone[1 << 20];
static size_t to_phone_n, from_len, from_pos;
static int gone, stall_out, zlps, resets, asked, strings, starts, answer_errno, mute_in_errors;
static int max_len_seen;

static void complete(struct usbdevfs_urb *u, int status, int n) { u->status = status; u->actual_length = n; done_q[done_n++] = u; }
static void feed(void) {
    while (in_n > 0 && !gone && (from_pos < from_len || mute_in_errors > 0)) {
        struct usbdevfs_urb *u = in_q[0];
        memmove(in_q, in_q + 1, sizeof(in_q[0]) * (size_t)--in_n);
        if (mute_in_errors > 0) { mute_in_errors--; complete(u, -EPROTO, 0); continue; }
        size_t n = 1 + (size_t)rand() % 16384;
        if (n > from_len - from_pos) n = from_len - from_pos;
        memcpy(u->buffer, from_phone + from_pos, n);
        from_pos += n;
        complete(u, 0, (int)n);
    }
    while (gone && in_n > 0) complete(in_q[--in_n], -ESHUTDOWN, 0);
}
static int fake_ioctl(int fd, unsigned long req, void *arg) {
    (void)fd;
    int r = 0;
    pthread_mutex_lock(&lk);
    if (req == USBDEVFS_CONTROL) {
        struct usbdevfs_ctrltransfer *ct = arg;
        if (ct->bRequest == 51) {
            asked++;
            if (answer_errno) { errno = answer_errno; r = -1; }
            else { ((uint8_t *)ct->data)[0] = 2; ((uint8_t *)ct->data)[1] = 0; r = 2; }
        } else if (ct->bRequest == 52) strings++;
        else if (ct->bRequest == 53) starts++;
    } else if (req == USBDEVFS_SUBMITURB) {
        struct usbdevfs_urb *u = arg;
        if (gone) { errno = ENODEV; r = -1; }
        else if (u->endpoint & 0x80) { in_q[in_n++] = u; feed(); }
        else if (!stall_out) {
            if (u->buffer_length == 0) __atomic_add_fetch(&zlps, 1, __ATOMIC_SEQ_CST);
            if (u->buffer_length > max_len_seen) max_len_seen = u->buffer_length;
            memcpy(to_phone + to_phone_n, u->buffer, (size_t)u->buffer_length);
            to_phone_n += (size_t)u->buffer_length;
            complete(u, 0, u->buffer_length);
        }
    } else if (req == USBDEVFS_REAPURBNDELAY) {
        if (done_n) { *(struct usbdevfs_urb **)arg = done_q[0]; memmove(done_q, done_q + 1, sizeof(done_q[0]) * (size_t)--done_n); }
        else { errno = gone ? ENODEV : EAGAIN; r = -1; }
    } else if (req == USBDEVFS_RESET) resets++;
    int e = errno;
    pthread_mutex_unlock(&lk);
    errno = e;
    return r;
}
static int fake_poll(struct pollfd *p, nfds_t n, int ms) {
    CHECK(n == 2);
    for (int t = 0;; t++) {
        pthread_mutex_lock(&lk);
        feed();
        p[0].revents = (short)((done_n ? POLLOUT : 0) | (gone ? POLLERR | POLLHUP : 0));
        pthread_mutex_unlock(&lk);
        int r = poll(&p[1], 1, 0);
        if (p[0].revents || r > 0 || t >= ms) return (p[0].revents != 0) + (r > 0);
        usleep(1000);
    }
}

static size_t arrived(void) {
    pthread_mutex_lock(&lk);
    size_t n = to_phone_n;
    pthread_mutex_unlock(&lk);
    return n;
}

static void put(const char *dir, const char *file, const char *text) {
    char path[300], c[700];
    snprintf(c, sizeof(c), "mkdir -p usbfake/sys/%s", dir);
    CHECK(system(c) == 0);
    snprintf(path, sizeof(path), "usbfake/sys/%s/%s", dir, file);
    FILE *f = fopen(path, "w");
    CHECK(f);
    fputs(text, f);
    fclose(f);
}
static void device(const char *name, const char *vid, const char *pid, const char *cls, const char *ifcls, int dev) {
    char b[64];
    put(name, "idVendor", vid); put(name, "idProduct", pid); put(name, "bDeviceClass", cls);
    put(name, "busnum", "1\n");
    snprintf(b, sizeof(b), "%d\n", dev);
    put(name, "devnum", b);
    if (ifcls) { snprintf(b, sizeof(b), "%s/%s:1.0", name, name); put(b, "bInterfaceClass", ifcls); }
    snprintf(b, sizeof(b), "touch usbfake/dev/001/%03d", dev);
    CHECK(system("mkdir -p usbfake/dev/001") == 0 && system(b) == 0);
}
static int build_ms; /* time between the parts of a new device */
static void accessory(int dev) {
    char node[64];
    snprintf(node, sizeof(node), "usbfake/dev/001/%03d", dev);
    device("1-9", "18d1\n", "2d01\n", "00\n", "ff\n", dev);
    CHECK(unlink(node) == 0); /* comes last */
    usleep((unsigned)build_ms * 1000);
    static const uint8_t d[] = { 18, 1, 0, 2, 0, 0, 0, 64, 0xd1, 0x18, 1, 0x2d, 0, 0, 0, 0, 0, 1,
        9, 2, 55, 0, 2, 1, 0, 0x80, 50,
        9, 4, 1, 0, 2, 0xff, 0x42, 1, 0, 7, 5, 0x83, 2, 0, 2, 0, 7, 5, 0x02, 2, 0, 2, 0,   /* adb: not this one */
        9, 4, 0, 0, 2, 0xff, 0xff, 0, 0, 7, 5, 0x81, 2, 0, 2, 0, 7, 5, 0x01, 2, 0, 2, 0 };
    FILE *f = fopen("usbfake/sys/1-9/descriptors", "wb");
    CHECK(f && fwrite(d, 1, sizeof(d), f) == sizeof(d));
    fclose(f);
    usleep((unsigned)build_ms * 1000);
    CHECK((f = fopen(node, "w")) != NULL);
    fclose(f);
}
static void *replug(void *a) { usleep(300000); accessory(20); return a; }
static void wipe(void) { CHECK(system("rm -rf usbfake") == 0); }
static void again(void) {
    pthread_mutex_lock(&lk);
    in_n = done_n = 0; to_phone_n = from_pos = from_len = 0; gone = stall_out = 0;
    pthread_mutex_unlock(&lk);
}

/* Like a signal handler: a plain write to the flag. */
__attribute__((no_sanitize("thread")))
static void *stop_later(void *a) { usleep(150000); *(volatile int *)a = 0; return NULL; }

int main(void) {
    volatile int run = 1;
    srand(1);
    wipe();
    CHECK(en1_usb_aoa_open(&run) == -1);

    /* Never asked: hub, stick, headset, keyboard, Apple. */
    device("usb1", "1d6b\n", "0002\n", "09\n", "09\n", 1);
    device("1-1", "0781\n", "5567\n", "00\n", "08\n", 2);
    device("1-2", "1234\n", "0001\n", "00\n", "01\n", 3);
    device("1-3", "046d\n", "c31c\n", "00\n", "03\n", 4);
    device("1-4", "05ac\n", "12a8\n", "00\n", "06\n", 5);
    CHECK(en1_usb_aoa_open(&run) == -1 && asked == 0);

    /* A device that does not answer is left alone after three times. */
    device("1-5", "aaaa\n", "0001\n", "00\n", "ff\n", 6);
    answer_errno = ETIMEDOUT;
    for (int i = 0; i < 6; i++) CHECK(en1_usb_aoa_open(&run) == -1);
    CHECK(asked == 3);
    answer_errno = EPIPE; /* one that says no is asked for a while, then no more */
    device("1-6", "aaaa\n", "0002\n", "00\n", "06\n", 7);
    for (int i = 0; i < 70; i++) CHECK(en1_usb_aoa_open(&run) == -1);
    CHECK(asked == 63);
    answer_errno = 0;
    CHECK(system("rm -rf usbfake/sys/1-5 usbfake/sys/1-6") == 0);

    /* Waiting for the phone to come back ends at once when the program is to stop. */
    device("1-7", "04e8\n", "6860\n", "00\n", "06\n", 8);
    pthread_t t;
    pthread_create(&t, NULL, stop_later, (void *)&run);
    int64_t t0 = usb_now_ms();
    CHECK(en1_usb_aoa_open(&run) == -1 && usb_now_ms() - t0 < 1500);
    pthread_join(t, NULL);
    run = 1;

    /* A phone is switched and comes back as an accessory. */
    strings = starts = 0;
    build_ms = 300;
    pthread_create(&t, NULL, replug, NULL);
    int fd = en1_usb_aoa_open(&run);
    pthread_join(t, NULL);
    build_ms = 0;
    CHECK(fd >= 0 && strings == 6 && starts == 1 && !en1_usb_aoa_was_adopted());

    /* Both directions at once, without anybody reading in step: nothing lost, nothing twice. */
    static uint8_t out[600000], in[700000];
    for (size_t i = 0; i < sizeof(out); i++) out[i] = (uint8_t)rand();
    pthread_mutex_lock(&lk);
    for (size_t i = 0; i < sizeof(in); i++) from_phone[i] = (uint8_t)rand();
    from_len = sizeof(in);
    pthread_mutex_unlock(&lk);
    int small = 4096; /* so that the session often takes only a part of a block */
    CHECK(setsockopt(g_aoa->sock_fd, SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
    size_t w = 0, r = 0;
    while (w < sizeof(out) || r < sizeof(in)) {
        if (w < sizeof(out)) {
            size_t n = 1 + (size_t)rand() % 5000;
            if (n > sizeof(out) - w) n = sizeof(out) - w;
            CHECK(write(fd, out + w, n) == (ssize_t)n); /* like micro_aap: blocking, before it reads */
            w += n;
        }
        if (r == sizeof(in)) continue;
        ssize_t n = recv(fd, in + r, sizeof(in) - r, w < sizeof(out) ? MSG_DONTWAIT : 0);
        CHECK(n > 0 || errno == EAGAIN);
        if (n > 0) r += (size_t)n;
    }
    WAIT_FOR(arrived() == sizeof(out), 2000);
    CHECK(!memcmp(in, from_phone, sizeof(in)) && !memcmp(to_phone, out, sizeof(out)));
    CHECK(max_len_seen <= 16000);

    /* A block of whole packets is followed by an empty one. */
    __atomic_store_n(&zlps, 0, __ATOMIC_SEQ_CST);
    CHECK(write(fd, out, 1024) == 1024);
    WAIT_FOR(__atomic_load_n(&zlps, __ATOMIC_SEQ_CST) == 1, 1000);
    CHECK(write(fd, out, 1000) == 1000);
    usleep(50000);
    CHECK(__atomic_load_n(&zlps, __ATOMIC_SEQ_CST) == 1);

    /* A few short bus errors are no end. */
    pthread_mutex_lock(&lk); mute_in_errors = 4; pthread_mutex_unlock(&lk);
    usleep(50000);
    pthread_mutex_lock(&lk); from_len += 10; pthread_mutex_unlock(&lk);
    CHECK(recv(fd, in, 10, MSG_WAITALL) == 10);

    /* Unplugged: the session sees the end of the stream. */
    pthread_mutex_lock(&lk); gone = 1; pthread_mutex_unlock(&lk);
    CHECK(recv(fd, in, 10, 0) == 0);
    close(fd);
    en1_usb_aoa_close(0);
    CHECK(resets == 0);

    /* Still in accessory mode: soon after our switch it is ours, later it is an old one. */
    again();
    fd = en1_usb_aoa_open(&run);
    CHECK(fd >= 0 && !en1_usb_aoa_was_adopted());
    close(fd);
    en1_usb_aoa_close(1);
    CHECK(resets == 1);
    again();
    fd = en1_usb_aoa_open(&run);
    CHECK(fd >= 0 && en1_usb_aoa_was_adopted());

    /* A phone that takes nothing: the program gets out within the time limit. */
    pthread_mutex_lock(&lk); stall_out = 1; pthread_mutex_unlock(&lk);
    t0 = usb_now_ms();
    CHECK(write(fd, out, 5000) == 5000);
    CHECK(recv(fd, in, 10, 0) == 0);
    CHECK(usb_now_ms() - t0 >= 9900 && usb_now_ms() - t0 < 12000);
    close(fd);
    en1_usb_aoa_close(0);

    /* Closing while the phone is busy does not wait for it. */
    again();
    fd = en1_usb_aoa_open(&run);
    pthread_mutex_lock(&lk); stall_out = 1; pthread_mutex_unlock(&lk);
    CHECK(write(fd, out, 5000) == 5000);
    usleep(50000);
    close(fd);
    t0 = usb_now_ms();
    en1_usb_aoa_close(0);
    CHECK(usb_now_ms() - t0 < 1000);
    en1_usb_aoa_close(0);
    wipe();
    DONE("usb");
}

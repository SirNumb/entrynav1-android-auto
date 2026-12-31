/* Pure Linux usbfs Android Open Accessory (AOA 2.0) transport for EntryNav1 (zero libusb!).
 * Scans /sys/bus/usb/devices, switches any attached Android phone into AOA accessory mode
 * (VID 0x18D1, PID 0x2D00..0x2D05), claims the AOA bulk interface, and bridges Bulk IN/OUT
 * over a local AF_UNIX socketpair so aap_session_create(fd) runs unchanged.
 *
 * The bridge uses usbfs URBs, not USBDEVFS_BULK: when a USBDEVFS_BULK call runs into its time limit,
 * the kernel does not tell how much was already transferred, and those bytes are lost (IN) or sent
 * twice (OUT). Either breaks the encrypted stream.
 */
#define _GNU_SOURCE
#include "en1_usb_aoa.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef EN1_SYSFS_USB
#define EN1_SYSFS_USB "/sys/bus/usb/devices"
#endif
#ifndef EN1_DEV_USB
#define EN1_DEV_USB "/dev/bus/usb"
#endif

#define AOA_VID_GOOGLE   0x18D1
#define AOA_PID_MIN      0x2D00
#define AOA_PID_MAX      0x2D05

#define AOA_GET_PROTOCOL 51
#define AOA_SEND_STRING  52
#define AOA_START        53

#define RX_URBS      4
#define RX_SIZE      16384
#define TX_SIZE      16000  /* not a multiple of 512, so a full block never needs an empty packet after it */
#define TX_STALL_MS  10000  /* a phone that takes nothing for this long is gone */
#define SWITCHED_MS  30000  /* an accessory that shows up this soon after our switch is ours */

typedef struct {
    struct usbdevfs_urb *urb;
    uint8_t *buf;
} aoa_urb_t;

typedef struct {
    int usb_fd;
    int sock_fd;
    int iface;
    uint8_t ep_in;
    uint8_t ep_out;
    unsigned int max_out;
    int stop;
    pthread_t thr;
    aoa_urb_t rx[RX_URBS];
    int fifo[RX_URBS];      /* received blocks in order, not yet handed to the session */
    int fifo_n;
    size_t fifo_off;        /* bytes of the first block already handed over */
    int rx_errors;
    aoa_urb_t tx;
    int tx_busy;
    int tx_zlp;             /* 1 = the empty packet after the block is on its way */
    int no_zlp;
    int64_t tx_since;
} aoa_bridge_t;

static aoa_bridge_t *g_aoa = NULL;
static int g_adopted = 0;
static int64_t g_switched_at = 0;

/* Devices that were asked already. A new plug-in gets a new number, so it is asked again. */
typedef struct { unsigned int bus, dev; int asked, silent; } asked_t;
static asked_t g_asked[32];
static int g_asked_next = 0;
#define ASK_MAX     60  /* a locked phone may say yes later, but not for ever */
#define SILENT_MAX  3   /* no answer at all */

static int64_t usb_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int read_sysfs_hex(const char *dir, const char *file, unsigned int *out) {
    char path[700];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fscanf(f, "%x", out) == 1);
    fclose(f);
    return ok;
}

static int read_sysfs_dec(const char *dir, const char *file, unsigned int *out) {
    char path[700];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fscanf(f, "%u", out) == 1);
    fclose(f);
    return ok;
}

static int usb_ctrl(int fd, uint8_t reqtype, uint8_t req, uint16_t val, uint16_t idx, void *data, uint16_t len) {
    struct usbdevfs_ctrltransfer ct;
    memset(&ct, 0, sizeof(ct));
    ct.bRequestType = reqtype;
    ct.bRequest = req;
    ct.wValue = val;
    ct.wIndex = idx;
    ct.wLength = len;
    ct.timeout = 1500;
    ct.data = data;
    return ioctl(fd, USBDEVFS_CONTROL, &ct);
}

static asked_t *asked_entry(unsigned int bus, unsigned int dev) {
    for (int i = 0; i < 32; i++)
        if (g_asked[i].dev == dev && g_asked[i].bus == bus) return &g_asked[i];
    asked_t *a = &g_asked[g_asked_next];
    g_asked_next = (g_asked_next + 1) % 32;
    memset(a, 0, sizeof(*a));
    a->bus = bus;
    a->dev = dev;
    return a;
}

/* 1 = switched, 0 = not a phone (or not ready yet). */
static int try_switch_aoa(const char *devnode, asked_t *a) {
    if (a->asked >= ASK_MAX || a->silent >= SILENT_MAX) return 0;
    a->asked++;
    int fd = open(devnode, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;

    uint8_t pb[2] = {0, 0};
    int r = usb_ctrl(fd, 0xC0, AOA_GET_PROTOCOL, 0, 0, pb, sizeof(pb));
    unsigned int proto = (unsigned int)pb[0] | ((unsigned int)pb[1] << 8); /* little endian on the wire */
    if (r < 2 || proto < 1) {
        if (r < 0 && errno == ETIMEDOUT) a->silent++;
        close(fd);
        return 0;
    }
    printf("[AA-USB] %s supports AOA v%u -> sending Android Auto accessory strings\n", devnode, proto);
    fflush(stdout);

    static const char *const kStrings[6] = {
        "Android",                     /* 0: Manufacturer */
        "Android Auto",                /* 1: Model */
        "BMW EntryNav1 Android Auto",  /* 2: Description */
        "1.0",                         /* 3: Version */
        "https://android.com/auto",    /* 4: URI */
        "EN1-AA-0001"                  /* 5: Serial */
    };
    int ok = 1;
    for (uint16_t i = 0; i < 6; i++) {
        size_t slen = strlen(kStrings[i]) + 1;
        int w = usb_ctrl(fd, 0x40, AOA_SEND_STRING, 0, i, (void *)kStrings[i], (uint16_t)slen);
        /* Without manufacturer and model the phone opens some other app or none. */
        if (w < 0 && i < 2) ok = 0;
    }
    if (ok) ok = (usb_ctrl(fd, 0x40, AOA_START, 0, 0, NULL, 0) >= 0);
    if (!ok) { printf("[AA-USB] %s did not take the switch: %s\n", devnode, strerror(errno)); fflush(stdout); }
    close(fd);
    if (ok) g_switched_at = usb_now_ms();
    return ok;
}

static int never_a_phone(unsigned int cls) {
    /* audio, keyboard/mouse, printer, USB stick, hub, camera */
    return cls == 0x01 || cls == 0x03 || cls == 0x07 || cls == 0x08 || cls == 0x09 || cls == 0x0E;
}

/* Is it worth asking this device? The unit has hubs and devices of its own, and some sticks and
 * headsets do not like unknown requests. */
static int may_be_phone(const char *name, const char *dir) {
    unsigned int v = 0;
    if (read_sysfs_hex(dir, "idVendor", &v) && v == 0x05AC) return 0; /* Apple */
    if (read_sysfs_hex(dir, "bDeviceClass", &v) && never_a_phone(v)) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int total = 0, no = 0;
    size_t nl = strlen(name);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        char sub[600];
        if (strncmp(de->d_name, name, nl) != 0 || de->d_name[nl] != ':') continue;
        snprintf(sub, sizeof(sub), "%s/%s", dir, de->d_name);
        if (!read_sysfs_hex(sub, "bInterfaceClass", &v)) continue;
        total++;
        no += never_a_phone(v);
    }
    closedir(d);
    return total == 0 || no < total;
}

/* Parse raw sysfs USB descriptors to locate AOA vendor-specific interface + Bulk IN/OUT endpoints. */
static int find_aoa_endpoints(const char *sysdir, int *out_iface, uint8_t *out_in, uint8_t *out_out, unsigned int *out_max) {
    char path[700];
    snprintf(path, sizeof(path), "%s/descriptors", sysdir);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) return 0;

    int cur_if = -1;
    int in_aoa_if = 0;
    uint8_t ep_in = 0, ep_out = 0;
    unsigned int max_out = 512;
    ssize_t off = 0;
    while (off + 2 <= n) {
        uint8_t blen = buf[off];
        uint8_t btype = buf[off + 1];
        if (blen < 2 || off + blen > n) break;
        if (btype == 4 && blen >= 9) { /* Interface descriptor */
            cur_if = buf[off + 2];
            uint8_t iclass = buf[off + 5];
            uint8_t isub   = buf[off + 6];
            in_aoa_if = (iclass == 0xFF && isub == 0xFF);
            if (in_aoa_if) { ep_in = 0; ep_out = 0; }
        } else if (btype == 5 && blen >= 7 && in_aoa_if) { /* Endpoint descriptor */
            uint8_t addr = buf[off + 2];
            uint8_t attr = buf[off + 3];
            if ((attr & 0x03) == 0x02) { /* Bulk endpoint */
                if (addr & 0x80) ep_in = addr;
                else {
                    ep_out = addr;
                    max_out = (buf[off + 4] | ((unsigned int)buf[off + 5] << 8)) & 0x7FF;
                }
                if (ep_in && ep_out) {
                    *out_iface = cur_if;
                    *out_in = ep_in;
                    *out_out = ep_out;
                    *out_max = max_out ? max_out : 512;
                    return 1;
                }
            }
        }
        off += blen;
    }
    return 0;
}

static int find_aoa_device(char *devnode, size_t dsz, char *sysdir, size_t ssz) {
    DIR *d = opendir(EN1_SYSFS_USB);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strchr(de->d_name, ':')) continue;
        char dir[300];
        snprintf(dir, sizeof(dir), EN1_SYSFS_USB "/%s", de->d_name);
        unsigned int vid = 0, pid = 0, bus = 0, dev = 0;
        if (!read_sysfs_hex(dir, "idVendor", &vid) || !read_sysfs_hex(dir, "idProduct", &pid)) continue;
        if (vid == AOA_VID_GOOGLE && pid >= AOA_PID_MIN && pid <= AOA_PID_MAX) {
            if (read_sysfs_dec(dir, "busnum", &bus) && read_sysfs_dec(dir, "devnum", &dev)) {
                snprintf(devnode, dsz, EN1_DEV_USB "/%03u/%03u", bus, dev);
                snprintf(sysdir, ssz, "%s", dir);
                closedir(d);
                return 1;
            }
        }
    }
    closedir(d);
    return 0;
}

static int submit_urb(aoa_bridge_t *b, aoa_urb_t *u, uint8_t ep, size_t len) {
    memset(u->urb, 0, sizeof(*u->urb));
    u->urb->type = USBDEVFS_URB_TYPE_BULK;
    u->urb->endpoint = ep;
    u->urb->buffer = u->buf;
    u->urb->buffer_length = (int)len;
    return ioctl(b->usb_fd, USBDEVFS_SUBMITURB, u->urb);
}

static int unplugged(int e) { return e == ENODEV || e == ESHUTDOWN || e == ENOENT || e == ECONNRESET; }

/* A finished block from the phone. 0 = the link is over. */
static int rx_done(aoa_bridge_t *b, int i) {
    int st = -b->rx[i].urb->status;
    if (st == 0) {
        b->rx_errors = 0;
        if (b->rx[i].urb->actual_length > 0) {
            b->fifo[b->fifo_n++] = i;
            return 1;
        }
    } else {
        /* Data after a broken block would be out of step, so only a block without data may be repeated. */
        if (unplugged(st) || b->rx[i].urb->actual_length > 0 || ++b->rx_errors > 5) {
            printf("[AA-USB] bulk IN ended (%s)\n", strerror(st));
            return 0;
        }
        if (st == EPIPE) {
            unsigned int ep = b->ep_in;
            ioctl(b->usb_fd, USBDEVFS_CLEAR_HALT, &ep);
        }
    }
    return submit_urb(b, &b->rx[i], b->ep_in, RX_SIZE) == 0;
}

static int tx_done(aoa_bridge_t *b) {
    struct usbdevfs_urb *u = b->tx.urb;
    b->tx_busy = 0;
    if (b->tx_zlp) {
        b->tx_zlp = 0;
        if (u->status != 0) {
            if (unplugged(-u->status)) return 0;
            b->no_zlp = 1; /* this USB host does not do it: go on without */
        }
        return 1;
    }
    if (u->status != 0 || u->actual_length != u->buffer_length) {
        printf("[AA-USB] bulk OUT ended (%s, %d of %d bytes)\n", strerror(-u->status), u->actual_length, u->buffer_length);
        return 0;
    }
    /* The phone waits for more after a block of whole packets, unless an empty packet ends it. */
    if (u->buffer_length % (int)b->max_out == 0 && !b->no_zlp) {
        if (submit_urb(b, &b->tx, b->ep_out, 0) == 0) {
            b->tx_busy = b->tx_zlp = 1;
            b->tx_since = usb_now_ms();
        } else {
            b->no_zlp = 1;
        }
    }
    return 1;
}

/* Takes back finished URBs. 0 = the link is over. */
static int reap(aoa_bridge_t *b) {
    struct usbdevfs_urb *u = NULL;
    while (ioctl(b->usb_fd, USBDEVFS_REAPURBNDELAY, &u) == 0 && u) {
        int ok = 1;
        if (u == b->tx.urb) ok = tx_done(b);
        else for (int i = 0; i < RX_URBS; i++) if (b->rx[i].urb == u) { ok = rx_done(b, i); break; }
        if (!ok) return 0;
        u = NULL;
    }
    return errno == EAGAIN || errno == EINTR;
}

/* Hands received data to the session, as much as it takes now. 0 = the session is gone. */
static int feed_session(aoa_bridge_t *b) {
    while (b->fifo_n > 0) {
        int i = b->fifo[0];
        size_t len = (size_t)b->rx[i].urb->actual_length;
        ssize_t w = send(b->sock_fd, b->rx[i].buf + b->fifo_off, len - b->fifo_off, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
        b->fifo_off += (size_t)w;
        if (b->fifo_off < len) continue;
        b->fifo_off = 0;
        b->fifo_n--;
        memmove(&b->fifo[0], &b->fifo[1], sizeof(b->fifo[0]) * (size_t)b->fifo_n);
        if (submit_urb(b, &b->rx[i], b->ep_in, RX_SIZE) != 0) return 0;
    }
    return 1;
}

/* One thread for both directions. It never blocks on one of them while the other has work. */
static void *usb_thread(void *arg) {
    aoa_bridge_t *b = (aoa_bridge_t *)arg;
    int ok = 1;
    for (int i = 0; i < RX_URBS && ok; i++) ok = submit_urb(b, &b->rx[i], b->ep_in, RX_SIZE) == 0;
    if (!ok) printf("[AA-USB] cannot read from the phone: %s\n", strerror(errno));

    while (ok && !__atomic_load_n(&b->stop, __ATOMIC_RELAXED)) {
        struct pollfd p[2];
        p[0].fd = b->usb_fd;
        p[0].events = POLLOUT; /* usbfs: a URB is finished */
        p[1].fd = b->sock_fd;
        p[1].events = (short)((b->tx_busy ? 0 : POLLIN) | (b->fifo_n ? POLLOUT : 0));
        p[0].revents = p[1].revents = 0;
        if (poll(p, 2, 200) < 0 && errno != EINTR) break;

        if (p[0].revents) {
            ok = reap(b);
            if (!ok) break;
            if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { printf("[AA-USB] phone unplugged\n"); break; }
        }
        if (!feed_session(b)) break;
        if (!b->tx_busy && (p[1].revents & (POLLIN | POLLHUP))) {
            ssize_t n = recv(b->sock_fd, b->tx.buf, TX_SIZE, MSG_DONTWAIT);
            if (n == 0) break; /* the session has ended */
            if (n < 0) {
                if (errno != EAGAIN && errno != EINTR) break;
            } else {
                if (submit_urb(b, &b->tx, b->ep_out, (size_t)n) != 0) {
                    printf("[AA-USB] bulk OUT failed: %s\n", strerror(errno));
                    break;
                }
                b->tx_busy = 1;
                b->tx_since = usb_now_ms();
            }
        } else if (b->tx_busy && usb_now_ms() - b->tx_since > TX_STALL_MS) {
            printf("[AA-USB] the phone takes no data any more\n");
            break;
        }
        if (b->tx_busy && (p[1].revents & POLLHUP)) usleep(10000); /* only the last block is still on its way */
    }
    fflush(stdout);

    /* Take all URBs back before their memory is freed. Closing the device would do it too. */
    for (int i = 0; i < RX_URBS; i++) ioctl(b->usb_fd, USBDEVFS_DISCARDURB, b->rx[i].urb);
    if (b->tx_busy) ioctl(b->usb_fd, USBDEVFS_DISCARDURB, b->tx.urb);
    shutdown(b->sock_fd, SHUT_RDWR);
    return NULL;
}

static void free_bridge(aoa_bridge_t *b) {
    if (!b) return;
    for (int i = 0; i < RX_URBS; i++) { free(b->rx[i].urb); free(b->rx[i].buf); }
    free(b->tx.urb);
    free(b->tx.buf);
    free(b);
}

static aoa_bridge_t *new_bridge(void) {
    aoa_bridge_t *b = (aoa_bridge_t *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    int ok = (b->tx.urb = calloc(1, sizeof(struct usbdevfs_urb))) != NULL && (b->tx.buf = malloc(TX_SIZE)) != NULL;
    for (int i = 0; i < RX_URBS && ok; i++)
        ok = (b->rx[i].urb = calloc(1, sizeof(struct usbdevfs_urb))) != NULL && (b->rx[i].buf = malloc(RX_SIZE)) != NULL;
    if (!ok) { free_bridge(b); return NULL; }
    return b;
}

/* Asks the attached devices, 1 = one was switched. */
static int switch_a_phone(void) {
    DIR *d = opendir(EN1_SYSFS_USB);
    if (!d) { fprintf(stderr, "[AA-USB] " EN1_SYSFS_USB " unavailable\n"); return 0; }
    int switched = 0;
    struct dirent *de;
    while (!switched && (de = readdir(d)) != NULL) {
        char dir[300], devnode[128];
        unsigned int bus = 0, dev = 0;
        if (de->d_name[0] == '.' || strchr(de->d_name, ':')) continue;
        snprintf(dir, sizeof(dir), EN1_SYSFS_USB "/%s", de->d_name);
        if (!read_sysfs_dec(dir, "busnum", &bus) || !read_sysfs_dec(dir, "devnum", &dev)) continue;
        if (!may_be_phone(de->d_name, dir)) continue;
        snprintf(devnode, sizeof(devnode), EN1_DEV_USB "/%03u/%03u", bus, dev);
        switched = try_switch_aoa(devnode, asked_entry(bus, dev));
    }
    closedir(d);
    return switched;
}

int en1_usb_aoa_was_adopted(void) { return g_adopted; }

/* Finds and opens the phone in accessory mode, -1 = not there or not ready. */
static int open_accessory(char *devnode, size_t node_size, int *iface, uint8_t *ep_in, uint8_t *ep_out, unsigned int *max_out) {
    char sysdir[300] = {0};
    if (!find_aoa_device(devnode, node_size, sysdir, sizeof(sysdir))) { errno = ENODEV; return -1; }
    if (!find_aoa_endpoints(sysdir, iface, ep_in, ep_out, max_out)) { errno = ENXIO; return -1; }
    return open(devnode, O_RDWR | O_CLOEXEC);
}

int en1_usb_aoa_open(volatile int *run) {
    char devnode[128] = {0}, sysdir[300] = {0};
    int iface = 0, ufd = -1;
    uint8_t ep_in = 0, ep_out = 0;
    unsigned int max_out = 512;
    g_adopted = 0;
    if (find_aoa_device(devnode, sizeof(devnode), sysdir, sizeof(sysdir))) {
        g_adopted = g_switched_at == 0 || usb_now_ms() - g_switched_at > SWITCHED_MS;
        ufd = open_accessory(devnode, sizeof(devnode), &iface, &ep_in, &ep_out, &max_out);
    } else {
        if (!switch_a_phone()) return -1;
        /* Wait up to 5s for phone to re-enumerate in AOA mode (18D1:2D00..2D05). Its entries appear one
         * after the other, the device file last, so go on until it can be opened. */
        errno = ENODEV;
        for (int i = 0; i < 25 && ufd < 0 && (!run || *run); i++) {
            usleep(200000);
            ufd = open_accessory(devnode, sizeof(devnode), &iface, &ep_in, &ep_out, &max_out);
        }
    }
    if (ufd < 0) {
        fprintf(stderr, "[AA-USB] phone in accessory mode not ready: %s\n", strerror(errno));
        return -1;
    }
    /* Detach any kernel driver bound to the AOA interface */
    struct usbdevfs_ioctl di;
    di.ifno = iface;
    di.ioctl_code = USBDEVFS_DISCONNECT;
    di.data = NULL;
    ioctl(ufd, USBDEVFS_IOCTL, &di);

    if (ioctl(ufd, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
        fprintf(stderr, "[AA-USB] claim interface %d failed: %s\n", iface, strerror(errno));
        close(ufd);
        return -1;
    }

    int sv[2] = {-1, -1};
    aoa_bridge_t *b = new_bridge();
    int ok = b && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0;
    if (ok) {
        b->usb_fd = ufd;
        b->sock_fd = sv[1];
        b->iface = iface;
        b->ep_in = ep_in;
        b->ep_out = ep_out;
        b->max_out = max_out;
        ok = pthread_create(&b->thr, NULL, usb_thread, b) == 0;
    }
    if (!ok) {
        fprintf(stderr, "[AA-USB] out of memory or threads\n");
        if (sv[0] >= 0) { close(sv[0]); close(sv[1]); }
        free_bridge(b);
        ioctl(ufd, USBDEVFS_RELEASEINTERFACE, &iface);
        close(ufd);
        return -1;
    }
    g_aoa = b;

    printf("[AA-USB] AOA 2.0 ready on %s (if=%d in=0x%02x out=0x%02x)%s\n", devnode, iface, ep_in, ep_out,
           g_adopted ? ", was in accessory mode already" : "");
    fflush(stdout);
    return sv[0];
}

void en1_usb_aoa_close(int reset) {
    aoa_bridge_t *b = g_aoa;
    if (!b) return;
    g_aoa = NULL;
    __atomic_store_n(&b->stop, 1, __ATOMIC_RELAXED);
    shutdown(b->sock_fd, SHUT_RDWR);
    pthread_join(b->thr, NULL);
    close(b->sock_fd);
    ioctl(b->usb_fd, USBDEVFS_RELEASEINTERFACE, &b->iface);
    if (reset && ioctl(b->usb_fd, USBDEVFS_RESET, NULL) == 0) {
        printf("[AA-USB] USB reset, the phone starts anew\n");
        g_switched_at = 0;
    }
    close(b->usb_fd);
    free_bridge(b);
}

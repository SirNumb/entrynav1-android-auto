/* Pure Linux usbfs Android Open Accessory (AOA 2.0) transport for EntryNav1 (zero libusb!).
 * Scans /sys/bus/usb/devices, switches any attached Android phone into AOA accessory mode
 * (VID 0x18D1, PID 0x2D00..0x2D05), claims the AOA bulk interface, and bridges Bulk IN/OUT
 * over a local AF_UNIX socketpair so aap_session_create(fd) runs unchanged.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define AOA_VID_GOOGLE   0x18D1
#define AOA_PID_MIN      0x2D00
#define AOA_PID_MAX      0x2D05

#define AOA_GET_PROTOCOL 51
#define AOA_SEND_STRING  52
#define AOA_START        53

typedef struct {
    int usb_fd;
    int sock_fd;
    int iface;
    uint8_t ep_in;
    uint8_t ep_out;
    volatile int stop;
    pthread_t rx_thr;
    pthread_t tx_thr;
} aoa_bridge_t;

static aoa_bridge_t *g_aoa = NULL;

static int read_sysfs_hex(const char *dir, const char *file, unsigned int *out) {
    char path[320];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fscanf(f, "%x", out) == 1);
    fclose(f);
    return ok;
}

static int read_sysfs_dec(const char *dir, const char *file, unsigned int *out) {
    char path[320];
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

static int try_switch_aoa(const char *devnode) {
    int fd = open(devnode, O_RDWR);
    if (fd < 0) return 0;

    uint16_t proto = 0;
    if (usb_ctrl(fd, 0xC0, AOA_GET_PROTOCOL, 0, 0, &proto, sizeof(proto)) < 2 || proto < 1) {
        close(fd);
        return 0;
    }
    printf("[AA-USB] %s supports AOA v%u -> sending Android Auto accessory strings\n", devnode, (unsigned)proto);
    fflush(stdout);

    static const char *const kStrings[6] = {
        "Android",                     /* 0: Manufacturer */
        "Android Auto",                /* 1: Model */
        "BMW EntryNav1 Android Auto",  /* 2: Description */
        "1.0",                         /* 3: Version */
        "https://android.com/auto",    /* 4: URI */
        "EN1-AA-0001"                  /* 5: Serial */
    };
    for (uint16_t i = 0; i < 6; i++) {
        size_t slen = strlen(kStrings[i]) + 1;
        usb_ctrl(fd, 0x40, AOA_SEND_STRING, 0, i, (void *)kStrings[i], (uint16_t)slen);
    }
    int ok = (usb_ctrl(fd, 0x40, AOA_START, 0, 0, NULL, 0) >= 0);
    close(fd);
    return ok;
}

/* Parse raw sysfs USB descriptors to locate AOA vendor-specific interface + Bulk IN/OUT endpoints. */
static int find_aoa_endpoints(const char *sysdir, int *out_iface, uint8_t *out_in, uint8_t *out_out) {
    char path[320];
    snprintf(path, sizeof(path), "%s/descriptors", sysdir);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint8_t buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) return 0;

    int cur_if = -1;
    int in_aoa_if = 0;
    uint8_t ep_in = 0, ep_out = 0;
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
                else ep_out = addr;
                if (ep_in && ep_out) {
                    *out_iface = cur_if;
                    *out_in = ep_in;
                    *out_out = ep_out;
                    return 1;
                }
            }
        }
        off += blen;
    }
    return 0;
}

static int find_aoa_device(char *devnode, size_t dsz, char *sysdir, size_t ssz) {
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strchr(de->d_name, ':')) continue;
        char dir[280];
        snprintf(dir, sizeof(dir), "/sys/bus/usb/devices/%s", de->d_name);
        unsigned int vid = 0, pid = 0, bus = 0, dev = 0;
        if (!read_sysfs_hex(dir, "idVendor", &vid) || !read_sysfs_hex(dir, "idProduct", &pid)) continue;
        if (vid == AOA_VID_GOOGLE && pid >= AOA_PID_MIN && pid <= AOA_PID_MAX) {
            if (read_sysfs_dec(dir, "busnum", &bus) && read_sysfs_dec(dir, "devnum", &dev)) {
                snprintf(devnode, dsz, "/dev/bus/usb/%03u/%03u", bus, dev);
                snprintf(sysdir, ssz, "%s", dir);
                closedir(d);
                return 1;
            }
        }
    }
    closedir(d);
    return 0;
}

static void *usb_rx_thread(void *arg) {
    aoa_bridge_t *b = (aoa_bridge_t *)arg;
    uint8_t buf[16384];
    while (!b->stop) {
        struct usbdevfs_bulktransfer bt;
        bt.ep = b->ep_in;
        bt.len = sizeof(buf);
        bt.timeout = 500;
        bt.data = buf;
        int r = ioctl(b->usb_fd, USBDEVFS_BULK, &bt);
        if (r > 0) {
            ssize_t off = 0;
            while (off < r && !b->stop) {
                ssize_t w = write(b->sock_fd, buf + off, (size_t)(r - off));
                if (w > 0) { off += w; continue; }
                if (w < 0 && errno == EINTR) continue;
                b->stop = 1;
                break;
            }
        } else if (r < 0) {
            if (errno == ETIMEDOUT || errno == EINTR) continue;
            printf("[AA-USB] bulk IN ended (%s) — phone unplugged\n", strerror(errno));
            fflush(stdout);
            b->stop = 1;
            break;
        }
    }
    shutdown(b->sock_fd, SHUT_RDWR);
    return NULL;
}

static void *usb_tx_thread(void *arg) {
    aoa_bridge_t *b = (aoa_bridge_t *)arg;
    uint8_t buf[16384];
    while (!b->stop) {
        ssize_t n = read(b->sock_fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { b->stop = 1; break; }
        ssize_t off = 0;
        while (off < n && !b->stop) {
            struct usbdevfs_bulktransfer bt;
            bt.ep = b->ep_out;
            bt.len = (unsigned int)(n - off);
            bt.timeout = 1500;
            bt.data = buf + off;
            int w = ioctl(b->usb_fd, USBDEVFS_BULK, &bt);
            if (w > 0) { off += w; continue; }
            if (w < 0 && (errno == EINTR || errno == ETIMEDOUT)) continue;
            b->stop = 1;
            break;
        }
    }
    shutdown(b->sock_fd, SHUT_RDWR);
    return NULL;
}

int en1_usb_aoa_open(void) {
    char devnode[128] = {0}, sysdir[280] = {0};
    if (!find_aoa_device(devnode, sizeof(devnode), sysdir, sizeof(sysdir))) {
        /* Scan attached non-hub USB devices and attempt AOA 2.0 switch */
        DIR *d = opendir("/sys/bus/usb/devices");
        if (!d) { fprintf(stderr, "[AA-USB] /sys/bus/usb/devices unavailable\n"); return -1; }
        int switched = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.' || strchr(de->d_name, ':')) continue;
            char dir[280];
            snprintf(dir, sizeof(dir), "/sys/bus/usb/devices/%s", de->d_name);
            unsigned int cls = 0, bus = 0, dev = 0;
            if (read_sysfs_hex(dir, "bDeviceClass", &cls) && cls == 0x09) continue; /* skip hubs */
            if (!read_sysfs_dec(dir, "busnum", &bus) || !read_sysfs_dec(dir, "devnum", &dev)) continue;
            snprintf(devnode, sizeof(devnode), "/dev/bus/usb/%03u/%03u", bus, dev);
            if (try_switch_aoa(devnode)) { switched = 1; break; }
        }
        closedir(d);
        if (!switched) {
            fprintf(stderr, "[AA-USB] no AOA-capable Android phone found on USB\n");
            return -1;
        }
        /* Wait up to 5s for phone to re-enumerate in AOA mode (18D1:2D00..2D05) */
        int found = 0;
        for (int i = 0; i < 25; i++) {
            usleep(200000);
            if (find_aoa_device(devnode, sizeof(devnode), sysdir, sizeof(sysdir))) { found = 1; break; }
        }
        if (!found) {
            fprintf(stderr, "[AA-USB] timed out waiting for AOA re-enumeration\n");
            return -1;
        }
    }

    int iface = 0;
    uint8_t ep_in = 0, ep_out = 0;
    if (!find_aoa_endpoints(sysdir, &iface, &ep_in, &ep_out)) {
        fprintf(stderr, "[AA-USB] failed to find AOA bulk endpoints in %s\n", sysdir);
        return -1;
    }

    int ufd = open(devnode, O_RDWR);
    if (ufd < 0) {
        fprintf(stderr, "[AA-USB] open %s failed: %s\n", devnode, strerror(errno));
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

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        ioctl(ufd, USBDEVFS_RELEASEINTERFACE, &iface);
        close(ufd);
        return -1;
    }

    aoa_bridge_t *b = (aoa_bridge_t *)calloc(1, sizeof(*b));
    b->usb_fd = ufd;
    b->sock_fd = sv[1];
    b->iface = iface;
    b->ep_in = ep_in;
    b->ep_out = ep_out;
    g_aoa = b;

    pthread_create(&b->rx_thr, NULL, usb_rx_thread, b);
    pthread_create(&b->tx_thr, NULL, usb_tx_thread, b);

    printf("[AA-USB] AOA 2.0 ready on %s (if=%d in=0x%02x out=0x%02x)\n", devnode, iface, ep_in, ep_out);
    fflush(stdout);
    return sv[0];
}

void en1_usb_aoa_close(void) {
    aoa_bridge_t *b = g_aoa;
    if (!b) return;
    g_aoa = NULL;
    b->stop = 1;
    shutdown(b->sock_fd, SHUT_RDWR);
    pthread_join(b->rx_thr, NULL);
    pthread_join(b->tx_thr, NULL);
    close(b->sock_fd);
    ioctl(b->usb_fd, USBDEVFS_RELEASEINTERFACE, &b->iface);
    close(b->usb_fd);
    free(b);
}

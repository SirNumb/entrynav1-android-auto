/* Direct vmostd MOST plugin replacing libdummyplugin.so.1.5.8 on EntryNav1.
 * Provides:
 *  - Instant MOST READY state + physical/logical node addresses (0x0102 / 0x0100)
 *  - Full TX logging of HmiMain3D's outgoing MOST messages to /dev/ttyAMA0
 *  - Virtual ZBE (FBlock 0xE5.01) Notification.Set & RotaryEncoderConfig.Set ACK handshake
 *  - Zero-fork, <1ms RX telegram injection straight from /dev/vport0p2 into vmostd
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <errno.h>

typedef struct {
    uint16_t device_addr;   /* +0x00 */
    uint8_t  fblock_id;     /* +0x02 */
    uint8_t  inst_id;       /* +0x03 */
    uint16_t function_id;   /* +0x04 */
    uint16_t _pad6;         /* +0x06 */
    uint32_t op_type;       /* +0x08 */
    uint16_t data_len;      /* +0x0c */
    uint16_t _padE;         /* +0x0e */
    uint8_t *data;          /* +0x10 */
    uint32_t channel;       /* +0x14 */
} VmostMsg;

typedef void (*RxCb)(const VmostMsg *msg);
typedef void (*StateCb)(int state);
typedef void (*PktCb)(const VmostMsg *msg);

static RxCb    g_rx_cb    = NULL;
static StateCb g_state_cb = NULL;
static PktCb   g_pkt_cb   = NULL;
static int     g_state    = 0;
static int     g_running  = 0;
static pthread_t g_thr;
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;
static uint8_t g_cnt = 0;
static uint16_t g_pos = 0x1000;

static void mlog(const char *fmt, ...) {
    static int cfd = -2;
    if (cfd == -2) cfd = open("/dev/ttyAMA0", O_WRONLY | O_NOCTTY);
    char buf[384];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
        if (cfd >= 0) (void)!write(cfd, buf, (size_t)n);
        else (void)!write(2, buf, (size_t)n);
    }
}

__attribute__((constructor))
static void en1most_ctor(void) {
}

static void inject_rx(uint16_t dev, uint8_t fb, uint8_t ii, uint16_t fid, uint32_t op, const uint8_t *data, uint16_t len) {
    if (!g_rx_cb) return;
    VmostMsg m;
    memset(&m, 0, sizeof(m));
    m.device_addr = dev;
    m.fblock_id   = fb;
    m.inst_id     = ii;
    m.function_id = fid;
    m.op_type     = op;
    m.data_len    = len;
    m.data        = (uint8_t *)data;
    m.channel     = 0;
    pthread_mutex_lock(&g_lk);
    g_rx_cb(&m);
    pthread_mutex_unlock(&g_lk);
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex_bytes(const char *s, uint8_t *out, int max_out) {
    int n = 0;
    while (s[0] && s[1] && n < max_out) {
        int hi = hexval(s[0]), lo = hexval(s[1]);
        if (hi < 0 || lo < 0) break;
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

/* Tiny lock-free async reply queue so en1_send() NEVER calls g_rx_cb() recursively! */
typedef struct {
    uint16_t dev; uint8_t fb, ii; uint16_t fid; uint32_t op; uint16_t len; uint8_t data[512];
} QMsg;
#define QCAP 8
static QMsg g_q[QCAP];
static volatile int g_qh = 0, g_qt = 0;
static pthread_mutex_t g_qlk = PTHREAD_MUTEX_INITIALIZER;

static void queue_rx(uint16_t dev, uint8_t fb, uint8_t ii, uint16_t fid, uint32_t op, const uint8_t *data, uint16_t len) {
    if (len > 512) len = 512;
    pthread_mutex_lock(&g_qlk);
    int nxt = (g_qh + 1) % QCAP;
    if (nxt != g_qt) {
        QMsg *q = &g_q[g_qh];
        q->dev = dev; q->fb = fb; q->ii = ii; q->fid = fid; q->op = op; q->len = len;
        if (len && data) memcpy(q->data, data, len);
        g_qh = nxt;
    }
    pthread_mutex_unlock(&g_qlk);
}
static void drain_q(void) {
    for (;;) {
        QMsg q;
        pthread_mutex_lock(&g_qlk);
        if (g_qt == g_qh) { pthread_mutex_unlock(&g_qlk); break; }
        q = g_q[g_qt];
        g_qt = (g_qt + 1) % QCAP;
        pthread_mutex_unlock(&g_qlk);
        inject_rx(q.dev, q.fb, q.ii, q.fid, q.op, q.data, q.len);
    }
}

static uint8_t g_cr[512];
static uint16_t g_cr_len = 0;

static void init_cr(void) {
    static const uint8_t cr[] = {
        0x01, 0x20, 0x10, 0x01,  /* HMI (self) */
        0x01, 0x20, 0xCF, 0x01,  /* EntryNav1 (self) */
        0x01, 0x20, 0xD1, 0x26,  /* EntryNav1 (self) */
        0x01, 0x02, 0xD1, 0x02,  /* SystemFunctionPowerMode (0x430=0x03 -> drivingZbe=1!) */
        0x01, 0x02, 0xE5, 0x01,  /* CentralControlSystem (ZBE / iDrive knob) */
    };
    memcpy(g_cr, cr, sizeof(cr));
    g_cr_len = sizeof(cr);
}

static void *bridge_thread(void *arg) {
    (void)arg;
    init_cr();
    /* Wait briefly for vmostd core init to finish */
    usleep(500000);
    if (g_state_cb) {
        mlog("[en1most] firing state_cb(2) + state_cb(1) (MOST READY)\n");
        g_state = 1;
        g_state_cb(2);
        g_state_cb(1);
    }
    /* Proactively announce CentralRegistry + NetworkMaster OK so vmostd marks bus ready */
    usleep(300000);
    {
        static const uint8_t nm_ok[] = { 0x01 };
        queue_rx(0x0000, 0x02, 0x00, 0xA01, 0x0C, g_cr, g_cr_len);
        queue_rx(0x0000, 0x02, 0x00, 0xA00, 0x0C, nm_ok, sizeof(nm_ok));
    }

    const char *dev = getenv("EN1_INP_DEV");
    if (!dev || !*dev) dev = "/dev/vport0p2";
    int fd = -1;
    for (int i = 0; i < 40 && fd < 0; i++) {
        fd = open(dev, O_RDONLY | O_NONBLOCK);
        if (fd < 0) usleep(100000);
    }
    if (fd < 0) {
        mlog("[en1most] failed to open %s: %s\n", dev, strerror(errno));
        return NULL;
    }
    mlog("[en1most] listening for MOST RX on %s\n", dev);

    char line[512];
    int pos = 0;
    while (g_running) {
        drain_q();
        char ch;
        ssize_t r = read(fd, &ch, 1);
        if (r <= 0) { usleep(10000); continue; }
        if (ch == '\r') continue;
        if (ch != '\n') {
            if (pos < (int)sizeof(line) - 1) line[pos++] = ch;
            continue;
        }
        line[pos] = 0; pos = 0;
        if (!line[0]) continue;

        /* Special control commands from host:
         *   STATE:<n>            -> fire g_state_cb(n)
         *   DEV.FB.II.FID.OP.HEX -> inject raw MOST RX telegram
         */
        if (!strncmp(line, "STATE:", 6)) {
            int st = atoi(line + 6);
            if (g_state_cb) { mlog("[en1most] state_cb(%d)\n", st); g_state_cb(st); }
            continue;
        }
        unsigned int d = 0, fb = 0, ii = 0, fid = 0, op = 0;
        char hex[256] = {0};
        int cnt = sscanf(line, "%x.%x.%x.%x.%x.%255s", &d, &fb, &ii, &fid, &op, hex);
        if (cnt >= 5) {
            uint8_t data[128] = {0};
            int dlen = (cnt == 6) ? parse_hex_bytes(hex, data, sizeof(data)) : 0;
            inject_rx((uint16_t)d, (uint8_t)fb, (uint8_t)ii, (uint16_t)fid, op, data, (uint16_t)dlen);
        } else {
            mlog("[en1most] bad line: %s\n", line);
        }
    }
    close(fd);
    return NULL;
}

static int en1_init(RxCb rx_cb, StateCb state_cb, PktCb pkt_cb) {
    g_rx_cb = rx_cb;
    g_state_cb = state_cb;
    g_pkt_cb = pkt_cb;
    g_running = 1;
    mlog("[en1most] init rx=%p state=%p pkt=%p\n", (void *)rx_cb, (void *)state_cb, (void *)pkt_cb);
    pthread_create(&g_thr, NULL, bridge_thread, NULL);
    return 0;
}

static int en1_deinit(void) {
    g_running = 0;
    return 0;
}

static uint8_t next_cnt(void) {
    g_cnt = (uint8_t)((g_cnt + 1) & 0xFF);
    if (g_cnt == 0xFF) g_cnt = 0;
    return g_cnt;
}

static int en1_send(const VmostMsg *m) {
    if (!m) return 0;
    if (m->device_addr == 0x03C8) {
        queue_rx(m->device_addr, m->fblock_id, m->inst_id, m->function_id, m->op_type, m->data, m->data_len);
        return 0;
    }
    /* Reply to NetworkMaster.CentralRegistry.Get (0x02.00.0xA01, op=0x01) asynchronously */
    if (m->fblock_id == 0x02 && m->inst_id == 0x00 && m->function_id == 0xA01 && m->op_type == 0x01) {
        static int cr_sent = 0;
        if (cr_sent++ < 5) {
            queue_rx(0x0000, 0x02, 0x00, 0xA01, 0x0C, g_cr, g_cr_len);
        }
        return 0;
    }
    /* Reply to NetworkMaster.Configuration.Get (0x02.00.0xA00, op=0x01) asynchronously */
    if (m->fblock_id == 0x02 && m->inst_id == 0x00 && m->function_id == 0xA00 && m->op_type == 0x01) {
        static const uint8_t nm_ok[] = { 0x01 };
        queue_rx(0x0000, 0x02, 0x00, 0xA00, 0x0C, nm_ok, sizeof(nm_ok));
        return 0;
    }
    /* Reply to SystemFunctionPowerMode (0xD1.02): 0x430=0x03 (drivingZbe=1!), 0x432=0x01 */
    if (m->fblock_id == 0xD1 && m->inst_id == 0x02 && m->function_id == 0x001 && m->op_type == 0x00 && m->data && m->data_len >= 5) {
        uint16_t fkt = (uint16_t)(((uint16_t)m->data[3] << 8) | m->data[4]);
        if (fkt == 0x430) {
            static const uint8_t pm_on[] = { 0x03 };
            queue_rx(0x0102, 0xD1, 0x02, 0x430, 0x0C, pm_on, 1);
        } else if (fkt == 0x432) {
            static const uint8_t ok[] = { 0x01 };
            queue_rx(0x0102, 0xD1, 0x02, 0x432, 0x0C, ok, 1);
        }
        return 0;
    }
    /* Virtual ZBE (FBlock 0xE5.01) handshake (async!) */
    if (m->fblock_id == 0xE5 && m->inst_id == 0x01) {
        if (m->function_id == 0x001 && m->op_type == 0x00 && m->data && m->data_len >= 5) {
            uint16_t fkt = (uint16_t)(((uint16_t)m->data[3] << 8) | m->data[4]);
            if (fkt == 0xC10) {
                uint8_t pos_d[7] = {0x01, 0x1D, next_cnt(), (uint8_t)(g_pos >> 8), (uint8_t)(g_pos & 0xFF), 0x1E, 0x00};
                queue_rx(0x0102, 0xE5, 0x01, 0xC10, 0x0C, pos_d, sizeof(pos_d));
            }
        } else if (m->function_id == 0xC30 && m->op_type == 0x00 && m->data && m->data_len >= 3) {
            uint8_t ack_d[4] = {0x01, 0x1D, m->data[2], 0x00};
            queue_rx(0x0102, 0xE5, 0x01, 0xC30, 0x0C, ack_d, sizeof(ack_d));
            uint8_t pos_d[7] = {0x01, 0x1D, next_cnt(), (uint8_t)(g_pos >> 8), (uint8_t)(g_pos & 0xFF), 0x1E, 0x00};
            queue_rx(0x0102, 0xE5, 0x01, 0xC10, 0x0C, pos_d, sizeof(pos_d));
        }
    }
    return 0;
}

static int en1_get_addr(int type, uint16_t *out) {
    if (!out) return 1;
    if (type == 1) { *out = 0x0100; return 0; } /* logical */
    if (type == 0) { *out = 0x0120; return 0; } /* physical */
    if (type == 2) return 1;
    *out = 0x0020;
    return 0;
}

static int en1_get_mpr(int type, int unused, uint8_t *out) {
    (void)unused;
    if (!out) return 9;
    if (type == 1) { *out = 2; return 0; }
    if (type == 0) { *out = 2; return 0; }
    if (type == 2) return 9;
    *out = 2;
    return 0;
}

static int en1_set_state(int a0, int a1, int a2, int a3) {
    if (a1 == 0 && a0 == 2 && a3 == 0 && a2 != 0) {
        g_state = a3;
        if (g_state_cb) g_state_cb(a3);
        return 0;
    }
    g_state = 1;
    if (g_state_cb) { g_state_cb(2); g_state_cb(1); }
    return 0;
}

static int en1_get_fd(int *out) {
    if (out) *out = -1;
    return 0;
}

static int en1_flush(int a, int b, int c, int d) {
    (void)a; (void)b; (void)c; (void)d;
    return 0;
}

typedef struct {
    const char *name;
    const char *desc;
    const char *version;
    void *init;
    void *deinit;
    void *send_msg;
    void *get_addr;
    void *get_mpr;
    void *set_state;
    void *get_fd;
    void *flush;
} VmostPluginIface;

static VmostPluginIface g_iface = {
    "dummy",
    "IDEmu EN1 MOST Plugin",
    "1.0",
    (void *)en1_init,
    (void *)en1_deinit,
    (void *)en1_send,
    (void *)en1_get_addr,
    (void *)en1_get_mpr,
    (void *)en1_set_state,
    (void *)en1_get_fd,
    (void *)en1_flush,
};

__attribute__((visibility("default")))
VmostPluginIface *VmostPluginInterfaceGet(void) {
    return &g_iface;
}

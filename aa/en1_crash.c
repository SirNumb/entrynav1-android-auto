/* Fatal-signal reporting for en1_aa. See en1_crash.h. */
#define _GNU_SOURCE
#include "en1_crash.h"

#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* The handler's own stack, so a stack overflow can still be reported. */
#define EN1_ALT_STACK 32768
static char g_altstack[EN1_ALT_STACK];

static const char *g_who = "en1_aa";
static const char *volatile g_where = 0;
static volatile sig_atomic_t g_state = -1;
static volatile sig_atomic_t g_in_handler = 0;

/* --- async-signal-safe string building (no printf) --- */

static size_t put_str(char *buf, size_t n, size_t at, const char *s) {
    if (!s) s = "?";
    while (*s && at + 1 < n) buf[at++] = *s++;
    return at;
}

static size_t put_dec(char *buf, size_t n, size_t at, long v) {
    char tmp[24];
    int i = 0;
    unsigned long u;
    if (v < 0) {
        if (at + 1 < n) buf[at++] = '-';
        u = (unsigned long)(-(v + 1)) + 1UL; /* avoids overflow on LONG_MIN */
    } else {
        u = (unsigned long)v;
    }
    do { tmp[i++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u && i < (int)sizeof(tmp));
    while (i > 0 && at + 1 < n) buf[at++] = tmp[--i];
    return at;
}

static size_t put_hex(char *buf, size_t n, size_t at, uintptr_t v) {
    static const char digits[] = "0123456789abcdef";
    char tmp[2 * sizeof(uintptr_t)];
    int i = 0;
    at = put_str(buf, n, at, "0x");
    do { tmp[i++] = digits[v & 0xf]; v >>= 4; } while (v && i < (int)sizeof(tmp));
    while (i > 0 && at + 1 < n) buf[at++] = tmp[--i];
    return at;
}

static const char *signal_name(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGILL:  return "SIGILL";
        case SIGBUS:  return "SIGBUS";
        case SIGFPE:  return "SIGFPE";
        case SIGABRT: return "SIGABRT";
        default:      return "signal";
    }
}

int en1_crash_format(char *buf, size_t n, const char *who, int sig, int code,
                     const void *addr, const char *where, int state) {
    size_t at = 0;
    if (n == 0) return 0;
    at = put_str(buf, n, at, "[");
    at = put_str(buf, n, at, who ? who : "en1_aa");
    at = put_str(buf, n, at, "] FATAL ");
    at = put_str(buf, n, at, signal_name(sig));
    at = put_str(buf, n, at, " (signal ");
    at = put_dec(buf, n, at, sig);
    at = put_str(buf, n, at, ") code ");
    at = put_dec(buf, n, at, code);
    at = put_str(buf, n, at, " addr ");
    at = put_hex(buf, n, at, (uintptr_t)addr);
    at = put_str(buf, n, at, " where=");
    at = put_str(buf, n, at, where);
    at = put_str(buf, n, at, " state=");
    if (state < 0) at = put_str(buf, n, at, "-");
    else at = put_dec(buf, n, at, state);
    at = put_str(buf, n, at, "\n");
    buf[at < n ? at : n - 1] = 0;
    return (int)at;
}

int en1_crash_line(char *buf, size_t n, int sig, int code, const void *addr) {
    return en1_crash_format(buf, n, g_who, sig, code, addr,
                            (const char *)g_where, (int)g_state);
}

/* --- the handler --- */

static void handler(int sig, siginfo_t *si, void *uc) {
    char buf[256];
    int len;
    ssize_t wr;
    sigset_t set;
    (void)uc;

    /* A fault inside the handler must not loop. */
    if (__atomic_exchange_n(&g_in_handler, 1, __ATOMIC_ACQ_REL)) _exit(128 + sig);

    len = en1_crash_format(buf, sizeof(buf), g_who, sig,
                           si ? si->si_code : 0, si ? si->si_addr : 0,
                           (const char *)g_where, (int)g_state);
    wr = write(STDERR_FILENO, buf, (size_t)len);
    (void)wr;

    /* Re-raise with the default action so the exit status shows the crash. */
    signal(sig, SIG_DFL);
    sigemptyset(&set);
    sigaddset(&set, sig);
    sigprocmask(SIG_UNBLOCK, &set, 0);
    raise(sig);
    _exit(128 + sig);
}

void en1_crash_install(const char *who) {
    static const int sigs[] = { SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT };
    stack_t ss;
    struct sigaction sa;
    unsigned i;

    if (who) g_who = who;

    ss.ss_sp = g_altstack;
    ss.ss_size = sizeof(g_altstack);
    ss.ss_flags = 0;
    sigaltstack(&ss, 0);

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) sigaction(sigs[i], &sa, 0);
}

void en1_crash_mark(const char *where) { g_where = where; }
void en1_crash_state(int state) { g_state = state; }

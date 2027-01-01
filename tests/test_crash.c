/* Host test for en1_crash.c: the crash line text, and that the handler really
 * fires, prints and then lets the signal kill the process.
 *
 * The sanitizers install their own handlers for the deadly signals and would
 * report the deliberate crash below. These turn that off, so our handler is the
 * one that runs and the forced signal is not counted as a sanitizer error. */
const char *__asan_default_options(void) {
    return "handle_segv=0:handle_sigbus=0:handle_sigfpe=0:handle_sigill=0:"
           "handle_abort=0:allow_user_segv_handler=1:report_signal_unsafe=0:abort_on_error=0";
}
const char *__tsan_default_options(void) {
    return "handle_segv=0:handle_sigbus=0:handle_sigfpe=0:handle_sigill=0:"
           "handle_abort=0:report_signal_unsafe=0:abort_on_error=0";
}

#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "en1_crash.h"

/* Fork a child that installs the handler and raises `sig`. Captures the child's
 * stderr into `out` and returns its wait status. */
static int run_child(int sig, char *out, size_t n) {
    int p[2];
    pid_t pid;
    size_t got = 0;
    ssize_t r;
    int status = 0;

    CHECK(pipe(p) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(p[0]);
        dup2(p[1], STDERR_FILENO);
        if (p[1] != STDERR_FILENO) close(p[1]);
        en1_crash_install("en1_aa");
        en1_crash_mark("running");
        en1_crash_state(7);
        raise(sig);
        _exit(0); /* the handler re-raises the default action, so we never get here */
    }
    close(p[1]);
    while (got + 1 < n && (r = read(p[0], out + got, n - 1 - got)) > 0) got += (size_t)r;
    out[got] = 0;
    close(p[0]);
    CHECK(waitpid(pid, &status, 0) == pid);
    return status;
}

int main(void) {
    char buf[256];
    char cap[512];
    int st;

    /* The plain case: a SIGILL with a fault address, a breadcrumb and a state. */
    en1_crash_format(buf, sizeof(buf), "en1_aa", SIGILL, 1, (const void *)0x2a3f4, "running", 7);
    CHECK(strcmp(buf, "[en1_aa] FATAL SIGILL (signal 4) code 1 addr 0x2a3f4 where=running state=7\n") == 0);

    /* No breadcrumb, no known state, unknown signal: "?", "-", "signal". */
    en1_crash_format(buf, sizeof(buf), "x", 99, 0, (const void *)0, (const char *)0, -1);
    CHECK(strcmp(buf, "[x] FATAL signal (signal 99) code 0 addr 0x0 where=? state=-\n") == 0);

    /* A short buffer must be filled safely and stay NUL-terminated (the address
     * sanitizer would catch a write past the end). */
    memset(buf, 'Z', sizeof(buf));
    en1_crash_format(buf, 8, "en1_aa", SIGSEGV, 0, (const void *)0xdeadbeef, "session", 3);
    CHECK(strlen(buf) < 8);
    CHECK(buf[7] == 0);

    /* n == 0: write nothing, touch nothing. */
    CHECK(en1_crash_format(buf, 0, "en1_aa", SIGSEGV, 0, 0, "x", 0) == 0);

    /* en1_crash_line reads the values last set with mark()/state(). */
    en1_crash_mark("connecting");
    en1_crash_state(5);
    en1_crash_line(buf, sizeof(buf), SIGSEGV, 2, (const void *)0xdead);
    CHECK(strcmp(buf, "[en1_aa] FATAL SIGSEGV (signal 11) code 2 addr 0xdead where=connecting state=5\n") == 0);

    /* End to end: the handler fires, prints the line, and the signal still kills
     * the process. */
    st = run_child(SIGSEGV, cap, sizeof(cap));
    CHECK(WIFSIGNALED(st));
    CHECK(WTERMSIG(st) == SIGSEGV);
    CHECK(strstr(cap, "[en1_aa] FATAL SIGSEGV") != 0);
    CHECK(strstr(cap, "where=running") != 0);
    CHECK(strstr(cap, "state=7") != 0);

    /* A sent signal (SIGABRT) is re-raised too, not swallowed. */
    st = run_child(SIGABRT, cap, sizeof(cap));
    CHECK(WIFSIGNALED(st));
    CHECK(WTERMSIG(st) == SIGABRT);
    CHECK(strstr(cap, "[en1_aa] FATAL SIGABRT") != 0);

    DONE("crash");
}

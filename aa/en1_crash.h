/* Fatal-signal reporting for en1_aa.
 *
 * On EntryNav1 a program that hits SIGSEGV, SIGILL, SIGBUS, SIGFPE or SIGABRT
 * just vanishes, with nothing in the log to say where. The first time the wrong
 * build flags put NEON code into the program, that was a silent SIGILL on the
 * unit. This installs a small handler so a crash leaves one line instead:
 *
 *   [en1_aa] FATAL SIGILL (signal 4) code 1 addr 0x0002a3f4 where=running state=7
 *
 * The line carries the faulting address (for SIGILL that is the bad instruction,
 * for SIGSEGV the bad pointer), a breadcrumb set with en1_crash_mark(), and the
 * last session state set with en1_crash_state(). The handler then re-raises the
 * signal with the default action, so the exit status still shows the crash and a
 * core file is written where the unit allows it.
 *
 * Everything the handler touches is async-signal-safe: it only writes to stderr
 * with write(), never printf or malloc. The handler disposition is process-wide,
 * so a fault on any thread is reported. It also runs on a small stack of its own
 * on the thread that called en1_crash_install() (the main thread), so a stack
 * overflow there can still be reported; a stack overflow on another thread cannot.
 */
#ifndef EN1_CRASH_H
#define EN1_CRASH_H

#include <stddef.h>

/* Install the handler. Call once, early in main(). `who` is the prefix shown on
 * the crash line (e.g. "en1_aa"); it must stay valid for the life of the program
 * (a string literal is fine). */
void en1_crash_install(const char *who);

/* Leave a breadcrumb: a short word for where the program is now ("connecting",
 * "session", "running", ...). May be called from any thread. The pointer must
 * stay valid, so pass a string literal. NULL clears it. */
void en1_crash_mark(const char *where);

/* Record the last session state number, shown on the crash line. */
void en1_crash_state(int state);

/* Build the crash line into buf (always NUL-terminated when n > 0). Returns the
 * number of bytes written, not counting the NUL. Pure and async-signal-safe;
 * exposed so the host test can check the text without crashing anything. */
int en1_crash_format(char *buf, size_t n, const char *who, int sig, int code,
                     const void *addr, const char *where, int state);

/* Same, but fills sig/code/addr from the arguments and the rest from the values
 * last given to en1_crash_install/mark/state. Lets the test check the wiring. */
int en1_crash_line(char *buf, size_t n, int sig, int code, const void *addr);

#endif

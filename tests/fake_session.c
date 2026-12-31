/* Stand-in for micro_aap and the USB side, to run the real en1_aa_main.c with a script as the phone.
 * The "phone" sends lines: state <n> | native | projected | lost | bye
 * and gets lines for everything the session was told. Used by test_main.py. */
#include "aap_session.h"
#include "en1_usb_aoa.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
struct aap_session { int fd, state, native; };
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static int g_fd = -1, g_lost;

static void say(const char *what, int v) {
    char b[64];
    int n = snprintf(b, sizeof(b), "%s %d\n", what, v);
    pthread_mutex_lock(&lk);
    if (g_fd >= 0) send(g_fd, b, (size_t)n, MSG_NOSIGNAL);
    pthread_mutex_unlock(&lk);
}
aap_session_t *aap_session_create(int fd) {
    aap_session_t *s = calloc(1, sizeof(*s));
    s->fd = fd; s->state = 2;
    pthread_mutex_lock(&lk); g_fd = fd; pthread_mutex_unlock(&lk);
    g_lost = 0;
    say("hello", 1);
    return s;
}
void aap_session_destroy(aap_session_t *s) {
    pthread_mutex_lock(&lk); g_fd = -1; close(s->fd); pthread_mutex_unlock(&lk);
    free(s);
}
aap_session_state_t aap_session_get_state(const aap_session_t *s) { return (aap_session_state_t)s->state; }
const char *aap_session_get_status_message(const aap_session_t *s) { (void)s; return "test"; }
bool aap_session_process_incoming(aap_session_t *s) {
    char b[256];
    ssize_t n = read(s->fd, b, sizeof(b) - 1);
    if (n <= 0) return false;
    b[n] = 0;
    for (char *sv = NULL, *l = strtok_r(b, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        if (!strncmp(l, "state ", 6)) s->state = atoi(l + 6);
        else if (!strcmp(l, "native")) s->native = 1;
        else if (!strcmp(l, "projected")) s->native = 0;
        else if (!strcmp(l, "lost")) g_lost = 1;
        else if (!strcmp(l, "bye")) return false;
    }
    return true;
}
void aap_session_tick(aap_session_t *s) { (void)s; }
void aap_session_send_key(aap_session_t *s, uint32_t k) { (void)s; say("key", (int)k); }
void aap_session_send_rotary(aap_session_t *s, int32_t d) { (void)s; say("rotary", d); }
void aap_session_set_night_mode(aap_session_t *s, bool n) { (void)s; say("night", n); }
/* As the real one: nothing before the session runs. */
void aap_session_send_audio_focus(aap_session_t *s, bool g) { if (s->state == 7) say("audio", g); }
void aap_microphone_global_stop(void) { say("mic stop", 1); }
void aap_session_request_video_focus(aap_session_t *s, bool p) { s->native = !p; if (p) g_lost = 0; say("focus", p); }
bool aap_session_is_video_focus_native(const aap_session_t *s) { return s->native; }

unsigned long aap_video_get_nal_count(void) { return 0; }
unsigned long aap_video_get_nal_bytes(void) { return 0; }
void aap_video_global_allow(int on) { say("allow", on); }
void aap_video_global_hold(int on) { say("hold", on); }
int aap_video_global_lost_picture(void) { return g_lost; }

/* USB: a connection to $FAKE_USB (address:port). FAKE_OLD=1: was in accessory mode the first time. */
static int g_opens;
int en1_usb_aoa_open(volatile int *run) {
    (void)run;
    char at[64];
    snprintf(at, sizeof(at), "%s", getenv("FAKE_USB"));
    char *port = strchr(at, ':');
    *port++ = 0;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(port)) };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    inet_pton(AF_INET, at, &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) { close(fd); return -1; }
    g_opens++;
    return fd;
}
int en1_usb_aoa_was_adopted(void) { return getenv("FAKE_OLD") && g_opens == 1; }
void en1_usb_aoa_close(int reset) { printf("fake usb: closed, reset=%d\n", reset); }

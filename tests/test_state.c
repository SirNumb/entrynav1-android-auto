/* Screen rules, event queue, controller lines, control commands. */
#include "check.h"
#include "en1_aa_ctl.h"
#include "en1_aa_input.h"
#include "en1_aa_state.h"
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int g_allow = 1;
void aap_video_global_allow(int on) { __atomic_store_n(&g_allow, on, __ATOMIC_SEQ_CST); }
static int allow(void) { return __atomic_load_n(&g_allow, __ATOMIC_SEQ_CST); }

static int pop(int kind, int value) {
    en1_event_t e;
    return en1_event_pop(&e) && e.kind == kind && e.value == value;
}
static int empty(void) { en1_event_t e; return !en1_event_pop(&e); }
static void cmd(const char *c, const char *want) {
    char a[96];
    en1_ctl_command(c, a, sizeof(a));
    if (strcmp(a, want)) fprintf(stderr, "'%s' -> %s", c, a);
    CHECK(!strcmp(a, want));
}
static int talk(const char *path, const char *text, char *out, size_t sz) {
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct timeval tv = { .tv_sec = 3 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    strcpy(a.sun_path, path);
    CHECK(connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
    CHECK(send(fd, text, strlen(text), MSG_NOSIGNAL) == (ssize_t)strlen(text));
    ssize_t n = recv(fd, out, sz - 1, 0);
    out[n > 0 ? n : 0] = 0;
    return fd;
}

int main(void) {
    CHECK(en1_state_init() == 0);

    /* The car always wins. */
    CHECK(en1_screen_shown() && allow());
    en1_screen_car(1);
    CHECK(!en1_screen_shown() && !allow() && en1_screen_car_needs());
    en1_screen_want(1);
    CHECK(!allow());
    en1_screen_car(0);
    CHECK(allow() && !en1_screen_car_needs());
    en1_screen_want(0);
    en1_screen_car(1);
    en1_screen_car(0);
    CHECK(!allow()); /* the driver had left it before */
    en1_screen_want(1);
    CHECK(allow());

    /* Knob: steps add up, the first message only sets the start. */
    en1_input_state_t st;
    memset(&st, 0, sizeof(st));
    en1_input_controller_line(&st, "12:00 E5.01.c10.c.011D2100051E00", 1, 0);
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011D2200081E00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c10.c.011D2300071E00", 1, 0);
    CHECK(pop(EN1_EV_ROTARY, 2) && empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011DFF00001E00", 1, 0); /* not valid: a new start follows */
    en1_input_controller_line(&st, "e5.01.c10.c.011D24FFFF1E00", 1, 0);
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011D2500011E00", 1, 0); /* over the wrap */
    CHECK(pop(EN1_EV_ROTARY, 2) && empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011DFF12341E00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c10.c.011D2612341E00", 1, 0);
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011D2722341E00", 1, 0); /* impossible jump */
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011D2822351E00", 0, 0); /* iDrive has the screen */
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c10.c.011D2922361E00", 1, 0);
    CHECK(pop(EN1_EV_ROTARY, 1) && empty());

    /* Buttons, press only. */
    en1_input_controller_line(&st, "e5.01.c20.c.011D3001001E01", 1, 0);
    CHECK(pop(EN1_EV_KEY, 23));
    en1_input_controller_line(&st, "e5.01.c20.c.011D3100001E01", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3203001E01", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3301001E01", 0, 0);
    CHECK(empty());
    en1_input_controller_line(&st, "e5.01.c20.c.011D3401011D00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3401041D00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3401081D00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3401021D00", 1, 0);
    en1_input_controller_line(&st, "e5.01.c20.c.011D3401000002", 1, 0);
    CHECK(pop(EN1_EV_KEY, 19) && pop(EN1_EV_KEY, 20) && pop(EN1_EV_KEY, 21) && pop(EN1_EV_KEY, 22) && pop(EN1_EV_KEY, 4) && empty());

    /* MENU: "hide" leaves at once, "home" on the second press. */
    en1_input_controller_line(&st, "e5.01.c20.c.011D3501000001", 1, 1000);
    CHECK(empty() && !allow());
    en1_screen_want(1);
    st.menu_mode = EN1_MENU_HOME;
    en1_input_controller_line(&st, "e5.01.c20.c.011D3501000001", 1, 5000);
    CHECK(pop(EN1_EV_KEY, 3) && allow());
    en1_input_controller_line(&st, "e5.01.c20.c.011D3501000001", 1, 5701);
    CHECK(pop(EN1_EV_KEY, 3) && allow()); /* too late for a double press */
    en1_input_controller_line(&st, "e5.01.c20.c.011D3501000001", 1, 6401);
    CHECK(empty() && !allow());
    en1_screen_want(1);

    /* Broken lines. */
    const char *junk[] = { "", "e5.01.", "e5.01.c10", "e5.01.c10.c.", "e5.01.c10.c.0", "e5.01.c20.c.zz", "e5.01.c20.c.011D34010",
                           "e5.02.c20.c.011D3501000001", "e5.01.ffffffffffff.c.00112233445566778899" };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) en1_input_controller_line(&st, junk[i], 1, 0);
    CHECK(empty() && allow());

    /* Commands. */
    cmd("car on", "ok\n"); CHECK(!allow());
    cmd("show", "ok\n"); CHECK(!allow());
    cmd("status", "shown=0 wanted=1 car=1 state=-1\n");
    cmd("car off\r", "ok\n"); CHECK(allow());
    cmd("hide", "ok\n"); CHECK(!allow());
    cmd("show", "ok\n"); CHECK(allow());
    cmd("night on", "ok\n"); cmd("night off", "ok\n"); cmd("audio off", "ok\n");
    cmd("key 87", "ok\n"); cmd("rotary -3", "ok\n");
    CHECK(pop(EN1_EV_NIGHT, 0) && pop(EN1_EV_AUDIO, 0) && pop(EN1_EV_KEY, 87) && pop(EN1_EV_ROTARY, -3) && empty());
    const char *bad[] = { "", " ", "car", "car maybe", "car on now", "key", "key 0", "key -1", "key 9x", "key 999999999",
                          "rotary 0", "rotary 65", "night", "show me", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) cmd(bad[i], "err unknown command\n");
    CHECK(empty() && allow());
    for (int i = 0; i < 64; i++) cmd("key 23", "ok\n");
    cmd("key 23", "err busy\n");
    for (int i = 0; i < 64; i++) CHECK(pop(EN1_EV_KEY, 23));
    CHECK(empty());

    /* The socket itself. */
    char path[64], out[256];
    struct stat sb;
    snprintf(path, sizeof(path), "/tmp/en1_test_%d.sock", (int)getpid());
    CHECK(en1_ctl_start(path));
    CHECK(stat(path, &sb) == 0 && (sb.st_mode & 0777) == 0600);
    en1_ctl_set_state(7);
    int idle[10];
    for (int i = 0; i < 10; i++) { idle[i] = talk(path, "status\n", out, sizeof(out)); CHECK(strstr(out, "state=7")); }
    int fd = talk(path, "car on\n", out, sizeof(out)); /* ten forgotten connections do not lock it out */
    CHECK(!strcmp(out, "ok\n") && !allow());
    close(fd);
    usleep(300000);
    CHECK(!allow()); /* a closed connection is no "car off" */
    fd = talk(path, "car off\n", out, sizeof(out));
    CHECK(allow());
    char big[400];
    memset(big, 'x', sizeof(big));
    send(fd, big, sizeof(big), MSG_NOSIGNAL);
    CHECK(recv(fd, out, sizeof(out), 0) <= 0); /* thrown out */
    close(fd);
    for (int i = 0; i < 10; i++) close(idle[i]);
    en1_ctl_stop();
    CHECK(stat(path, &sb) != 0);
    CHECK(!en1_ctl_start("/nonexistent/dir/x.sock"));
    DONE("state, controller, control socket");
}

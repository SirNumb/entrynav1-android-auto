/* Local control socket (--ctl <path>), so that other programs can work with en1_aa from outside.
 *
 * Unix stream socket, only for the user that runs en1_aa (root on the unit). One command per line,
 * one answer per line ("ok", "err <reason>", or the status):
 *   show | hide          Android Auto on the screen or in the background
 *   car on | car off     the car needs the screen (camera, parking view) / gives it back; always wins over show
 *   night on | night off dark or light look on the phone
 *   audio off | audio on another source needs the speakers: the phone pauses / may play again
 *   key <code>           Android keycode, press and release
 *   rotary <steps>       knob steps, clockwise is positive
 *   status               shown, wanted, car, session state
 */
#ifndef EN1_AA_CTL_H
#define EN1_AA_CTL_H

#include <stddef.h>

int en1_ctl_start(const char *path);
void en1_ctl_stop(void);
void en1_ctl_set_state(int session_state); /* for "status", -1 = no session */

/* One command, exported for the tests. */
void en1_ctl_command(const char *line, char *answer, size_t sz);

#endif

/* iDrive controller, read from BMW's vmostctl. */
#ifndef EN1_AA_INPUT_H
#define EN1_AA_INPUT_H

#include <stdint.h>

/* What the MENU button does while Android Auto is on the screen. */
#define EN1_MENU_HIDE 0 /* back to iDrive at once */
#define EN1_MENU_HOME 1 /* first press: home screen of Android Auto, second press within 700 ms: iDrive */

/* State of the line parser. All zero is a valid start. */
typedef struct {
    int have_pos;
    uint16_t last_pos;
    int menu_mode;
    int64_t menu_ms; /* time of the last MENU press, 0 = none */
} en1_input_state_t;

/* One line of vmostctl. shown = Android Auto is on the screen. Exported for the tests. */
void en1_input_controller_line(en1_input_state_t *st, const char *line, int shown, int64_t now_ms);

int en1_input_start(int menu_mode);
void en1_input_stop(void);

#endif

/* Shared state of en1_aa: who may use the screen, and events for the main thread.
 *
 * Screen rule: Android Auto is shown only when the driver wants it AND the car does not need the
 * screen. The car always wins (reversing camera, parking view).
 *
 * micro_aap is not made for calls from several threads, so controller and control socket only queue
 * events here. The main thread takes them out and talks to the session.
 */
#ifndef EN1_AA_STATE_H
#define EN1_AA_STATE_H

#include <stdint.h>

typedef enum {
    EN1_EV_KEY = 1,  /* value = Android keycode */
    EN1_EV_ROTARY,   /* value = steps, clockwise is positive */
    EN1_EV_NIGHT,    /* value = 1 night, 0 day */
    EN1_EV_AUDIO     /* value = 1 phone may play, 0 phone must pause */
} en1_event_kind_t;

typedef struct {
    int kind;
    int value;
} en1_event_t;

int64_t en1_now_ms(void);

/* Wake pipe: readable while the main thread has something to do. */
int en1_state_init(void);
int en1_wake_fd(void);
void en1_wake(void);
void en1_wake_drain(void);

/* Events. push returns 0 when the queue is full (the event is dropped). */
int en1_event_push(int kind, int value);
int en1_event_pop(en1_event_t *out);

/* Screen. These may be called from any thread; hiding takes effect before they return. */
void en1_screen_want(int on);
void en1_screen_car(int on);
int en1_screen_shown(void);
int en1_screen_wanted(void);
int en1_screen_car_needs(void);

#endif

/* Test stand-in for micro_aap: only the names and types that en1_aa uses. */
#ifndef TEST_AAP_SESSION_H
#define TEST_AAP_SESSION_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct aap_session aap_session_t;
typedef enum {
    AAP_SESSION_STATE_IDLE = 0, AAP_SESSION_STATE_CONNECTING, AAP_SESSION_STATE_VERSION_HANDSHAKE,
    AAP_SESSION_STATE_TLS_HANDSHAKE, AAP_SESSION_STATE_AUTH, AAP_SESSION_STATE_SERVICE_DISCOVERY,
    AAP_SESSION_STATE_CHANNELS_OPENING, AAP_SESSION_STATE_RUNNING, AAP_SESSION_STATE_DISCONNECTED,
    AAP_SESSION_STATE_ERROR
} aap_session_state_t;
aap_session_t *aap_session_create(int fd);
void aap_session_destroy(aap_session_t *s);
aap_session_state_t aap_session_get_state(const aap_session_t *s);
const char *aap_session_get_status_message(const aap_session_t *s);
bool aap_session_process_incoming(aap_session_t *s);
void aap_session_tick(aap_session_t *s);
void aap_session_send_key(aap_session_t *s, uint32_t keycode);
void aap_session_send_rotary(aap_session_t *s, int32_t delta);
void aap_session_set_night_mode(aap_session_t *s, bool night);
void aap_session_send_audio_focus(aap_session_t *s, bool gain);
void aap_session_request_video_focus(aap_session_t *s, bool projected);
bool aap_session_is_video_focus_native(const aap_session_t *s);
#endif

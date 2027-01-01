/* Test stand-in for micro_aap. */
#ifndef TEST_AAP_MICROPHONE_H
#define TEST_AAP_MICROPHONE_H
#include "aap_session.h"
typedef struct aap_microphone aap_microphone_t;
typedef void (*aap_microphone_data_cb_t)(aap_session_t *s, uint64_t timestamp_us, const uint8_t *data, size_t len);
aap_microphone_t *aap_microphone_create(const char *device_name);
void aap_microphone_destroy(aap_microphone_t *m);
bool aap_microphone_start(aap_microphone_t *m, aap_session_t *s, aap_microphone_data_cb_t cb);
void aap_microphone_stop(aap_microphone_t *m);
bool aap_microphone_is_capturing(const aap_microphone_t *m);
#endif

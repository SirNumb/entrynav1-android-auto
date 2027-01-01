/* Test stand-in for micro_aap. */
#ifndef TEST_AAP_AUDIO_H
#define TEST_AAP_AUDIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct aap_audio_sink aap_audio_sink_t;
aap_audio_sink_t *aap_audio_sink_create(const char *device_name, uint32_t sample_rate, uint32_t channels);
void aap_audio_sink_destroy(aap_audio_sink_t *s);
bool aap_audio_sink_open(aap_audio_sink_t *s);
void aap_audio_sink_close(aap_audio_sink_t *s);
void aap_audio_sink_flush(aap_audio_sink_t *s);
void aap_audio_sink_prepare(aap_audio_sink_t *s);
bool aap_audio_sink_write(aap_audio_sink_t *s, const uint8_t *pcm_data, size_t pcm_len);
void aap_audio_sink_set_eq(aap_audio_sink_t *s, int bass_db, int mid_db, int treble_db, bool loudness);
size_t aap_audio_sink_queued_buffers(const aap_audio_sink_t *s);
#endif

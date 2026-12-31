/* Test stand-in for micro_aap. */
#ifndef TEST_AAP_VIDEO_H
#define TEST_AAP_VIDEO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct aap_video_sink aap_video_sink_t;
aap_video_sink_t *aap_video_sink_create(void);
void aap_video_sink_destroy(aap_video_sink_t *s);
bool aap_video_sink_open(aap_video_sink_t *s);
void aap_video_sink_close(aap_video_sink_t *s);
bool aap_video_sink_decode(aap_video_sink_t *s, const uint8_t *data, size_t len);
void aap_video_sink_set_visible(aap_video_sink_t *s, bool v);
bool aap_video_sink_failed(const aap_video_sink_t *s);
#endif

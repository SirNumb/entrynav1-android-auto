/* Microphone and unused WPP Wi-Fi stubs matching micro_aap headers.
 * Audio playback now lives in aap_audio_en1.c (en1.aud -> Windows waveOut).
 */
#include "aap_microphone.h"
#include "aap_wifi_setup.h"
#include <stdlib.h>

struct aap_microphone { int active; };
aap_microphone_t *aap_microphone_create(const char *d) { (void)d; return calloc(1, sizeof(struct aap_microphone)); }
void aap_microphone_destroy(aap_microphone_t *m) { free(m); }
bool aap_microphone_start(aap_microphone_t *m, aap_session_t *s, aap_microphone_data_cb_t cb) { (void)m;(void)s;(void)cb; return true; }
void aap_microphone_stop(aap_microphone_t *m) { if (m) m->active = 0; }
bool aap_microphone_is_capturing(const aap_microphone_t *m) { return m ? m->active != 0 : false; }

bool aap_wifi_is_ap_up(void) { return false; }
bool aap_wifi_ensure_ap_up(void) { return false; }
void aap_wifi_teardown_ap(void) {}
bool aap_wifi_get_bssid(char *out, size_t sz) { if (out && sz) out[0] = 0; return false; }
bool aap_wifi_setup_handshake(int fd, const char *ip, uint16_t port, const char *ssid, const char *pw, const char *bssid, int sec) {
    (void)fd;(void)ip;(void)port;(void)ssid;(void)pw;(void)bssid;(void)sec;
    return false;
}

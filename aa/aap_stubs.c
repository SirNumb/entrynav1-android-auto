/* Unused WPP Wi-Fi stubs matching micro_aap headers.
 * Audio playback lives in aap_audio_en1.c, the microphone in aap_mic_en1.c.
 */
#include "aap_wifi_setup.h"

bool aap_wifi_is_ap_up(void) { return false; }
bool aap_wifi_ensure_ap_up(void) { return false; }
void aap_wifi_teardown_ap(void) {}
bool aap_wifi_get_bssid(char *out, size_t sz) { if (out && sz) out[0] = 0; return false; }
bool aap_wifi_setup_handshake(int fd, const char *ip, uint16_t port, const char *ssid, const char *pw, const char *bssid, int sec) {
    (void)fd;(void)ip;(void)port;(void)ssid;(void)pw;(void)bssid;(void)sec;
    return false;
}

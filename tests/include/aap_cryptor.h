/* Test stand-in for micro_aap. */
#ifndef TEST_AAP_CRYPTOR_H
#define TEST_AAP_CRYPTOR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct aap_cryptor aap_cryptor_t;
aap_cryptor_t *aap_cryptor_create(void);
void aap_cryptor_destroy(aap_cryptor_t *c);
bool aap_cryptor_is_active(const aap_cryptor_t *c);
bool aap_cryptor_do_handshake(aap_cryptor_t *c);
size_t aap_cryptor_read_handshake(aap_cryptor_t *c, uint8_t *out_buf, size_t max_len);
size_t aap_cryptor_write_handshake(aap_cryptor_t *c, const uint8_t *in_buf, size_t in_len);
size_t aap_cryptor_encrypt(aap_cryptor_t *c, const uint8_t *plain, size_t plain_len, uint8_t *cipher_buf, size_t max_cipher_len);
size_t aap_cryptor_decrypt(aap_cryptor_t *c, const uint8_t *cipher, size_t cipher_len, uint8_t *plain_buf, size_t max_plain_len);
#endif

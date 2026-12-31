/* Drop-in mbedTLS 3.6.3 implementation of aap_cryptor.h for HU_ENTRYNAV (pure C, zero OpenSSL).
 * Uses the exact same memory-BIO semantics as aap_cryptor.c and the Google Automotive Link
 * reference client certificate + private key.
 */
#include "aap_cryptor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/pk.h"
#include "mbedtls/error.h"
#include "mbedtls/version.h"

static const char kCertificate[] =
"-----BEGIN CERTIFICATE-----\n"
"MIIDJTCCAg0CAnZTMA0GCSqGSIb3DQEBCwUAMFsxCzAJBgNVBAYTAlVTMRMwEQYD\n"
"VQQIDApDYWxpZm9ybmlhMRYwFAYDVQQHDA1Nb3VudGFpbiBWaWV3MR8wHQYDVQQK\n"
"DBZHb29nbGUgQXV0b21vdGl2ZSBMaW5rMB4XDTE0MDcwODIyNDkxOFoXDTQ0MDcw\n"
"NzIyNDkxOFowVTELMAkGA1UEBhMCVVMxCzAJBgNVBAgMAkNBMRYwFAYDVQQHDA1N\n"
"b3VudGFpbiBWaWV3MSEwHwYDVQQKDBhHb29nbGUtQW5kcm9pZC1SZWZlcmVuY2Uw\n"
"ggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQCpqQmvoDW/XsREoj20dRcM\n"
"qJGWh8RlUoHB8CpBpsoqV4nAuvNngkyrdpCf1yg0fVAp2Ugj5eOtzbiN6BxoNHpP\n"
"giZ64pc+JRlwjmyHpssDaHzP+zHZM7acwMcroNVyynSzpiydEDyx/KPtEz5AsKi7\n"
"c7AYYEtnCmAnK/waN1RT5KdZ9f97D9NeF7Ljdk+IKFROJh7Nv/YGiv9GdPZh/ezS\n"
"m2qhD3gzdh9PYs2cu0u+N17PYpSYB7vXPcYa/gmIVipIJ5RuMQVBWrCgtfzwKPqb\n"
"nJQVykm8LnysK+8RCgmPLN3uhsZx6Whax2TVXb1q68DoiaFPhvMfPr2i/9IKaC69\n"
"AgMBAAEwDQYJKoZIhvcNAQELBQADggEBAIpfjQriEtbpUyWLoOOfJsjFN04+ajq9\n"
"1XALCPd+2ixWHZIBJiucrrf0H7OgY7eFnNbU0cRqiDZHI8BtvzFxNi/JgXqCmSHR\n"
"rlaoIsITfqo8KHwcAMs4qWTeLQmkTXBZYz0M3HwC7N1vOGjAJJN5qENIm1Jq+/3c\n"
"fxVg2zhHPKY8qtdgl73YIXb9Xx3WmPCBeRBCKJncj0Rq14uaOjWXRyBgbmdzMXJz\n"
"FGPHx3wN04JqGyfPFlDazXExFQwuAryjoYBRdxPxGufeQCp3am4xxI2oxNIzR+4L\n"
"nOcDhgU1B7sbkVzbKj5gjdOQAmxnKCfBtUNB63a7yzGPYGPIwlBsm54=\n"
"-----END CERTIFICATE-----\n";

static const char kPrivateKey[] =
"-----BEGIN PRIVATE KEY-----\n"
"MIIEvQIBADANBgkqhkiG9w0BAQEFAASCBKcwggSjAgEAAoIBAQCpqQmvoDW/XsRE\n"
"oj20dRcMqJGWh8RlUoHB8CpBpsoqV4nAuvNngkyrdpCf1yg0fVAp2Ugj5eOtzbiN\n"
"6BxoNHpPgiZ64pc+JRlwjmyHpssDaHzP+zHZM7acwMcroNVyynSzpiydEDyx/KPt\n"
"Ez5AsKi7c7AYYEtnCmAnK/waN1RT5KdZ9f97D9NeF7Ljdk+IKFROJh7Nv/YGiv9G\n"
"dPZh/ezSm2qhD3gzdh9PYs2cu0u+N17PYpSYB7vXPcYa/gmIVipIJ5RuMQVBWrCg\n"
"tfzwKPqbnJQVykm8LnysK+8RCgmPLN3uhsZx6Whax2TVXb1q68DoiaFPhvMfPr2i\n"
"/9IKaC69AgMBAAECggEAbBoW3963IG6jpA+0PW11+EzYJw/u5ZiCsS3z3s0Fd6E7\n"
"VqBIQyXU8FOlpxMSvQ8zqtaVjroGLlIsS88feo4leM+28Qm70I8W/I7jPDPcmxlS\n"
"nbqycnDu5EY5IeVi27eAUI+LUbBs3APb900Rl2p4uKfoBkAlC0yjI5J1GcczZhf7\n"
"RDh1wGgFWZI+ljiSrfpdiA4XmcZ9c7FlO5+NTotZzYeNx1iZprajV1/dlDy8UWEk\n"
"woWtppeGzUf3HHgl8yay62ub2vo5I1Z7Z98Roq8KC1o7k2IXOrHztCl3X03gMwlI\n"
"F4WQ6Fx5LZDU9dfaPhzkutekVgbtO9SzHgb3NXCZwQKBgQDcSS/OLll18ssjBwc7\n"
"PsdaIFIPlF428Tk8qezEnDmHS6xeztkGnpOlilk9jYSsVUbQmq8MwBSjfMVH95B0\n"
"w0yyfOYqjgTocg4lRCoPuBdnuBY/lU1Lws4FoGsGMNFkHWjHzl622mavkJiDzWA+\n"
"CORPUllS/DnPKJnZk2n0zZRKaQKBgQDFKqvePMx/a/ayQ09UZYxov0vwRyNkHevm\n"
"wEGQjOiHKozWvLqWhCvFtwo+VqHqmCw95cYUpg1GvppB6Lnw2uHgWAWxr3ugDjaR\n"
"YSqG/L7FG6FDF+1sPvBuxNpBmto59TI1fBFmU9VBGLDnr1M27qH3KTWlA3lCsovV\n"
"6Dbk7D+vNQKBgE6GgFYdS6KyFBu+a6OA84t7LgWDvDoVr3Oil1ZW4mMKZL2/OroT\n"
"WUqPkNRSWFMeawn9uhzvc+v7lE/dPk+BNxwBTgMpcTJzRfue2ueTljRQ+Q1daZpy\n"
"LQLwdnZUfLAVk752IGlKXYSEJPoHAiHbBZgJIPJmGy1vqbhXxlOP3SbRAoGBAJoA\n"
"Q2/5gy0/sdf5FRxxmOM0D+dkWTNY36pDnrJ+LR1uUcVkckUghWQQHRMl7aBkLaJH\n"
"N5lnPdV1CN3UHnAPNwBZIFFyJJiWoW6aO3JmNceVVjcmmE7FNlz+qw81GaDNcOMv\n"
"vhN0BYyr8Xl1iwTMDXwVFw6FkRBUjz6L+1yBXxjFAoGAJZcU+tEM1+gHPCqHK2bP\n"
"kfYOCyEAro4zY/VWXZKHgCoPau8Uc9+vFu2QVMb5kVyLTdyRLQKpooR6f8En6utS\n"
"/G15YuqRYqzSTrMBzpRrqIwbgKI9RHNPAvhtVAmXnwsYDPIQ1rrELK6WzTjUySRd\n"
"7gyCoq+DlY7ZKDa7FUz05Ek=\n"
"-----END PRIVATE KEY-----\n";

#define MEM_BIO_CAP (32 * 1024)

typedef struct {
    uint8_t data[MEM_BIO_CAP];
    size_t head;
    size_t len;
} mem_bio_t;

static size_t mbio_write(mem_bio_t *b, const uint8_t *src, size_t n) {
    if (b->head + b->len + n > MEM_BIO_CAP) {
        if (b->head > 0) {
            memmove(b->data, b->data + b->head, b->len);
            b->head = 0;
        }
        if (b->len + n > MEM_BIO_CAP) {
            n = MEM_BIO_CAP - b->len;
        }
    }
    if (n == 0) return 0;
    memcpy(b->data + b->head + b->len, src, n);
    b->len += n;
    return n;
}

static size_t mbio_read(mem_bio_t *b, uint8_t *dst, size_t n) {
    if (n > b->len) n = b->len;
    if (n == 0) return 0;
    memcpy(dst, b->data + b->head, n);
    b->head += n;
    b->len -= n;
    if (b->len == 0) b->head = 0;
    return n;
}

struct aap_cryptor {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cert;
    mbedtls_pk_context pkey;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mem_bio_t in_bio;
    mem_bio_t out_bio;
    bool is_active;
};

static int bio_send_cb(void *ctx, const unsigned char *buf, size_t len) {
    aap_cryptor_t *c = (aap_cryptor_t *)ctx;
    size_t w = mbio_write(&c->out_bio, buf, len);
    return w > 0 ? (int)w : MBEDTLS_ERR_SSL_WANT_WRITE;
}

static int bio_recv_cb(void *ctx, unsigned char *buf, size_t len) {
    aap_cryptor_t *c = (aap_cryptor_t *)ctx;
    if (c->in_bio.len == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    return (int)mbio_read(&c->in_bio, buf, len);
}

aap_cryptor_t *aap_cryptor_create(void) {
    aap_cryptor_t *c = (aap_cryptor_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;

    printf("[AA] encryption: mbedTLS %s\n", MBEDTLS_VERSION_STRING_FULL);
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->cert);
    mbedtls_pk_init(&c->pkey);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_ctr_drbg_init(&c->drbg);

    const char *pers = "en1_aa_aap";
    int ret = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                    (const unsigned char *)pers, strlen(pers));
    if (ret != 0) goto fail;

    ret = mbedtls_x509_crt_parse(&c->cert, (const unsigned char *)kCertificate, sizeof(kCertificate));
    if (ret != 0) goto fail;

    ret = mbedtls_pk_parse_key(&c->pkey, (const unsigned char *)kPrivateKey, sizeof(kPrivateKey),
                               NULL, 0, mbedtls_ctr_drbg_random, &c->drbg);
    if (ret != 0) goto fail;

    ret = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                      MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) goto fail;

    /* Match AA protocol TLS 1.2 mutual auth (phone uses self-signed cert) */
    mbedtls_ssl_conf_min_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
    ret = mbedtls_ssl_conf_own_cert(&c->conf, &c->cert, &c->pkey);
    if (ret != 0) goto fail;

    ret = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (ret != 0) goto fail;

    mbedtls_ssl_set_bio(&c->ssl, c, bio_send_cb, bio_recv_cb, NULL);
    return c;

fail:
    {
        char err[128] = {0};
        mbedtls_strerror(ret, err, sizeof(err));
        fprintf(stderr, "[AA] mbedTLS init error -0x%04x: %s\n", (unsigned)(-ret), err);
    }
    aap_cryptor_destroy(c);
    return NULL;
}

void aap_cryptor_destroy(aap_cryptor_t *c) {
    if (!c) return;
    mbedtls_ssl_free(&c->ssl);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_x509_crt_free(&c->cert);
    mbedtls_pk_free(&c->pkey);
    mbedtls_ctr_drbg_free(&c->drbg);
    mbedtls_entropy_free(&c->entropy);
    free(c);
}

bool aap_cryptor_is_active(const aap_cryptor_t *c) {
    return c ? c->is_active : false;
}

bool aap_cryptor_do_handshake(aap_cryptor_t *c) {
    if (!c) return false;
    if (c->is_active) return true;
    int ret = mbedtls_ssl_handshake(&c->ssl);
    if (ret == 0) {
        c->is_active = true;
        printf("[AA] TLS 1.2 handshake complete (%s)\n", mbedtls_ssl_get_ciphersuite(&c->ssl));
        fflush(stdout);
        return true;
    }
    if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return false;
    }
    char err[128] = {0};
    mbedtls_strerror(ret, err, sizeof(err));
    fprintf(stderr, "[AA] TLS handshake error -0x%04x: %s\n", (unsigned)(-ret), err);
    return false;
}

size_t aap_cryptor_read_handshake(aap_cryptor_t *c, uint8_t *out_buf, size_t max_len) {
    if (!c || !out_buf) return 0;
    return mbio_read(&c->out_bio, out_buf, max_len);
}

size_t aap_cryptor_write_handshake(aap_cryptor_t *c, const uint8_t *in_buf, size_t in_len) {
    if (!c || !in_buf || in_len == 0) return 0;
    return mbio_write(&c->in_bio, in_buf, in_len);
}

size_t aap_cryptor_encrypt(aap_cryptor_t *c, const uint8_t *plain, size_t plain_len,
                           uint8_t *cipher_buf, size_t max_cipher_len) {
    if (!c || !plain || plain_len == 0 || !cipher_buf) return 0;
    size_t done = 0;
    while (done < plain_len) {
        int w = mbedtls_ssl_write(&c->ssl, plain + done, plain_len - done);
        if (w < 0) {
            /* The buffer only empties after this function, so trying again would never end. */
            fprintf(stderr, "[AA] mbedtls_ssl_write err -0x%04x (%zu bytes)\n", (unsigned)(-w), plain_len);
            return 0;
        }
        done += (size_t)w;
    }
    if (c->out_bio.len > max_cipher_len) {
        fprintf(stderr, "[AA] cipher overflow %zu > %zu\n", c->out_bio.len, max_cipher_len);
        c->out_bio.head = 0;
        c->out_bio.len = 0;
        return 0;
    }
    return mbio_read(&c->out_bio, cipher_buf, max_cipher_len);
}

size_t aap_cryptor_decrypt(aap_cryptor_t *c, const uint8_t *cipher, size_t cipher_len,
                           uint8_t *plain_buf, size_t max_plain_len) {
    if (!c || !cipher || cipher_len == 0 || !plain_buf) return 0;
    if (mbio_write(&c->in_bio, cipher, cipher_len) != cipher_len) {
        /* A record with a hole can never be read again, so the session is lost. Say so once. */
        fprintf(stderr, "[AA] input buffer full, encrypted data lost\n");
        return 0;
    }
    size_t total = 0;
    while (total < max_plain_len) {
        int r = mbedtls_ssl_read(&c->ssl, plain_buf + total, max_plain_len - total);
        if (r > 0) {
            total += (size_t)r;
            continue;
        }
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) break;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) break;
        fprintf(stderr, "[AA] mbedtls_ssl_read err -0x%04x\n", (unsigned)(-r));
        return 0;
    }
    return total;
}

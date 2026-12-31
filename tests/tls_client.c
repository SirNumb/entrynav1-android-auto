/* Used by test_tls.py: the real cryptor on stdin/stdout. After the handshake it sends back what comes. */
#include "aap_cryptor.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static uint8_t in[70000], plain[70000], out[70000];
int main(void) {
    int sock = dup(1);
    dup2(2, 1); /* the cryptor prints to stdout */
    aap_cryptor_t *c = aap_cryptor_create();
    if (!c) return 3;
    while (!aap_cryptor_do_handshake(c)) {
        size_t n = aap_cryptor_read_handshake(c, out, sizeof(out));
        if (n && write(sock, out, n) != (ssize_t)n) return 4;
        ssize_t r = read(0, in, 4096);
        if (r <= 0) return 5;
        aap_cryptor_write_handshake(c, in, (size_t)r);
    }
    size_t n = aap_cryptor_read_handshake(c, out, sizeof(out));
    if (n && write(sock, out, n) != (ssize_t)n) return 4;
    if (!aap_cryptor_is_active(c)) return 6;
    /* Tell the other side, as the real login does. Data sent earlier could arrive with the handshake. */
    n = aap_cryptor_encrypt(c, (const uint8_t *)"!", 1, out, sizeof(out));
    if (n == 0 || write(sock, out, n) != (ssize_t)n) return 7;
    for (;;) {
        ssize_t r = read(0, in, 1000);
        if (r <= 0) break;
        size_t p = aap_cryptor_decrypt(c, in, (size_t)r, plain, sizeof(plain));
        if (p == 0) continue;
        size_t e = aap_cryptor_encrypt(c, plain, p, out, sizeof(out));
        if (e == 0 || write(sock, out, e) != (ssize_t)e) return 7;
    }
    /* Too much plain text for the buffer: an error, not an endless loop. Garbage: an error. */
    alarm(10);
    memset(plain, 7, sizeof(plain));
    if (aap_cryptor_encrypt(c, plain, sizeof(plain), out, sizeof(out)) != 0) return 8;
    memset(in, 0x55, sizeof(in));
    if (aap_cryptor_decrypt(c, in, sizeof(in), plain, sizeof(plain)) != 0) return 9;
    if (aap_cryptor_decrypt(c, in, 500, plain, sizeof(plain)) != 0) return 10;
    aap_cryptor_destroy(c);
    aap_cryptor_destroy(NULL);
    return 0;
}

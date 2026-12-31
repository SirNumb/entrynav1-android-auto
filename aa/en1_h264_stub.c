#include <stdint.h>
#include <stddef.h>
typedef struct en1_h264_dec en1_h264_dec_t;
en1_h264_dec_t *en1_h264_create(void) { return NULL; }
void en1_h264_destroy(en1_h264_dec_t *h) { (void)h; }
int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *nal, size_t len,
                    const uint8_t **oy, const uint8_t **ou, const uint8_t **ov,
                    int *ow, int *oh, int *osy, int *osuv) {
    (void)h;(void)nal;(void)len;(void)oy;(void)ou;(void)ov;(void)ow;(void)oh;(void)osy;(void)osuv;
    return 0;
}

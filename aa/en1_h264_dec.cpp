/* Minimal C wrapper around Cisco OpenH264 v2.5.0 decoder (pure C++, zero NEON). */
#include "codec_api.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern "C" {

typedef struct en1_h264_dec {
    ISVCDecoder *dec;
} en1_h264_dec_t;

en1_h264_dec_t *en1_h264_create(void) {
    ISVCDecoder *dec = nullptr;
    if (WelsCreateDecoder(&dec) != 0 || !dec) {
        fprintf(stderr, "[AA-H264] WelsCreateDecoder failed\n");
        return nullptr;
    }
    /* No DECODER_OPTION_NUM_OF_THREADS: its threads still read a packet after the decode call has returned,
     * when it is freed here. Set after Initialize it even drops the decoder that was just set up. */
    SDecodingParam param;
    memset(&param, 0, sizeof(param));
    param.uiTargetDqLayer = 255;
    param.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    if (dec->Initialize(&param) != cmResultSuccess) {
        fprintf(stderr, "[AA-H264] Initialize failed\n");
        WelsDestroyDecoder(dec);
        return nullptr;
    }
    auto *h = (en1_h264_dec_t *)calloc(1, sizeof(en1_h264_dec_t));
    if (!h) {
        dec->Uninitialize();
        WelsDestroyDecoder(dec);
        return nullptr;
    }
    h->dec = dec;
    return h;
}

void en1_h264_destroy(en1_h264_dec_t *h) {
    if (!h) return;
    if (h->dec) {
        h->dec->Uninitialize();
        WelsDestroyDecoder(h->dec);
    }
    free(h);
}

/* Returns 1 if a decoded YUV420p frame is ready in out_y/out_u/out_v. */
int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *nal, size_t len,
                    const uint8_t **out_y, const uint8_t **out_u, const uint8_t **out_v,
                    int *out_w, int *out_h, int *out_sy, int *out_suv) {
    if (!h || !h->dec || !nal || len == 0) return 0;
    unsigned char *dst[3] = { nullptr, nullptr, nullptr };
    SBufferInfo info;
    memset(&info, 0, sizeof(info));
    DECODING_STATE st = h->dec->DecodeFrameNoDelay(nal, (int)len, dst, &info);
    if (st != dsErrorFree && (st & dsBitstreamError)) {
        return 0;
    }
    if (info.iBufferStatus == 1 && dst[0] && dst[1] && dst[2]) {
        *out_y = dst[0];
        *out_u = dst[1];
        *out_v = dst[2];
        *out_w = info.UsrData.sSystemBuffer.iWidth;
        *out_h = info.UsrData.sSystemBuffer.iHeight;
        *out_sy = info.UsrData.sSystemBuffer.iStride[0];
        *out_suv = info.UsrData.sSystemBuffer.iStride[1];
        return 1;
    }
    return 0;
}

} /* extern "C" */

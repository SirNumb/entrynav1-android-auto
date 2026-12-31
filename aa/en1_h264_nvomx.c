/* NVIDIA Tegra 2 OpenMAX IL 1.1.2 hardware H.264 decoder for EntryNav1 (en1_aa_hw).
 * Uses dlopen("libnvomx.so") -> "OMX.Nvidia.h264.decode" on Tegra 2 VDE (/dev/nvhost-ctrl).
 * Implements the exact 3-function en1_h264_* ABI used by aap_video_gl.c (zero link-time dep).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Minimal standard OpenMAX IL 1.1.2 ABI definitions (32-bit ARM EABI) */
typedef uint32_t OMX_U32;
typedef int32_t  OMX_S32;
typedef uint8_t  OMX_U8;
typedef int64_t  OMX_TICKS;
typedef void    *OMX_PTR;
typedef void    *OMX_HANDLETYPE;
typedef char    *OMX_STRING;
typedef OMX_U32  OMX_ERRORTYPE;
typedef OMX_U32  OMX_BOOL;

#define OMX_ErrorNone                0x00000000u
#define OMX_CommandStateSet          0u
#define OMX_CommandPortDisable       2u
#define OMX_CommandPortEnable        3u
#define OMX_StateLoaded              1u
#define OMX_StateIdle                2u
#define OMX_StateExecuting           3u
#define OMX_EventCmdComplete         0u
#define OMX_EventError               1u
#define OMX_EventPortSettingsChanged 3u

#define OMX_IndexParamPortDefinition 0x02000001u
#define OMX_VIDEO_CodingAVC          7u
#define OMX_COLOR_FormatYUV420Planar 19u

#define OMX_BUFFERFLAG_ENDOFFRAME    0x00000010u
#define OMX_BUFFERFLAG_CODECCONFIG   0x00000080u

typedef union {
    struct { OMX_U8 nVersionMajor, nVersionMinor, nRevision, nStep; } s;
    OMX_U32 nVersion;
} OMX_VERSIONTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_VERSIONTYPE nVersion;
    OMX_U8 *pBuffer;
    OMX_U32 nAllocLen;
    OMX_U32 nFilledLen;
    OMX_U32 nOffset;
    OMX_PTR pAppPrivate;
    OMX_PTR pPlatformPrivate;
    OMX_PTR pInputPortPrivate;
    OMX_PTR pOutputPortPrivate;
    OMX_HANDLETYPE hMarkTargetComponent;
    OMX_PTR pMarkData;
    OMX_U32 nTickCount;
    OMX_TICKS nTimeStamp;
    OMX_U32 nFlags;
    OMX_U32 nOutputPortIndex;
    OMX_U32 nInputPortIndex;
} OMX_BUFFERHEADERTYPE;

typedef struct {
    OMX_STRING cMIMEType;
    OMX_PTR pNativeRender;
    OMX_U32 nFrameWidth;
    OMX_U32 nFrameHeight;
    OMX_S32 nStride;
    OMX_U32 nSliceHeight;
    OMX_U32 nBitrate;
    OMX_U32 xFramerate;
    OMX_BOOL bFlagErrorConcealment;
    OMX_U32 eCompressionFormat;
    OMX_U32 eColorFormat;
    OMX_PTR pNativeWindow;
} OMX_VIDEO_PORTDEFINITIONTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_VERSIONTYPE nVersion;
    OMX_U32 nPortIndex;
    OMX_U32 eDir;
    OMX_U32 nBufferCountActual;
    OMX_U32 nBufferCountMin;
    OMX_U32 nBufferSize;
    OMX_BOOL bEnabled;
    OMX_BOOL bPopulated;
    OMX_U32 eDomain;
    union {
        OMX_VIDEO_PORTDEFINITIONTYPE video;
        uint8_t pad[64];
    } format;
    OMX_BOOL bBuffersContiguous;
    OMX_U32 nBufferAlignment;
} OMX_PARAM_PORTDEFINITIONTYPE;

typedef struct {
    OMX_U32 nSize;
    OMX_VERSIONTYPE nVersion;
    OMX_BOOL bEnable;
} NVX_PARAM_BOOL;

typedef struct {
    OMX_ERRORTYPE (*EventHandler)(OMX_HANDLETYPE, OMX_PTR, OMX_U32, OMX_U32, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*EmptyBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillBufferDone)(OMX_HANDLETYPE, OMX_PTR, OMX_BUFFERHEADERTYPE *);
} OMX_CALLBACKTYPE;

typedef struct OMX_COMPONENTTYPE {
    OMX_U32 nSize;
    OMX_VERSIONTYPE nVersion;
    OMX_PTR pComponentPrivate;
    OMX_PTR pApplicationPrivate;
    OMX_ERRORTYPE (*GetComponentVersion)(OMX_HANDLETYPE, OMX_STRING, OMX_VERSIONTYPE *, OMX_VERSIONTYPE *, void *);
    OMX_ERRORTYPE (*SendCommand)(OMX_HANDLETYPE, OMX_U32, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetParameter)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*SetParameter)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetConfig)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*SetConfig)(OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*GetExtensionIndex)(OMX_HANDLETYPE, OMX_STRING, OMX_U32 *);
    OMX_ERRORTYPE (*GetState)(OMX_HANDLETYPE, OMX_U32 *);
    OMX_ERRORTYPE (*ComponentTunnelRequest)(OMX_HANDLETYPE, OMX_U32, OMX_HANDLETYPE, OMX_U32, OMX_PTR);
    OMX_ERRORTYPE (*UseBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32, OMX_PTR, OMX_U32, OMX_U8 *);
    OMX_ERRORTYPE (*AllocateBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE **, OMX_U32, OMX_PTR, OMX_U32);
    OMX_ERRORTYPE (*FreeBuffer)(OMX_HANDLETYPE, OMX_U32, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*EmptyThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);
    OMX_ERRORTYPE (*FillThisBuffer)(OMX_HANDLETYPE, OMX_BUFFERHEADERTYPE *);
} OMX_COMPONENTTYPE;

#define OMX_INIT_STRUCT(st) do { \
    memset(&(st), 0, sizeof(st)); \
    (st).nSize = sizeof(st); \
    (st).nVersion.s.nVersionMajor = 1; \
    (st).nVersion.s.nVersionMinor = 1; \
} while (0)

#define MAX_OMX_BUFS 8

typedef struct en1_h264_dec {
    void *dl;
    OMX_ERRORTYPE (*p_init)(void);
    OMX_ERRORTYPE (*p_deinit)(void);
    OMX_ERRORTYPE (*p_get_handle)(OMX_HANDLETYPE *, OMX_STRING, OMX_PTR, OMX_CALLBACKTYPE *);
    OMX_ERRORTYPE (*p_free_handle)(OMX_HANDLETYPE);
    OMX_COMPONENTTYPE *comp;

    pthread_mutex_t lk;
    pthread_cond_t cv;

    int cmd_done;
    OMX_U32 cmd_type;
    OMX_U32 cmd_val;
    int port_changed;

    OMX_BUFFERHEADERTYPE *in_bufs[MAX_OMX_BUFS];
    int in_free[MAX_OMX_BUFS];
    int in_cnt;

    OMX_BUFFERHEADERTYPE *out_bufs[MAX_OMX_BUFS];
    int out_cnt;
    OMX_BUFFERHEADERTYPE *ready_out;

    int width, height, stride, slice_h;
    uint8_t *frame_buf;
    size_t frame_cap;
} en1_h264_dec_t;

static OMX_ERRORTYPE cb_event(OMX_HANDLETYPE c, OMX_PTR app, OMX_U32 ev, OMX_U32 d1, OMX_U32 d2, OMX_PTR ed) {
    (void)c; (void)ed;
    en1_h264_dec_t *h = (en1_h264_dec_t *)app;
    pthread_mutex_lock(&h->lk);
    if (ev == OMX_EventCmdComplete) {
        h->cmd_type = d1;
        h->cmd_val = d2;
        h->cmd_done = 1;
        pthread_cond_broadcast(&h->cv);
    } else if (ev == OMX_EventPortSettingsChanged && d1 == 1) {
        h->port_changed = 1;
        pthread_cond_broadcast(&h->cv);
    } else if (ev == OMX_EventError) {
        fprintf(stderr, "[AA-NVOMX] OMX_EventError 0x%08x\n", d1);
        pthread_cond_broadcast(&h->cv);
    }
    pthread_mutex_unlock(&h->lk);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE cb_ebd(OMX_HANDLETYPE c, OMX_PTR app, OMX_BUFFERHEADERTYPE *buf) {
    (void)c;
    en1_h264_dec_t *h = (en1_h264_dec_t *)app;
    pthread_mutex_lock(&h->lk);
    for (int i = 0; i < h->in_cnt; i++) {
        if (h->in_bufs[i] == buf) { h->in_free[i] = 1; break; }
    }
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->lk);
    return OMX_ErrorNone;
}

static OMX_ERRORTYPE cb_fbd(OMX_HANDLETYPE c, OMX_PTR app, OMX_BUFFERHEADERTYPE *buf) {
    (void)c;
    en1_h264_dec_t *h = (en1_h264_dec_t *)app;
    pthread_mutex_lock(&h->lk);
    if (h->ready_out) {
        /* Re-queue unconsumed older frame */
        OMX_BUFFERHEADERTYPE *old = h->ready_out;
        h->ready_out = buf;
        pthread_mutex_unlock(&h->lk);
        old->nFilledLen = 0;
        h->comp->FillThisBuffer(h->comp, old);
        pthread_mutex_lock(&h->lk);
    } else {
        h->ready_out = buf;
    }
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->lk);
    return OMX_ErrorNone;
}

static int wait_cmd_locked(en1_h264_dec_t *h, int timeout_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (!h->cmd_done) {
        if (pthread_cond_timedwait(&h->cv, &h->lk, &ts) == ETIMEDOUT) return 0;
    }
    h->cmd_done = 0;
    return 1;
}

static void query_out_port(en1_h264_dec_t *h) {
    OMX_PARAM_PORTDEFINITIONTYPE pd;
    OMX_INIT_STRUCT(pd);
    pd.nPortIndex = 1;
    if (h->comp->GetParameter(h->comp, OMX_IndexParamPortDefinition, &pd) == OMX_ErrorNone) {
        h->width   = (int)pd.format.video.nFrameWidth;
        h->height  = (int)pd.format.video.nFrameHeight;
        h->stride  = (pd.format.video.nStride > 0) ? (int)pd.format.video.nStride : h->width;
        h->slice_h = (pd.format.video.nSliceHeight > 0) ? (int)pd.format.video.nSliceHeight : h->height;
    }
}

static void reconfigure_out_port(en1_h264_dec_t *h) {
    pthread_mutex_lock(&h->lk);
    h->cmd_done = 0;
    h->ready_out = NULL;
    pthread_mutex_unlock(&h->lk);

    h->comp->SendCommand(h->comp, OMX_CommandPortDisable, 1, NULL);
    for (int i = 0; i < h->out_cnt; i++) {
        if (h->out_bufs[i]) { h->comp->FreeBuffer(h->comp, 1, h->out_bufs[i]); h->out_bufs[i] = NULL; }
    }
    h->out_cnt = 0;

    pthread_mutex_lock(&h->lk);
    wait_cmd_locked(h, 1500);
    h->cmd_done = 0;
    pthread_mutex_unlock(&h->lk);

    OMX_PARAM_PORTDEFINITIONTYPE pd;
    OMX_INIT_STRUCT(pd);
    pd.nPortIndex = 1;
    if (h->comp->GetParameter(h->comp, OMX_IndexParamPortDefinition, &pd) != OMX_ErrorNone) return;
    pd.format.video.eColorFormat = OMX_COLOR_FormatYUV420Planar;
    h->comp->SetParameter(h->comp, OMX_IndexParamPortDefinition, &pd);
    query_out_port(h);

    int cnt = (int)pd.nBufferCountActual;
    if (cnt < 2) cnt = 2;
    if (cnt > MAX_OMX_BUFS) cnt = MAX_OMX_BUFS;

    h->comp->SendCommand(h->comp, OMX_CommandPortEnable, 1, NULL);
    for (int i = 0; i < cnt; i++) {
        if (h->comp->AllocateBuffer(h->comp, &h->out_bufs[i], 1, NULL, pd.nBufferSize) == OMX_ErrorNone) {
            h->out_cnt++;
        }
    }
    pthread_mutex_lock(&h->lk);
    wait_cmd_locked(h, 1500);
    pthread_mutex_unlock(&h->lk);

    for (int i = 0; i < h->out_cnt; i++) {
        h->out_bufs[i]->nFilledLen = 0;
        h->comp->FillThisBuffer(h->comp, h->out_bufs[i]);
    }
    printf("[AA-NVOMX] output port reconfigured: %dx%d (stride=%d slice_h=%d bufs=%d)\n",
           h->width, h->height, h->stride, h->slice_h, h->out_cnt);
    fflush(stdout);
}

void en1_h264_destroy(en1_h264_dec_t *h);

en1_h264_dec_t *en1_h264_create(void) {
    void *dl = dlopen("libnvomx.so", RTLD_LAZY);
    if (!dl) {
        fprintf(stderr, "[AA-NVOMX] dlopen(libnvomx.so) failed: %s\n", dlerror());
        return NULL;
    }
    en1_h264_dec_t *h = (en1_h264_dec_t *)calloc(1, sizeof(*h));
    h->dl = dl;
    h->p_init        = dlsym(dl, "OMX_Init");
    h->p_deinit      = dlsym(dl, "OMX_Deinit");
    h->p_get_handle  = dlsym(dl, "OMX_GetHandle");
    h->p_free_handle = dlsym(dl, "OMX_FreeHandle");
    if (!h->p_init || !h->p_get_handle || !h->p_free_handle) {
        fprintf(stderr, "[AA-NVOMX] missing OMX core symbols in libnvomx.so\n");
        dlclose(dl); free(h); return NULL;
    }
    pthread_mutex_init(&h->lk, NULL);
    pthread_cond_init(&h->cv, NULL);

    if (h->p_init() != OMX_ErrorNone) {
        fprintf(stderr, "[AA-NVOMX] OMX_Init failed (requires real Tegra 2 /dev/nvhost-ctrl)\n");
        goto fail;
    }
    static OMX_CALLBACKTYPE cbs = { cb_event, cb_ebd, cb_fbd };
    OMX_HANDLETYPE comp = NULL;
    if (h->p_get_handle(&comp, (OMX_STRING)"OMX.Nvidia.h264.decode", h, &cbs) != OMX_ErrorNone || !comp) {
        fprintf(stderr, "[AA-NVOMX] OMX_GetHandle(OMX.Nvidia.h264.decode) failed\n");
        goto fail;
    }
    h->comp = (OMX_COMPONENTTYPE *)comp;

    /* Enable NVIDIA low-latency H.264 extensions if supported by Tegra 2 VDE */
    const char *exts[2] = { "OMX.Nvidia.index.param.h264disabledpb", "OMX.Nvidia.index.param.vdecfullframedata" };
    for (int i = 0; i < 2; i++) {
        OMX_U32 idx = 0;
        if (h->comp->GetExtensionIndex(h->comp, (OMX_STRING)exts[i], &idx) == OMX_ErrorNone) {
            NVX_PARAM_BOOL p;
            OMX_INIT_STRUCT(p);
            p.bEnable = 1;
            h->comp->SetParameter(h->comp, idx, &p);
        }
    }

    OMX_PARAM_PORTDEFINITIONTYPE ipd, opd;
    OMX_INIT_STRUCT(ipd); ipd.nPortIndex = 0;
    h->comp->GetParameter(h->comp, OMX_IndexParamPortDefinition, &ipd);
    ipd.format.video.eCompressionFormat = OMX_VIDEO_CodingAVC;
    ipd.format.video.nFrameWidth = 800;
    ipd.format.video.nFrameHeight = 480;
    if (ipd.nBufferSize < 262144) ipd.nBufferSize = 262144;
    h->comp->SetParameter(h->comp, OMX_IndexParamPortDefinition, &ipd);

    OMX_INIT_STRUCT(opd); opd.nPortIndex = 1;
    h->comp->GetParameter(h->comp, OMX_IndexParamPortDefinition, &opd);
    opd.format.video.eColorFormat = OMX_COLOR_FormatYUV420Planar;
    opd.format.video.nFrameWidth = 800;
    opd.format.video.nFrameHeight = 480;
    h->comp->SetParameter(h->comp, OMX_IndexParamPortDefinition, &opd);
    query_out_port(h);

    /* Loaded -> Idle (allocate buffers on port 0 & port 1) */
    h->cmd_done = 0;
    h->comp->SendCommand(h->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
    int icnt = (int)ipd.nBufferCountActual;
    if (icnt < 2) icnt = 2;
    if (icnt > MAX_OMX_BUFS) icnt = MAX_OMX_BUFS;
    for (int i = 0; i < icnt; i++) {
        if (h->comp->AllocateBuffer(h->comp, &h->in_bufs[i], 0, NULL, ipd.nBufferSize) == OMX_ErrorNone) {
            h->in_free[i] = 1;
            h->in_cnt++;
        }
    }
    int ocnt = (int)opd.nBufferCountActual;
    if (ocnt < 2) ocnt = 2;
    if (ocnt > MAX_OMX_BUFS) ocnt = MAX_OMX_BUFS;
    for (int i = 0; i < ocnt; i++) {
        if (h->comp->AllocateBuffer(h->comp, &h->out_bufs[i], 1, NULL, opd.nBufferSize) == OMX_ErrorNone) {
            h->out_cnt++;
        }
    }
    pthread_mutex_lock(&h->lk);
    int ok_idle = wait_cmd_locked(h, 2000);
    pthread_mutex_unlock(&h->lk);
    if (!ok_idle) goto fail;

    /* Idle -> Executing */
    h->cmd_done = 0;
    h->comp->SendCommand(h->comp, OMX_CommandStateSet, OMX_StateExecuting, NULL);
    pthread_mutex_lock(&h->lk);
    int ok_exec = wait_cmd_locked(h, 2000);
    pthread_mutex_unlock(&h->lk);
    if (!ok_exec) goto fail;

    for (int i = 0; i < h->out_cnt; i++) {
        h->out_bufs[i]->nFilledLen = 0;
        h->comp->FillThisBuffer(h->comp, h->out_bufs[i]);
    }
    printf("[AA-NVOMX] Tegra 2 VDE OMX.Nvidia.h264.decode ready (in=%d out=%d %dx%d)\n",
           h->in_cnt, h->out_cnt, h->width, h->height);
    fflush(stdout);
    return h;

fail:
    en1_h264_destroy(h);
    return NULL;
}

void en1_h264_destroy(en1_h264_dec_t *h) {
    if (!h) return;
    if (h->comp) {
        h->cmd_done = 0;
        h->comp->SendCommand(h->comp, OMX_CommandStateSet, OMX_StateIdle, NULL);
        pthread_mutex_lock(&h->lk); wait_cmd_locked(h, 1000); pthread_mutex_unlock(&h->lk);

        h->cmd_done = 0;
        h->comp->SendCommand(h->comp, OMX_CommandStateSet, OMX_StateLoaded, NULL);
        for (int i = 0; i < h->in_cnt; i++) { if (h->in_bufs[i]) h->comp->FreeBuffer(h->comp, 0, h->in_bufs[i]); }
        for (int i = 0; i < h->out_cnt; i++) { if (h->out_bufs[i]) h->comp->FreeBuffer(h->comp, 1, h->out_bufs[i]); }
        pthread_mutex_lock(&h->lk); wait_cmd_locked(h, 1000); pthread_mutex_unlock(&h->lk);

        h->p_free_handle(h->comp);
    }
    if (h->p_deinit) h->p_deinit();
    if (h->dl) dlclose(h->dl);
    free(h->frame_buf);
    pthread_cond_destroy(&h->cv);
    pthread_mutex_destroy(&h->lk);
    free(h);
}

int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *nal, size_t len,
                    const uint8_t **out_y, const uint8_t **out_u, const uint8_t **out_v,
                    int *out_w, int *out_h, int *out_sy, int *out_suv) {
    if (!h || !h->comp || !nal || len == 0) return 0;

    pthread_mutex_lock(&h->lk);
    if (h->port_changed) {
        h->port_changed = 0;
        pthread_mutex_unlock(&h->lk);
        reconfigure_out_port(h);
        pthread_mutex_lock(&h->lk);
    }
    /* Acquire a free input buffer (wait up to 40ms) */
    int idx = -1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 40000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (idx < 0) {
        for (int i = 0; i < h->in_cnt; i++) {
            if (h->in_free[i]) { idx = i; h->in_free[i] = 0; break; }
        }
        if (idx >= 0) break;
        if (pthread_cond_timedwait(&h->cv, &h->lk, &ts) == ETIMEDOUT) break;
    }
    pthread_mutex_unlock(&h->lk);
    if (idx < 0) return 0;

    OMX_BUFFERHEADERTYPE *ib = h->in_bufs[idx];
    size_t copy_len = (len <= ib->nAllocLen) ? len : ib->nAllocLen;
    memcpy(ib->pBuffer, nal, copy_len);
    ib->nOffset = 0;
    ib->nFilledLen = (OMX_U32)copy_len;
    ib->nFlags = OMX_BUFFERFLAG_ENDOFFRAME;
    if (h->comp->EmptyThisBuffer(h->comp, ib) != OMX_ErrorNone) {
        pthread_mutex_lock(&h->lk); h->in_free[idx] = 1; pthread_mutex_unlock(&h->lk);
        return 0;
    }

    /* Wait briefly for a decoded YUV420p output buffer */
    pthread_mutex_lock(&h->lk);
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 30000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (!h->ready_out && !h->port_changed) {
        if (pthread_cond_timedwait(&h->cv, &h->lk, &ts) == ETIMEDOUT) break;
    }
    if (h->port_changed) {
        h->port_changed = 0;
        pthread_mutex_unlock(&h->lk);
        reconfigure_out_port(h);
        return 0;
    }
    OMX_BUFFERHEADERTYPE *ob = h->ready_out;
    h->ready_out = NULL;
    pthread_mutex_unlock(&h->lk);
    if (!ob || ob->nFilledLen == 0) {
        if (ob) { ob->nFilledLen = 0; h->comp->FillThisBuffer(h->comp, ob); }
        return 0;
    }

    int w = h->width > 0 ? h->width : 800;
    int ht = h->height > 0 ? h->height : 480;
    int sy = h->stride >= w ? h->stride : w;
    int sh = h->slice_h >= ht ? h->slice_h : ht;
    int suv = sy / 2;
    size_t y_sz = (size_t)sy * (size_t)sh;
    size_t uv_sz = (size_t)suv * (size_t)(sh / 2);
    size_t need = y_sz + uv_sz * 2;
    if (ob->nFilledLen < need) {
        ob->nFilledLen = 0;
        h->comp->FillThisBuffer(h->comp, ob);
        return 0;
    }
    if (h->frame_cap < need) {
        uint8_t *nb = (uint8_t *)realloc(h->frame_buf, need);
        if (!nb) { ob->nFilledLen = 0; h->comp->FillThisBuffer(h->comp, ob); return 0; }
        h->frame_buf = nb;
        h->frame_cap = need;
    }
    memcpy(h->frame_buf, ob->pBuffer + ob->nOffset, need);
    ob->nFilledLen = 0;
    h->comp->FillThisBuffer(h->comp, ob);

    *out_y = h->frame_buf;
    *out_u = h->frame_buf + y_sz;
    *out_v = h->frame_buf + y_sz + uv_sz;
    *out_w = w;
    *out_h = ht;
    *out_sy = sy;
    *out_suv = suv;
    return 1;
}

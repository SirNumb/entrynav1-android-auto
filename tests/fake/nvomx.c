/* Fake libnvomx.so: an OpenMAX component with a thread of its own that is strict about the rules
 * (who holds a buffer, which port is open, when a state is reached).
 * FAKE_OMX=noinit | nohandle | odd (odd: height with padding in the port settings, not in the data) */
#include "../../aa/en1_h264_nvomx.c"
#include <unistd.h>
#define EXPORT __attribute__((visibility("default")))
#define OUT_BUFS 10

enum { MINE, THEIRS };
typedef struct slot { OMX_BUFFERHEADERTYPE h; int port, used, owner; } slot_t;
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static slot_t slots[64];
static slot_t *q_in[64], *q_out[64];
static int n_in, n_out, stop, port_on, want_state, state, want_port = -1, told, pics;
static int errors;
static pthread_t thr;
static OMX_CALLBACKTYPE cb;
static OMX_PTR app;
static OMX_COMPONENTTYPE comp;
static int W, H, STRIDE, SLICE;

EXPORT int fake_omx_errors(void) { return __atomic_load_n(&errors, __ATOMIC_SEQ_CST); }
static void bad(const char *what) { fprintf(stderr, "fake omx: %s\n", what); __atomic_add_fetch(&errors, 1, __ATOMIC_SEQ_CST); }
static int count(int port) { int n = 0; for (int i = 0; i < 64; i++) n += slots[i].used && slots[i].port == port; return n; }
static void done(OMX_U32 c, OMX_U32 v) { pthread_mutex_unlock(&lk); cb.EventHandler(&comp, app, OMX_EventCmdComplete, c, v, NULL); pthread_mutex_lock(&lk); }
static slot_t *take(slot_t **q, int *n) { slot_t *s = q[0]; memmove(q, q + 1, sizeof(*q) * (size_t)--*n); s->owner = THEIRS; return s; }
static void give_back_out(void) {
    while (n_out) { slot_t *s = take(q_out, &n_out); s->h.nFilledLen = 0; pthread_mutex_unlock(&lk); cb.FillBufferDone(&comp, app, &s->h); pthread_mutex_lock(&lk); }
}
static void give_back_in(void) {
    while (n_in) { slot_t *s = take(q_in, &n_in); pthread_mutex_unlock(&lk); cb.EmptyBufferDone(&comp, app, &s->h); pthread_mutex_lock(&lk); }
}
static int data_len(void) { int sl = getenv("FAKE_OMX") && !strcmp(getenv("FAKE_OMX"), "odd") ? H : SLICE; return STRIDE * sl * 3 / 2; }
static void *worker(void *a) {
    (void)a;
    pthread_mutex_lock(&lk);
    while (!stop) {
        if (want_state != state) {
            if (want_state == (int)OMX_StateIdle && state == (int)OMX_StateLoaded && count(0) >= 3 && count(1) >= OUT_BUFS) { state = want_state; done(OMX_CommandStateSet, OMX_StateIdle); continue; }
            if (want_state == (int)OMX_StateExecuting) { state = want_state; done(OMX_CommandStateSet, OMX_StateExecuting); continue; }
            if (want_state == (int)OMX_StateIdle && state == (int)OMX_StateExecuting) { give_back_in(); give_back_out(); state = want_state; done(OMX_CommandStateSet, OMX_StateIdle); continue; }
            if (want_state == (int)OMX_StateLoaded && !count(0) && !count(1)) { state = want_state; done(OMX_CommandStateSet, OMX_StateLoaded); continue; }
        }
        if (want_port == 0 && port_on) { port_on = 0; give_back_out(); continue; }
        if (want_port == 0 && !count(1)) { want_port = -1; done(OMX_CommandPortDisable, 1); continue; }
        if (want_port == 1 && count(1) >= OUT_BUFS) { want_port = -1; port_on = 1; done(OMX_CommandPortEnable, 1); continue; }
        if (state == (int)OMX_StateExecuting && port_on && n_in && told != 1) {
            slot_t *s = q_in[0];
            int t = s->h.nFilledLen > 4 ? s->h.pBuffer[4] & 0x1F : 0;
            if (t == 7) {
                take(q_in, &n_in);
                W = 640; H = 360; STRIDE = 672; SLICE = 368;
                told = 1; /* no pictures until the port was closed and opened */
                pthread_mutex_unlock(&lk);
                cb.EmptyBufferDone(&comp, app, &s->h);
                cb.EventHandler(&comp, app, OMX_EventPortSettingsChanged, 1, 0, NULL);
                pthread_mutex_lock(&lk);
                continue;
            }
            if (n_out) {
                take(q_in, &n_in);
                slot_t *o = take(q_out, &n_out);
                pthread_mutex_unlock(&lk);
                memset(o->h.pBuffer, s->h.pBuffer[5], (size_t)data_len());
                o->h.nFilledLen = (OMX_U32)data_len();
                cb.EmptyBufferDone(&comp, app, &s->h);
                cb.FillBufferDone(&comp, app, &o->h);
                pthread_mutex_lock(&lk);
                pics++;
                continue;
            }
        }
        pthread_cond_wait(&cv, &lk);
    }
    pthread_mutex_unlock(&lk);
    return NULL;
}
static OMX_ERRORTYPE f_cmd(OMX_HANDLETYPE c, OMX_U32 cmd, OMX_U32 v, OMX_PTR d) {
    (void)c; (void)d;
    pthread_mutex_lock(&lk);
    if (cmd == OMX_CommandStateSet) want_state = (int)v;
    else if (cmd == OMX_CommandPortDisable) want_port = 0;
    else if (cmd == OMX_CommandPortEnable) { want_port = 1; told = 2; }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lk);
    return 0;
}
static OMX_ERRORTYPE f_get(OMX_HANDLETYPE c, OMX_U32 i, OMX_PTR p) {
    (void)c;
    OMX_PARAM_PORTDEFINITIONTYPE *d = p;
    if (i != OMX_IndexParamPortDefinition) return 1;
    pthread_mutex_lock(&lk);
    d->nBufferCountActual = d->nPortIndex ? OUT_BUFS : 3;
    d->nBufferSize = d->nPortIndex ? (OMX_U32)(STRIDE * SLICE * 3 / 2) : 65536;
    d->format.video.nFrameWidth = (OMX_U32)W; d->format.video.nFrameHeight = (OMX_U32)H;
    d->format.video.nStride = STRIDE; d->format.video.nSliceHeight = (OMX_U32)SLICE;
    pthread_mutex_unlock(&lk);
    return 0;
}
static OMX_ERRORTYPE f_set(OMX_HANDLETYPE c, OMX_U32 i, OMX_PTR p) { (void)c; (void)i; (void)p; return 0; }
static OMX_ERRORTYPE f_ext(OMX_HANDLETYPE c, OMX_STRING n, OMX_U32 *i) { (void)c; (void)n; *i = 77; return 0; }
static OMX_ERRORTYPE f_alloc(OMX_HANDLETYPE c, OMX_BUFFERHEADERTYPE **b, OMX_U32 port, OMX_PTR a, OMX_U32 sz) {
    (void)c; (void)a;
    pthread_mutex_lock(&lk);
    for (int i = 0; i < 64; i++) if (!slots[i].used) {
        memset(&slots[i], 0, sizeof(slots[i]));
        slots[i].used = 1; slots[i].port = (int)port; slots[i].owner = THEIRS;
        slots[i].h.pBuffer = malloc(sz); slots[i].h.nAllocLen = sz;
        *b = &slots[i].h;
        break;
    }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lk);
    return 0;
}
static OMX_ERRORTYPE f_free(OMX_HANDLETYPE c, OMX_U32 port, OMX_BUFFERHEADERTYPE *b) {
    (void)c;
    slot_t *s = (slot_t *)b;
    pthread_mutex_lock(&lk);
    if (!s->used || s->port != (int)port) bad("free of a buffer that is not there");
    if (s->owner == MINE) bad("free of a buffer the decoder still has");
    free(s->h.pBuffer);
    s->used = 0;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lk);
    return 0;
}
static OMX_ERRORTYPE put(slot_t *s, slot_t **q, int *n, int port) {
    pthread_mutex_lock(&lk);
    OMX_ERRORTYPE r = 0;
    if (!s->used || s->port != port) { bad("unknown buffer"); r = 1; }
    else if (s->owner == MINE) { bad("buffer handed over twice"); r = 1; }
    else if (port == 1 && !port_on) { bad("port is closed"); r = 1; }
    else if (state != (int)OMX_StateExecuting) r = 1;
    else { s->owner = MINE; q[(*n)++] = s; }
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lk);
    return r;
}
static OMX_ERRORTYPE f_empty(OMX_HANDLETYPE c, OMX_BUFFERHEADERTYPE *b) { (void)c; return put((slot_t *)b, q_in, &n_in, 0); }
static OMX_ERRORTYPE f_fill(OMX_HANDLETYPE c, OMX_BUFFERHEADERTYPE *b) { (void)c; return put((slot_t *)b, q_out, &n_out, 1); }

EXPORT OMX_ERRORTYPE OMX_Init(void) { const char *e = getenv("FAKE_OMX"); return e && !strcmp(e, "noinit"); }
EXPORT OMX_ERRORTYPE OMX_Deinit(void) { return 0; }
EXPORT OMX_ERRORTYPE OMX_GetHandle(OMX_HANDLETYPE *h, OMX_STRING name, OMX_PTR a, OMX_CALLBACKTYPE *c) {
    const char *e = getenv("FAKE_OMX");
    if (strcmp(name, "OMX.Nvidia.h264.decode") || (e && !strcmp(e, "nohandle"))) return 1;
    cb = *c; app = a;
    n_in = n_out = stop = told = pics = 0; want_port = -1; port_on = 1; state = want_state = (int)OMX_StateLoaded;
    W = 800; H = 480; STRIDE = 800; SLICE = 480;
    comp.SendCommand = f_cmd; comp.GetParameter = f_get; comp.SetParameter = f_set; comp.GetExtensionIndex = f_ext;
    comp.AllocateBuffer = f_alloc; comp.FreeBuffer = f_free; comp.EmptyThisBuffer = f_empty; comp.FillThisBuffer = f_fill;
    pthread_create(&thr, NULL, worker, NULL);
    *h = &comp;
    return 0;
}
EXPORT OMX_ERRORTYPE OMX_FreeHandle(OMX_HANDLETYPE h) {
    (void)h;
    pthread_mutex_lock(&lk);
    if (state != (int)OMX_StateLoaded) bad("closed in the wrong state");
    if (count(0) || count(1)) bad("buffers left over");
    stop = 1;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&lk);
    pthread_join(thr, NULL);
    return 0;
}

/* EntryNav1 Android Auto video sink:
 *   OpenH264 v2.5.0 (YUV420p) -> GLESv2 GL_LUMINANCE Y/U/V textures -> BT.601 shader
 *   inside a real GENIVI ILM (libilmClient.so) 800x480 surface!
 *   (On a real Tegra 2 car, swap en1_h264_* for libnvomx.so hardware decode.)
 *
 * Off the screen: aap_video_global_allow(0) hides the surface in the calling thread before it returns.
 * It waits for no decoder, no GL call and no phone, because the reversing camera may need the screen.
 * The phone's own wishes (aap_video_sink_set_visible) can only hide, never show against that.
 * On the screen: the surface appears with the first new picture, so no old or black one is seen.
 */
#include "aap_video.h"
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct en1_h264_dec en1_h264_dec_t;
extern en1_h264_dec_t *en1_h264_create(void);
extern void en1_h264_destroy(en1_h264_dec_t *h);
extern int en1_h264_decode(en1_h264_dec_t *h, const uint8_t *nal, size_t len,
                           const uint8_t **out_y, const uint8_t **out_u, const uint8_t **out_v,
                           int *out_w, int *out_h, int *out_sy, int *out_suv);

typedef void *EGLDisplay, *EGLSurface, *EGLContext, *EGLConfig;
typedef int EGLint;
typedef unsigned int EGLBoolean, GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
typedef float GLfloat;
typedef char GLchar;

#define EGL_OPENGL_ES_API 0x30A0
#define EGL_NONE          0x3038
#define EGL_SURFACE_TYPE  0x3033
#define EGL_WINDOW_BIT    0x0004
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT  0x0004
#define EGL_RED_SIZE      0x3024
#define EGL_GREEN_SIZE    0x3023
#define EGL_BLUE_SIZE     0x3022
#define EGL_CONTEXT_CLIENT_VERSION 0x3098

#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_VERTEX_SHADER    0x8B31
#define GL_FRAGMENT_SHADER  0x8B30
#define GL_ARRAY_BUFFER     0x8892
#define GL_STATIC_DRAW      0x88E4
#define GL_FLOAT            0x1406
#define GL_UNSIGNED_BYTE    0x1401
#define GL_TRIANGLE_STRIP   0x0005
#define GL_TEXTURE_2D       0x0DE1
#define GL_TEXTURE0         0x84C0
#define GL_LUMINANCE        0x1909
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S   0x2802
#define GL_TEXTURE_WRAP_T   0x2803
#define GL_LINEAR           0x2601
#define GL_CLAMP_TO_EDGE    0x812F
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_UNPACK_ROW_LENGTH 0x0CF2

#define ILM_PIXELFORMAT_RGBA_8888 2u

static volatile unsigned long g_nal_count = 0;
static volatile unsigned long g_nal_bytes = 0;
static volatile unsigned long g_frame_count = 0;

unsigned long aap_video_get_nal_count(void) { return g_nal_count; }
unsigned long aap_video_get_nal_bytes(void) { return g_nal_bytes; }
unsigned long aap_video_get_frame_count(void) { return g_frame_count; }

static const char *VS_YUV =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = a_uv;\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

static const char *FS_YUV =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_y;\n"
    "uniform sampler2D u_u;\n"
    "uniform sampler2D u_v;\n"
    "uniform float u_umax_y;\n"
    "uniform float u_umax_uv;\n"
    "void main() {\n"
    "  vec2 uv_y = vec2(v_uv.x * u_umax_y, v_uv.y);\n"
    "  vec2 uv_c = vec2(v_uv.x * u_umax_uv, v_uv.y);\n"
    "  float y = 1.164383 * (texture2D(u_y, uv_y).r - 0.062745);\n"
    "  float u = texture2D(u_u, uv_c).r - 0.5;\n"
    "  float v = texture2D(u_v, uv_c).r - 0.5;\n"
    "  float r = y + 1.596027 * v;\n"
    "  float g = y - 0.391762 * u - 0.812968 * v;\n"
    "  float b = y + 2.017232 * u;\n"
    "  gl_FragColor = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);\n"
    "}\n";

#define VID_Q_SLOTS 16
#define Q_WAIT_MS   300     /* the phone sends the next picture only after this one was taken */
#define KEY_WAIT_MS 3000    /* no key frame for this long: better a damaged picture than none */

/* What one packet from the phone holds. */
#define NAL_CONFIG  1       /* SPS or PPS */
#define NAL_KEY     2       /* key frame */
#define NAL_PICTURE 4       /* any other picture */

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
} vid_nal_slot_t;

struct aap_video_sink {
    int open;
    int visible;            /* what the phone wants */
    int need_key;           /* pictures are missing, wait for a key frame */
    int64_t need_key_ms;    /* first picture left out since then, 0 = none yet */
    int lost;               /* the phone does not know that pictures are missing: ask for a key frame */
    int broken;             /* no decoder or no surface */
    int gl_ready;
    int worker_started;
    int init_done;
    int stop_req;
    FILE *dump;
    pthread_t worker;
    pthread_mutex_t lk;
    pthread_cond_t q_cv;
    pthread_cond_t q_space_cv;
    pthread_cond_t init_cv;
    vid_nal_slot_t q[VID_Q_SLOTS];
    int q_head;
    int q_tail;
    int q_count;
    en1_h264_dec_t *dec;
    int tex_w[3];
    int tex_h[3];
    float last_umax_y;
    float last_umax_uv;
    GLint loc_umax_y;
    GLint loc_umax_uv;
    /* ILM + EGL + GLESv2 */
    void *lilm, *legl, *lgl;
    uint32_t surf_id;
    int (*p_ilm_init)(void);
    int (*p_ilm_destroy)(void);
    int (*p_ilm_commit)(void);
    int (*p_ilm_surfCreate)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *);
    int (*p_ilm_surfRemove)(uint32_t);
    int (*p_ilm_surfVis)(uint32_t, uint8_t);
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;
    EGLBoolean (*p_eglSwap)(EGLDisplay, EGLSurface);
    EGLBoolean (*p_eglMakeCur)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*p_eglDestroySurf)(EGLDisplay, EGLSurface);
    EGLBoolean (*p_eglDestroyCtx)(EGLDisplay, EGLContext);
    void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei);
    void (*p_glActiveTexture)(GLenum);
    void (*p_glBindTexture)(GLenum, GLuint);
    void (*p_glPixelStorei)(GLenum, GLint);
    void (*p_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*p_glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    void (*p_glUniform1f)(GLint, GLfloat);
    void (*p_glDrawArrays)(GLenum, GLint, GLsizei);
    GLuint tex[3];
    GLuint prog;
    GLuint vbo;
};

/* Who may show the surface. Taken for every ILM call, as the worker and the threads that hide the
 * picture both make them. Kept short: nothing under this lock waits for the decoder or for GL. */
static pthread_mutex_t g_ilm_lk = PTHREAD_MUTEX_INITIALIZER;
static int g_allow = 1;             /* the program's own decision */
static int g_on_screen = 0;
static aap_video_sink_t *g_ilm_sink = NULL; /* its surface exists */

static pthread_mutex_t g_active_lk = PTHREAD_MUTEX_INITIALIZER;
static aap_video_sink_t *g_active_sink = NULL;
static int g_hold = 0;              /* the phone's focus answers do not touch the picture for a moment */

static int allowed(void) { return __atomic_load_n(&g_allow, __ATOMIC_RELAXED); }

static int64_t vid_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void surface_hide(void) {
    pthread_mutex_lock(&g_ilm_lk);
    if (g_on_screen && g_ilm_sink) {
        g_ilm_sink->p_ilm_surfVis(g_ilm_sink->surf_id, 0);
        g_ilm_sink->p_ilm_commit();
    }
    g_on_screen = 0;
    pthread_mutex_unlock(&g_ilm_lk);
}

/* Worker, after a new picture was drawn. */
static void surface_show(aap_video_sink_t *s) {
    pthread_mutex_lock(&g_ilm_lk);
    if (!g_on_screen && allowed() && __atomic_load_n(&s->visible, __ATOMIC_RELAXED)) {
        s->p_ilm_surfVis(s->surf_id, 1);
        s->p_ilm_commit();
        g_on_screen = 1;
    }
    pthread_mutex_unlock(&g_ilm_lk);
}

static int all_there(void *const *fn, size_t n) {
    for (size_t i = 0; i < n; i++) if (!fn[i]) return 0;
    return 1;
}

/* On a real LayerManager a surface is only seen when it is part of a layer that is on the screen. The
 * QEMU stub does not need that, and which layer is right on a real unit is not known yet:
 * EN1_ILM_LAYER=<number> adds the surface to that layer. Without it the layers are only listed. */
static void place_on_layer(aap_video_sink_t *s) {
    const char *env = getenv("EN1_ILM_LAYER");
    if (!env || !*env) {
        int (*p_ids)(int *, uint32_t **) = dlsym(s->lilm, "ilm_getLayerIDs");
        int n = 0;
        uint32_t *ids = NULL;
        if (p_ids && p_ids(&n, &ids) == 0 && ids) {
            printf("[AA-VID] layers:");
            for (int i = 0; i < n && i < 32; i++) printf(" %u", ids[i]);
            printf("\n");
        }
        free(ids);
        return;
    }
    int (*p_src)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = dlsym(s->lilm, "ilm_surfaceSetSourceRectangle");
    int (*p_dst)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = dlsym(s->lilm, "ilm_surfaceSetDestinationRectangle");
    int (*p_add)(uint32_t, uint32_t) = dlsym(s->lilm, "ilm_layerAddSurface");
    uint32_t layer = (uint32_t)strtoul(env, NULL, 0);
    int r = -1;
    if (p_src) p_src(s->surf_id, 0, 0, 800, 480);
    if (p_dst) p_dst(s->surf_id, 0, 0, 800, 480);
    if (p_add) r = p_add(layer, s->surf_id);
    printf("[AA-VID] surface 0x%x on layer %u: %s\n", s->surf_id, layer, r == 0 ? "ok" : "failed");
}

static void ilm_remove_surface(aap_video_sink_t *s) {
    pthread_mutex_lock(&g_ilm_lk);
    if (g_ilm_sink == s) {
        s->p_ilm_surfVis(s->surf_id, 0);
        s->p_ilm_commit();
        s->p_ilm_surfRemove(s->surf_id);
        s->p_ilm_commit();
        s->p_ilm_destroy();
        g_ilm_sink = NULL;
        g_on_screen = 0;
    }
    pthread_mutex_unlock(&g_ilm_lk);
}

static int init_gl(aap_video_sink_t *s) {
    if (s->gl_ready) return 1;
    s->lilm = dlopen("libilmClient.so", RTLD_LAZY);
    s->legl = dlopen("libEGL.so", RTLD_LAZY);
    s->lgl  = dlopen("libGLESv2.so", RTLD_LAZY);
    if (!s->lilm || !s->legl || !s->lgl) {
        fprintf(stderr, "[AA-VID] dlopen failed (ilm=%p egl=%p gl=%p)\n", s->lilm, s->legl, s->lgl);
        return 0;
    }
    s->p_ilm_init       = dlsym(s->lilm, "ilm_init");
    s->p_ilm_destroy    = dlsym(s->lilm, "ilm_destroy");
    s->p_ilm_commit     = dlsym(s->lilm, "ilm_commitChanges");
    s->p_ilm_surfCreate = dlsym(s->lilm, "ilm_surfaceCreate");
    s->p_ilm_surfRemove = dlsym(s->lilm, "ilm_surfaceRemove");
    s->p_ilm_surfVis    = dlsym(s->lilm, "ilm_surfaceSetVisibility");

    EGLDisplay (*p_eglGetDisplay)(void *) = dlsym(s->legl, "eglGetDisplay");
    EGLBoolean (*p_eglInit)(EGLDisplay, EGLint *, EGLint *) = dlsym(s->legl, "eglInitialize");
    EGLBoolean (*p_eglBindAPI)(unsigned int) = dlsym(s->legl, "eglBindAPI");
    EGLBoolean (*p_eglChooseCfg)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = dlsym(s->legl, "eglChooseConfig");
    EGLSurface (*p_eglCreateWin)(EGLDisplay, EGLConfig, void *, const EGLint *) = dlsym(s->legl, "eglCreateWindowSurface");
    EGLContext (*p_eglCreateCtx)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = dlsym(s->legl, "eglCreateContext");
    s->p_eglMakeCur     = dlsym(s->legl, "eglMakeCurrent");
    s->p_eglSwap        = dlsym(s->legl, "eglSwapBuffers");
    s->p_eglDestroySurf = dlsym(s->legl, "eglDestroySurface");
    s->p_eglDestroyCtx  = dlsym(s->legl, "eglDestroyContext");

    s->p_glViewport      = dlsym(s->lgl, "glViewport");
    s->p_glActiveTexture = dlsym(s->lgl, "glActiveTexture");
    s->p_glBindTexture   = dlsym(s->lgl, "glBindTexture");
    s->p_glPixelStorei   = dlsym(s->lgl, "glPixelStorei");
    s->p_glTexImage2D    = dlsym(s->lgl, "glTexImage2D");
    s->p_glTexSubImage2D = dlsym(s->lgl, "glTexSubImage2D");
    s->p_glUniform1f     = dlsym(s->lgl, "glUniform1f");
    s->p_glDrawArrays    = dlsym(s->lgl, "glDrawArrays");
    void (*p_glGenTex)(GLsizei, GLuint *) = dlsym(s->lgl, "glGenTextures");
    void (*p_glTexParam)(GLenum, GLenum, GLint) = dlsym(s->lgl, "glTexParameteri");
    GLuint (*p_glCreateSh)(GLenum) = dlsym(s->lgl, "glCreateShader");
    void (*p_glShSrc)(GLuint, GLsizei, const GLchar *const *, const GLint *) = dlsym(s->lgl, "glShaderSource");
    void (*p_glCompileSh)(GLuint) = dlsym(s->lgl, "glCompileShader");
    GLuint (*p_glCreateProg)(void) = dlsym(s->lgl, "glCreateProgram");
    void (*p_glAttach)(GLuint, GLuint) = dlsym(s->lgl, "glAttachShader");
    void (*p_glLink)(GLuint) = dlsym(s->lgl, "glLinkProgram");
    void (*p_glUse)(GLuint) = dlsym(s->lgl, "glUseProgram");
    GLint (*p_glAttr)(GLuint, const GLchar *) = dlsym(s->lgl, "glGetAttribLocation");
    GLint (*p_glUnif)(GLuint, const GLchar *) = dlsym(s->lgl, "glGetUniformLocation");
    void (*p_glU1i)(GLint, GLint) = dlsym(s->lgl, "glUniform1i");
    void (*p_glGenBuf)(GLsizei, GLuint *) = dlsym(s->lgl, "glGenBuffers");
    void (*p_glBindBuf)(GLenum, GLuint) = dlsym(s->lgl, "glBindBuffer");
    void (*p_glBufData)(GLenum, intptr_t, const void *, GLenum) = dlsym(s->lgl, "glBufferData");
    void (*p_glEnVAA)(GLuint) = dlsym(s->lgl, "glEnableVertexAttribArray");
    void (*p_glVAP)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) = dlsym(s->lgl, "glVertexAttribPointer");

    void *const need[] = {
        (void *)s->p_ilm_init, (void *)s->p_ilm_destroy, (void *)s->p_ilm_commit, (void *)s->p_ilm_surfCreate,
        (void *)s->p_ilm_surfRemove, (void *)s->p_ilm_surfVis, (void *)p_eglGetDisplay, (void *)p_eglInit,
        (void *)p_eglBindAPI, (void *)p_eglChooseCfg, (void *)p_eglCreateWin, (void *)p_eglCreateCtx,
        (void *)s->p_eglMakeCur, (void *)s->p_eglSwap, (void *)s->p_eglDestroySurf, (void *)s->p_eglDestroyCtx,
        (void *)s->p_glViewport, (void *)s->p_glActiveTexture, (void *)s->p_glBindTexture, (void *)s->p_glPixelStorei,
        (void *)s->p_glTexImage2D, (void *)s->p_glTexSubImage2D, (void *)s->p_glUniform1f, (void *)s->p_glDrawArrays,
        (void *)p_glGenTex, (void *)p_glTexParam, (void *)p_glCreateSh, (void *)p_glShSrc, (void *)p_glCompileSh,
        (void *)p_glCreateProg, (void *)p_glAttach, (void *)p_glLink, (void *)p_glUse, (void *)p_glAttr,
        (void *)p_glUnif, (void *)p_glU1i, (void *)p_glGenBuf, (void *)p_glBindBuf, (void *)p_glBufData,
        (void *)p_glEnVAA, (void *)p_glVAP
    };
    if (!all_there(need, sizeof(need) / sizeof(need[0]))) {
        fprintf(stderr, "[AA-VID] a function is missing in libilmClient, libEGL or libGLESv2\n");
        return 0;
    }

    pthread_mutex_lock(&g_ilm_lk);
    s->surf_id = 0xAA01;
    s->p_ilm_init();
    int ir = s->p_ilm_surfCreate(0, 800, 480, ILM_PIXELFORMAT_RGBA_8888, &s->surf_id);
    if (ir == 0) {
        g_ilm_sink = s;
        g_on_screen = 0;
        s->p_ilm_surfVis(s->surf_id, 0); /* shown with the first picture */
        place_on_layer(s);
        s->p_ilm_commit();
    } else {
        s->p_ilm_destroy();
    }
    pthread_mutex_unlock(&g_ilm_lk);
    if (ir != 0) {
        fprintf(stderr, "[AA-VID] ilm_surfaceCreate failed (%d)\n", ir);
        return 0;
    }

    s->dpy = p_eglGetDisplay(NULL);
    EGLint maj = 0, min = 0;
    const EGLint ca[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    const EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLConfig cfg = NULL; EGLint nc = 0;
    s->surf = NULL;
    s->ctx = NULL;
    int egl_ok = s->dpy && p_eglInit(s->dpy, &maj, &min) && p_eglBindAPI(EGL_OPENGL_ES_API) &&
                 p_eglChooseCfg(s->dpy, ca, &cfg, 1, &nc) && nc > 0;
    if (egl_ok) s->surf = p_eglCreateWin(s->dpy, cfg, (void *)(uintptr_t)s->surf_id, NULL);
    if (egl_ok && s->surf) s->ctx = p_eglCreateCtx(s->dpy, cfg, NULL, xa);
    if (!s->surf || !s->ctx || !s->p_eglMakeCur(s->dpy, s->surf, s->surf, s->ctx)) {
        EGLint (*p_eglErr)(void) = dlsym(s->legl, "eglGetError");
        fprintf(stderr, "[AA-VID] no EGL surface (configs=%d surface=%p context=%p error=0x%x)\n",
                nc, s->surf, s->ctx, p_eglErr ? (unsigned)p_eglErr() : 0u);
        if (s->ctx) s->p_eglDestroyCtx(s->dpy, s->ctx);
        if (s->surf) s->p_eglDestroySurf(s->dpy, s->surf);
        ilm_remove_surface(s);
        return 0;
    }

    GLuint vs = p_glCreateSh(GL_VERTEX_SHADER);
    p_glShSrc(vs, 1, &VS_YUV, NULL); p_glCompileSh(vs);
    GLuint fs = p_glCreateSh(GL_FRAGMENT_SHADER);
    p_glShSrc(fs, 1, &FS_YUV, NULL); p_glCompileSh(fs);
    s->prog = p_glCreateProg();
    p_glAttach(s->prog, vs); p_glAttach(s->prog, fs);
    p_glLink(s->prog); p_glUse(s->prog);

    p_glU1i(p_glUnif(s->prog, "u_y"), 0);
    p_glU1i(p_glUnif(s->prog, "u_u"), 1);
    p_glU1i(p_glUnif(s->prog, "u_v"), 2);
    s->loc_umax_y  = p_glUnif(s->prog, "u_umax_y");
    s->loc_umax_uv = p_glUnif(s->prog, "u_umax_uv");
    s->last_umax_y = 1.0f;
    s->last_umax_uv = 1.0f;
    s->p_glUniform1f(s->loc_umax_y, 1.0f);
    s->p_glUniform1f(s->loc_umax_uv, 1.0f);
    s->p_glViewport(0, 0, 800, 480);
    s->p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    memset(s->tex_w, 0, sizeof(s->tex_w));
    memset(s->tex_h, 0, sizeof(s->tex_h));

    p_glGenTex(3, s->tex);
    for (int i = 0; i < 3; i++) {
        s->p_glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        s->p_glBindTexture(GL_TEXTURE_2D, s->tex[i]);
        p_glTexParam(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p_glTexParam(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParam(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p_glTexParam(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    /* Fullscreen quad (flip V so video row 0 is top of screen) */
    const float verts[16] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 1.0f, 1.0f,
        -1.0f,  1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 1.0f, 0.0f,
    };
    p_glGenBuf(1, &s->vbo);
    p_glBindBuf(GL_ARRAY_BUFFER, s->vbo);
    p_glBufData(GL_ARRAY_BUFFER, (intptr_t)sizeof(verts), verts, GL_STATIC_DRAW);
    GLint lp = p_glAttr(s->prog, "a_pos");
    GLint lu = p_glAttr(s->prog, "a_uv");
    p_glEnVAA((GLuint)lp); p_glVAP((GLuint)lp, 2, GL_FLOAT, 0, 16, (const void *)0);
    p_glEnVAA((GLuint)lu); p_glVAP((GLuint)lu, 2, GL_FLOAT, 0, 16, (const void *)8);

    s->gl_ready = 1;
    printf("[AA-VID] GLESv2 YUV420p surface 0x%x ready (EGL %d.%d)\n", s->surf_id, maj, min);
    fflush(stdout);
    return 1;
}

static void upload_plane(aap_video_sink_t *s, int unit, const uint8_t *src, int tw, int th) {
    s->p_glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    s->p_glBindTexture(GL_TEXTURE_2D, s->tex[unit]);
    if (s->tex_w[unit] != tw || s->tex_h[unit] != th) {
        s->p_glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, tw, th, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
        s->tex_w[unit] = tw;
        s->tex_h[unit] = th;
    } else {
        s->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tw, th, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
    }
}

static void teardown_gl(aap_video_sink_t *s) {
    if (s->gl_ready) {
        ilm_remove_surface(s); /* off the screen first */
        s->p_eglMakeCur(s->dpy, NULL, NULL, NULL);
        s->p_eglDestroySurf(s->dpy, s->surf);
        s->p_eglDestroyCtx(s->dpy, s->ctx);
        s->gl_ready = 0;
    }
    if (s->dec) { en1_h264_destroy(s->dec); s->dec = NULL; }
}

static void draw_picture(aap_video_sink_t *s, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                         int w, int h, int sy, int suv) {
    int cw = (w + 1) / 2, ch = (h + 1) / 2;
    int tw_y  = (sy >= w) ? sy : w;
    int tw_uv = (suv >= cw) ? suv : cw;
    float umax_y  = (tw_y > w) ? (((float)w - 0.5f) / (float)tw_y) : 1.0f;
    float umax_uv = (tw_uv > cw) ? (((float)cw - 0.5f) / (float)tw_uv) : 1.0f;
    if (umax_y != s->last_umax_y) {
        s->p_glUniform1f(s->loc_umax_y, umax_y);
        s->last_umax_y = umax_y;
    }
    if (umax_uv != s->last_umax_uv) {
        s->p_glUniform1f(s->loc_umax_uv, umax_uv);
        s->last_umax_uv = umax_uv;
    }
    upload_plane(s, 0, y, tw_y, h);
    upload_plane(s, 1, u, tw_uv, ch);
    upload_plane(s, 2, v, tw_uv, ch);
    s->p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    s->p_eglSwap(s->dpy, s->surf);
}

static void *video_worker_thread(void *arg) {
    aap_video_sink_t *s = (aap_video_sink_t *)arg;
    uint8_t *work_buf = NULL;
    size_t work_cap = 0;

    /* Create decoder & EGL context on the worker thread (strictly single-thread EGL ownership). */
    s->dec = en1_h264_create();
    int gl = s->dec ? init_gl(s) : 0;

    pthread_mutex_lock(&s->lk);
    s->broken = !s->dec || !gl;
    s->init_done = 1;
    pthread_cond_broadcast(&s->init_cv);

    while (!s->stop_req) {
        if (s->q_count == 0) {
            pthread_cond_wait(&s->q_cv, &s->lk);
            continue;
        }
        /* Swap the buffers instead of copying the packet. */
        vid_nal_slot_t *slot = &s->q[s->q_head];
        size_t len = slot->len;
        uint8_t *b = slot->buf;
        size_t cap = slot->cap;
        slot->buf = work_buf;
        slot->cap = work_cap;
        work_buf = b;
        work_cap = cap;
        s->q_head = (s->q_head + 1) % VID_Q_SLOTS;
        s->q_count--;
        pthread_cond_signal(&s->q_space_cv);
        pthread_mutex_unlock(&s->lk);

        const uint8_t *y = NULL, *u = NULL, *v = NULL;
        int w = 0, h = 0, sy = 0, suv = 0;
        int got = s->dec ? en1_h264_decode(s->dec, work_buf, len, &y, &u, &v, &w, &h, &sy, &suv) : 0;
        if (got && s->gl_ready && w > 0 && h > 0 && allowed()) {
            unsigned long n = ++g_frame_count;
            if (n == 1 || n % 1800 == 0) {
                printf("[AA-VID] decoded frame #%lu (%dx%d, stride=%d/%d)\n", n, w, h, sy, suv);
                fflush(stdout);
            }
            draw_picture(s, y, u, v, w, h, sy, suv);
            surface_show(s);
        }
        pthread_mutex_lock(&s->lk);
    }
    pthread_mutex_unlock(&s->lk);

    teardown_gl(s);
    free(work_buf);
    return NULL;
}

/* Looks at the NAL units (start codes 00 00 01) of a packet. Stops at the first picture, as the rest
 * of the packet belongs to it. */
static int nal_kinds(const uint8_t *d, size_t len) {
    int kinds = 0;
    for (size_t i = 0; i + 3 < len; i++) {
        if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
        int t = d[i + 3] & 0x1F;
        if (t == 7 || t == 8) kinds |= NAL_CONFIG;
        else if (t == 5) return kinds | NAL_KEY;
        else if (t >= 1 && t <= 4) return kinds | NAL_PICTURE;
        i += 3;
    }
    return kinds;
}

aap_video_sink_t *aap_video_sink_create(void) {
    aap_video_sink_t *s = (aap_video_sink_t *)calloc(1, sizeof(*s));
    if (s) {
        pthread_condattr_t ca;
        s->visible = 1;
        pthread_mutex_init(&s->lk, NULL);
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC); /* setting the time of day must not change the waits */
        pthread_cond_init(&s->q_cv, NULL);
        pthread_cond_init(&s->q_space_cv, &ca);
        pthread_cond_init(&s->init_cv, NULL);
        pthread_condattr_destroy(&ca);
        pthread_mutex_lock(&g_active_lk);
        g_active_sink = s;
        pthread_mutex_unlock(&g_active_lk);
    }
    return s;
}

void aap_video_sink_destroy(aap_video_sink_t *s) {
    if (!s) return;
    /* After this no other thread can reach the sink through aap_video_global_*. */
    pthread_mutex_lock(&g_active_lk);
    if (g_active_sink == s) g_active_sink = NULL;
    pthread_mutex_unlock(&g_active_lk);
    aap_video_sink_close(s);
    for (int i = 0; i < VID_Q_SLOTS; i++) free(s->q[i].buf);
    pthread_cond_destroy(&s->init_cv);
    pthread_cond_destroy(&s->q_space_cv);
    pthread_cond_destroy(&s->q_cv);
    pthread_mutex_destroy(&s->lk);
    free(s);
}

bool aap_video_sink_open(aap_video_sink_t *s) {
    if (!s) return false;
    pthread_mutex_lock(&s->lk);
    if (!s->open) {
        const char *dp = getenv("EN1_AA_DUMP_H264");
        if (dp && *dp && !s->dump) s->dump = fopen(dp, "wb");
        s->stop_req = 0;
        s->init_done = 0;
        s->need_key = 0;
        s->need_key_ms = 0;
        s->lost = 0;
        s->q_head = s->q_tail = s->q_count = 0;
        if (pthread_create(&s->worker, NULL, video_worker_thread, s) == 0) {
            s->worker_started = 1;
            while (!s->init_done) pthread_cond_wait(&s->init_cv, &s->lk);
        } else {
            s->broken = 1;
        }
        s->open = 1;
    }
    bool ok = !s->broken;
    pthread_mutex_unlock(&s->lk);
    return ok;
}

void aap_video_sink_close(aap_video_sink_t *s) {
    if (!s) return;
    pthread_mutex_lock(&s->lk);
    int had_worker = s->worker_started;
    s->stop_req = 1;
    s->worker_started = 0;
    s->open = 0;
    pthread_cond_broadcast(&s->q_cv);
    pthread_cond_broadcast(&s->q_space_cv);
    pthread_mutex_unlock(&s->lk);

    if (had_worker) {
        surface_hide(); /* at once, the worker may still be busy */
        pthread_join(s->worker, NULL);
    }

    pthread_mutex_lock(&s->lk);
    if (s->dump) { fclose(s->dump); s->dump = NULL; }
    s->q_head = s->q_tail = s->q_count = 0;
    pthread_mutex_unlock(&s->lk);
}

static int off_screen_locked(aap_video_sink_t *s) { return s->stop_req || !s->visible || !allowed(); }

/* Waits for a free slot, not longer than Q_WAIT_MS. 0 = none. */
static int wait_space_locked(aap_video_sink_t *s) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += Q_WAIT_MS * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    while (s->q_count == VID_Q_SLOTS && !off_screen_locked(s)) {
        if (pthread_cond_timedwait(&s->q_space_cv, &s->lk, &ts) == ETIMEDOUT) break;
    }
    return s->q_count < VID_Q_SLOTS;
}

bool aap_video_sink_decode(aap_video_sink_t *s, const uint8_t *data, size_t len) {
    if (!s || !data || len == 0) return false;
    int kinds = nal_kinds(data, len);
    pthread_mutex_lock(&s->lk);
    g_nal_count++;
    g_nal_bytes += (unsigned long)len;
    if (s->dump) { fwrite(data, 1, len, s->dump); fflush(s->dump); }
    if (s->stop_req || !s->worker_started || s->broken) goto skip;

    /* While hidden only the decoder settings go through: the phone sends them once, and without them
     * there would be no picture afterwards. */
    if (off_screen_locked(s) && !(kinds & NAL_CONFIG)) { s->need_key = 1; s->need_key_ms = 0; goto skip; }
    if (kinds & NAL_KEY) {
        s->need_key = s->lost = 0;
    } else if (s->need_key && (kinds & NAL_PICTURE)) {
        int64_t now = vid_now_ms();
        if (s->need_key_ms == 0) s->need_key_ms = now;
        if (now - s->need_key_ms < KEY_WAIT_MS) goto skip;
        s->need_key = 0;
    }
    if (s->q_count == VID_Q_SLOTS && !wait_space_locked(s)) {
        /* The decoder does not keep up or hangs. Sound, controller and connection must go on, so leave
         * this picture out and have the main program ask for a key frame. */
        s->need_key = s->lost = 1;
        s->need_key_ms = 0;
        goto skip;
    }
    if (s->stop_req) goto skip;
    vid_nal_slot_t *slot = &s->q[s->q_tail];
    if (slot->cap < len) {
        uint8_t *nb = (uint8_t *)realloc(slot->buf, len);
        if (!nb) {
            s->need_key = s->lost = 1;
            s->need_key_ms = 0;
            pthread_mutex_unlock(&s->lk);
            return false;
        }
        slot->buf = nb;
        slot->cap = len;
    }
    memcpy(slot->buf, data, len);
    slot->len = len;
    s->q_tail = (s->q_tail + 1) % VID_Q_SLOTS;
    s->q_count++;
    pthread_cond_signal(&s->q_cv);
skip:
    pthread_mutex_unlock(&s->lk);
    return true;
}

/* The phone's own wish. */
void aap_video_sink_set_visible(aap_video_sink_t *s, bool v) {
    if (!s || __atomic_load_n(&g_hold, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&s->lk);
    __atomic_store_n(&s->visible, v ? 1 : 0, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&s->q_space_cv);
    pthread_mutex_unlock(&s->lk);
    if (!v) surface_hide();
}

/* The program's decision, any thread. off: the picture is gone when this returns. */
void aap_video_global_allow(int on) {
    __atomic_store_n(&g_allow, on ? 1 : 0, __ATOMIC_RELAXED);
    if (on) return;
    surface_hide();
    pthread_mutex_lock(&g_active_lk);
    if (g_active_sink) {
        /* Free the session if it waits for the decoder. */
        pthread_mutex_lock(&g_active_sink->lk);
        pthread_cond_broadcast(&g_active_sink->q_space_cv);
        pthread_mutex_unlock(&g_active_sink->lk);
    }
    pthread_mutex_unlock(&g_active_lk);
}

void aap_video_global_hold(int on) { __atomic_store_n(&g_hold, on ? 1 : 0, __ATOMIC_RELAXED); }

int aap_video_global_lost_picture(void) {
    int r = 0;
    pthread_mutex_lock(&g_active_lk);
    if (g_active_sink) {
        pthread_mutex_lock(&g_active_sink->lk);
        r = g_active_sink->lost;
        pthread_mutex_unlock(&g_active_sink->lk);
    }
    pthread_mutex_unlock(&g_active_lk);
    return r;
}

/* No decoder or no surface: micro_aap ends the session, so that the phone does not play blind. */
bool aap_video_sink_failed(const aap_video_sink_t *s) {
    aap_video_sink_t *m = (aap_video_sink_t *)(uintptr_t)s;
    if (!m) return false;
    pthread_mutex_lock(&m->lk);
    bool r = m->broken != 0;
    pthread_mutex_unlock(&m->lk);
    return r;
}

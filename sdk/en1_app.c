/* Native HU_ENTRYNAV (Tegra 2 ARMv7 Cortex-A9 VFPv3-D16, glibc 2.15) starter app.
 *
 * Uses 100% real EntryNav1 APIs (runs identically on QEMU dev bench & real car):
 *   1. GENIVI LayerManager (libilmClient.so): creates 800x480 surface & toggles visibility
 *   2. EGL 1.4 + OpenGL ES 2.0 (libEGL.so / libGLESv2.so): renders GLSL ES 1.00 graphics
 *   3. BMW vmostd (FBlock 0xE5.01 via vmostctl): receives real iDrive knob & button events
 *
 * Controls:
 *   - Rotate iDrive knob -> moves glowing selector across 5 app slots (0..4)
 *   - Press knob         -> flashes active slot (simulated AA / app action)
 *   - BACK or MENU       -> hides ILM surface & exits cleanly back to BMW HmiMain3D
 *   - Optional arg: --frames N  (auto-exit after N frames, useful for automated testing)
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Minimal EGL / GLESv2 / ILM types (no external headers required) ---- */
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
#define GL_TRIANGLE_STRIP   0x0005

#define ILM_PIXELFORMAT_RGBA_8888 2u

static volatile int g_running = 1;
static volatile int g_slot = 0;       /* 0..4 highlighted tile */
static volatile int g_flash = 0;      /* frames remaining for press flash */
static volatile uint16_t g_last_pos = 0;
static volatile int g_have_pos = 0;
static volatile int g_rx_events = 0;
static pid_t g_vmost_pid = -1;

static void on_sig(int s) { (void)s; g_running = 0; }

/* ---- Real vmostd listener: spawns EntryNav1's unmodified vmostctl --reg-shadow=E5.01 on a PTY (line-buffered!) ---- */
static void *vmost_thread(void *arg) {
    (void)arg;
    int mfd = posix_openpt(O_RDWR | O_NOCTTY);
    int use_pty = (mfd >= 0 && grantpt(mfd) == 0 && unlockpt(mfd) == 0);
    int pfd[2] = {-1, -1};
    char sname[128] = {0};
    if (use_pty) {
        if (ptsname_r(mfd, sname, sizeof(sname)) != 0) use_pty = 0;
    }
    if (!use_pty) {
        if (mfd >= 0) { close(mfd); mfd = -1; }
        if (pipe(pfd) != 0) return NULL;
    }
    pid_t pid = fork();
    if (pid == 0) {
        if (use_pty) {
            close(mfd);
            setsid();
            int sfd = open(sname, O_RDWR);
            if (sfd >= 0) {
                dup2(sfd, 0); dup2(sfd, 1); dup2(sfd, 2);
                if (sfd > 2) close(sfd);
            }
        } else {
            close(pfd[0]);
            dup2(pfd[1], 1);
            dup2(pfd[1], 2);
            close(pfd[1]);
        }
        execl("/usr/bin/vmostctl", "vmostctl", "--reg-shadow=E5.01", "-w", "3600", (char *)NULL);
        _exit(127);
    }
    int rfd = use_pty ? mfd : pfd[0];
    if (!use_pty) close(pfd[1]);
    g_vmost_pid = pid;
    printf("[en1_app] vmostctl pid=%d (%s)\n", (int)pid, use_pty ? "pty" : "pipe");
    fflush(stdout);

    char line[512];
    int pos = 0;
    while (g_running) {
        char ch;
        ssize_t r = read(rfd, &ch, 1);
        if (r <= 0) break;
        if (ch == '\r') continue;
        if (ch != '\n') {
            if (pos < (int)sizeof(line) - 1) line[pos++] = ch;
            continue;
        }
        line[pos] = 0; pos = 0;
        /* Match vmostctl output for FBlock 0xE5.01 C10 (Rotary) & C20 (PushButton) */
        char *p = strcasestr(line, "e5.01.");
        if (!p) continue;
        unsigned int fid = 0, op = 0;
        char hx[128] = {0};
        if (sscanf(p + 6, "%x.%x.%127s", &fid, &op, hx) >= 3) {
            unsigned int b[8] = {0};
            int nb = 0;
            for (int i = 0; hx[i * 2] && hx[i * 2 + 1] && nb < 8; i++) {
                unsigned int v = 0;
                if (sscanf(hx + i * 2, "%2x", &v) != 1) break;
                b[nb++] = v;
            }
            if (fid == 0xC10 && nb >= 5) {
                uint16_t cur = (uint16_t)((b[3] << 8) | b[4]);
                if (g_have_pos) {
                    int16_t delta = (int16_t)(cur - g_last_pos);
                    if (delta != 0) {
                        int s = (g_slot + (delta > 0 ? 1 : -1)) % 5;
                        if (s < 0) s += 5;
                        g_slot = s;
                        g_rx_events++;
                        printf("[en1_app] ZBE rotary delta=%d -> slot=%d\n", (int)delta, s);
                        fflush(stdout);
                    }
                }
                g_last_pos = cur;
                g_have_pos = 1;
            } else if (fid == 0xC20 && nb >= 7) {
                int state = b[3], dir = b[4], field = b[5], bits = b[6];
                if (state == 1) {
                    g_rx_events++;
                    printf("[en1_app] ZBE button dir=%d field=0x%02x bits=0x%02x\n", dir, field, bits);
                    fflush(stdout);
                    if (field == 0x1E && (bits & 0x01)) {
                        g_flash = 8;
                    } else if (field == 0x00 && (bits & 0x03)) {
                        /* MENU (0x01) or BACK (0x02) -> return to BMW HmiMain3D */
                        printf("[en1_app] exiting back to BMW HmiMain3D\n");
                        fflush(stdout);
                        g_running = 0;
                    } else if (field == 0x1D && dir == 4) {
                        g_slot = (g_slot + 1) % 5;
                    } else if (field == 0x1D && dir == 1) {
                        g_slot = (g_slot + 4) % 5;
                    }
                }
            }
        }
    }
    close(rfd);
    if (g_vmost_pid > 0) {
        kill(g_vmost_pid, SIGTERM);
        waitpid(g_vmost_pid, NULL, 0);
        g_vmost_pid = -1;
    }
    return NULL;
}

/* ---- GLSL ES 1.00 shaders for crisp vector UI ---- */
static const char *VS_SRC =
    "attribute vec2 a_pos;\n"
    "uniform vec4 u_rect;\n"   /* x, y, w, h in NDC (-1..1) */
    "void main() {\n"
    "  vec2 p = u_rect.xy + a_pos * u_rect.zw;\n"
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";

static const char *FS_SRC =
    "precision mediump float;\n"
    "uniform vec4 u_col;\n"
    "void main() {\n"
    "  gl_FragColor = u_col;\n"
    "}\n";

int main(int argc, char **argv) {
    int max_frames = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--frames")) max_frames = atoi(argv[i + 1]);
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    /* 1. Load real GENIVI ILM (LayerManagerService on car, multi-surface shim on QEMU) */
    void *lilm = dlopen("libilmClient.so", RTLD_LAZY);
    void *legl = dlopen("libEGL.so", RTLD_LAZY);
    void *lgl  = dlopen("libGLESv2.so", RTLD_LAZY);
    if (!lilm || !legl || !lgl) {
        fprintf(stderr, "[en1_app] dlopen failed: ilm=%p egl=%p gl=%p\n", lilm, legl, lgl);
        return 1;
    }

    int (*p_ilm_init)(void) = dlsym(lilm, "ilm_init");
    int (*p_ilm_destroy)(void) = dlsym(lilm, "ilm_destroy");
    int (*p_ilm_commit)(void) = dlsym(lilm, "ilm_commitChanges");
    int (*p_ilm_surfCreate)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *) = dlsym(lilm, "ilm_surfaceCreate");
    int (*p_ilm_surfRemove)(uint32_t) = dlsym(lilm, "ilm_surfaceRemove");
    int (*p_ilm_surfVis)(uint32_t, uint8_t) = dlsym(lilm, "ilm_surfaceSetVisibility");
    int (*p_ilm_surfOpac)(uint32_t, float) = dlsym(lilm, "ilm_surfaceSetOpacity");

    EGLDisplay (*p_eglGetDisplay)(void *) = dlsym(legl, "eglGetDisplay");
    EGLBoolean (*p_eglInit)(EGLDisplay, EGLint *, EGLint *) = dlsym(legl, "eglInitialize");
    EGLBoolean (*p_eglBindAPI)(unsigned int) = dlsym(legl, "eglBindAPI");
    EGLBoolean (*p_eglChooseCfg)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = dlsym(legl, "eglChooseConfig");
    EGLSurface (*p_eglCreateWin)(EGLDisplay, EGLConfig, void *, const EGLint *) = dlsym(legl, "eglCreateWindowSurface");
    EGLContext (*p_eglCreateCtx)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = dlsym(legl, "eglCreateContext");
    EGLBoolean (*p_eglMakeCur)(EGLDisplay, EGLSurface, EGLSurface, EGLContext) = dlsym(legl, "eglMakeCurrent");
    EGLBoolean (*p_eglSwap)(EGLDisplay, EGLSurface) = dlsym(legl, "eglSwapBuffers");

    void (*p_glViewport)(GLint, GLint, GLsizei, GLsizei) = dlsym(lgl, "glViewport");
    void (*p_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = dlsym(lgl, "glClearColor");
    void (*p_glClear)(GLbitfield) = dlsym(lgl, "glClear");
    GLuint (*p_glCreateShader)(GLenum) = dlsym(lgl, "glCreateShader");
    void (*p_glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *) = dlsym(lgl, "glShaderSource");
    void (*p_glCompileShader)(GLuint) = dlsym(lgl, "glCompileShader");
    GLuint (*p_glCreateProgram)(void) = dlsym(lgl, "glCreateProgram");
    void (*p_glAttachShader)(GLuint, GLuint) = dlsym(lgl, "glAttachShader");
    void (*p_glLinkProgram)(GLuint) = dlsym(lgl, "glLinkProgram");
    void (*p_glUseProgram)(GLuint) = dlsym(lgl, "glUseProgram");
    GLint (*p_glGetAttribLoc)(GLuint, const GLchar *) = dlsym(lgl, "glGetAttribLocation");
    GLint (*p_glGetUniformLoc)(GLuint, const GLchar *) = dlsym(lgl, "glGetUniformLocation");
    void (*p_glUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat) = dlsym(lgl, "glUniform4f");
    void (*p_glGenBuffers)(GLsizei, GLuint *) = dlsym(lgl, "glGenBuffers");
    void (*p_glBindBuffer)(GLenum, GLuint) = dlsym(lgl, "glBindBuffer");
    void (*p_glBufferData)(GLenum, intptr_t, const void *, GLenum) = dlsym(lgl, "glBufferData");
    void (*p_glEnableVAA)(GLuint) = dlsym(lgl, "glEnableVertexAttribArray");
    void (*p_glVAP)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) = dlsym(lgl, "glVertexAttribPointer");
    void (*p_glDrawArrays)(GLenum, GLint, GLsizei) = dlsym(lgl, "glDrawArrays");

    /* Create ILM surface (800x480) */
    uint32_t surf_id = 0x5001;
    p_ilm_init();
    p_ilm_surfCreate(0, 800, 480, ILM_PIXELFORMAT_RGBA_8888, &surf_id);
    p_ilm_surfOpac(surf_id, 1.0f);
    p_ilm_surfVis(surf_id, 1);

    /* Init EGL 1.4 + OpenGL ES 2.0 */
    EGLDisplay dpy = p_eglGetDisplay(NULL);
    EGLint maj = 0, min = 0;
    p_eglInit(dpy, &maj, &min);
    p_eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    p_eglChooseCfg(dpy, cfg_attr, &cfg, 1, &ncfg);
    EGLSurface surf = p_eglCreateWin(dpy, cfg, (void *)(uintptr_t)surf_id, NULL);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = p_eglCreateCtx(dpy, cfg, NULL, ctx_attr);
    p_eglMakeCur(dpy, surf, surf, ctx);

    /* Compile GLSL ES 1.00 quad shader */
    GLuint vs = p_glCreateShader(GL_VERTEX_SHADER);
    p_glShaderSource(vs, 1, &VS_SRC, NULL);
    p_glCompileShader(vs);
    GLuint fs = p_glCreateShader(GL_FRAGMENT_SHADER);
    p_glShaderSource(fs, 1, &FS_SRC, NULL);
    p_glCompileShader(fs);
    GLuint prog = p_glCreateProgram();
    p_glAttachShader(prog, vs);
    p_glAttachShader(prog, fs);
    p_glLinkProgram(prog);
    p_glUseProgram(prog);

    GLint loc_pos = p_glGetAttribLoc(prog, "a_pos");
    GLint loc_rect = p_glGetUniformLoc(prog, "u_rect");
    GLint loc_col = p_glGetUniformLoc(prog, "u_col");

    const float quad[8] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f };
    GLuint vbo = 0;
    p_glGenBuffers(1, &vbo);
    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glBufferData(GL_ARRAY_BUFFER, (intptr_t)sizeof(quad), quad, GL_STATIC_DRAW);
    p_glEnableVAA((GLuint)loc_pos);
    p_glVAP((GLuint)loc_pos, 2, GL_FLOAT, 0, 0, (const void *)0);

    /* Start real vmostd ZBE listener thread */
    pthread_t vt;
    pthread_create(&vt, NULL, vmost_thread, NULL);

    /* Commit ILM visibility -> switches screen to this native app! */
    p_ilm_commit();
    printf("[en1_app] EGL %d.%d ready, ILM surface 0x%x visible (800x480)\n", maj, min, surf_id);
    fflush(stdout);

    int frame = 0;
    while (g_running) {
        p_glViewport(0, 0, 800, 480);
        /* Dark Android Auto-style slate backdrop */
        p_glClearColor(0.05f, 0.07f, 0.11f, 1.0f);
        p_glClear(GL_COLOR_BUFFER_BIT);

        float t = (float)frame * 0.15f;
        /* Left sidebar dock (like AA rail) */
        p_glUniform4f(loc_rect, -1.0f, -1.0f, 0.20f, 2.0f);
        p_glUniform4f(loc_col, 0.09f, 0.12f, 0.18f, 1.0f);
        p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        /* Top header strip (teal accent bar) */
        p_glUniform4f(loc_rect, -0.74f, 0.72f, 1.68f, 0.18f);
        p_glUniform4f(loc_col, 0.08f, 0.56f, 0.78f, 1.0f);
        p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        /* 5 interactive slots controlled by real iDrive rotary knob (0xE5.01) */
        for (int i = 0; i < 5; i++) {
            float x = -0.72f + (float)i * 0.335f;
            int sel = (i == g_slot);
            if (sel && g_flash > 0) {
                p_glUniform4f(loc_col, 0.20f, 0.92f, 0.55f, 1.0f);
            } else if (sel) {
                p_glUniform4f(loc_col, 0.96f, 0.42f, 0.08f, 1.0f);
            } else {
                p_glUniform4f(loc_col, 0.14f, 0.19f, 0.27f, 1.0f);
            }
            p_glUniform4f(loc_rect, x, -0.22f, 0.29f, 0.68f);
            p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }

        /* Animated heartbeat bar proving live EGL rendering */
        float bar_w = 0.20f + 0.60f * (0.5f + 0.5f * sinf(t));
        p_glUniform4f(loc_rect, -0.72f, -0.72f, bar_w, 0.10f);
        p_glUniform4f(loc_col, 0.18f, 0.78f, 0.48f, 1.0f);
        p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        p_eglSwap(dpy, surf);
        if (g_flash > 0) g_flash--;
        frame++;
        if (max_frames > 0 && frame >= max_frames) break;
        usleep(100000); /* ~10 fps target (no busy-spin) */
    }

    /* Hide ILM surface & return display cleanly to BMW HmiMain3D */
    g_running = 0;
    p_ilm_surfVis(surf_id, 0);
    p_ilm_commit();
    p_ilm_surfRemove(surf_id);
    p_ilm_destroy();
    if (g_vmost_pid > 0) kill(g_vmost_pid, SIGTERM);
    pthread_join(vt, NULL);
    printf("[en1_app] exited cleanly after %d frames (%d MOST events)\n", frame, g_rx_events);
    return 0;
}

/* EntryNav1 (32-bit armhf) EGL + GLESv2 bridge -> host IDEmu\bin\glhost7.exe (RTX 4060 OpenGL 4.1).
 * Uses the exact wire protocol of src/mgu/proto.h ([u32 op][u32 len][payload]),
 * with explicit 64-bit u64/i64 types for 32-bit ARM compatibility!
 * Transport: /dev/ttyS0 (QEMU -device pci-serial,chardev=gl -> TCP 127.0.0.1:<port>).
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <stdarg.h>
#include <dlfcn.h>
#include <pthread.h>

#include "../ref_idemu/gl_ids.h"

enum {
    OP_NOP, OP_INIT_SURFACE, OP_SWAP, OP_GEN, OP_DELETE, OP_CREATE_SHADER, OP_CREATE_PROGRAM, OP_DELETE_SHADER, OP_DELETE_PROGRAM,
    OP_SIMPLE,
    OP_SHADER_SOURCE, OP_BUFFER_DATA, OP_TEX_IMAGE, OP_TEX_SUBIMAGE, OP_COMPRESSED_SUBIMAGE, OP_UNIFORMV, OP_DRAW_BUFFERS,
    OP_GET_INTEGERV, OP_GET_SHADERIV, OP_GET_PROGRAMIV, OP_GET_SHADER_LOG, OP_GET_PROGRAM_LOG, OP_GET_ATTRIB_LOC, OP_GET_UNIFORM_LOC,
    OP_CHECK_FB, OP_READ_PIXELS, OP_FINISH, OP_BUFFER_SUBDATA
};

typedef uint32_t u32;
typedef uint8_t  u8;
typedef uint64_t u64;
typedef int64_t  i64;
typedef unsigned int GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef unsigned char GLboolean;
typedef float GLfloat;
typedef intptr_t GLsizeiptr, GLintptr;
typedef char GLchar;

#define EXPORT __attribute__((visibility("default")))
static inline u64 A_F(float x) { union { float f; u32 u; } v; v.f = x; return (u64)v.u; }

static int fd = -1;
static pthread_mutex_t gl_lk = PTHREAD_MUTEX_INITIALIZER;
static u8 ob[1 << 18];
static u32 ol = 0;
static u32 next_id = 1;
static u32 unpack_align = 4, unpack_rowlen = 0;
static int cur_w = 800, cur_h = 480;
static u32 egl_surf_count = 0;
static GLuint cur_fbo = 0, cur_vbo = 0, cur_ebo = 0;
static u32 cnt_client_v = 0, cnt_client_i = 0, cnt_comp = 0, cnt_copy = 0, cnt_swap = 0, cnt_draws = 0, cnt_shfail = 0, cnt_pgfail = 0, cnt_tx = 0;
static GLfloat clear_col[4] = {0,0,0,1};
static int en_depth = 0, en_blend = 0, en_scissor = 0, en_stencil = 0, en_cull = 0;

static void elog(const char *fmt, ...) {
    static int cfd = -2;
    if (cfd == -2) cfd = open("/dev/ttyAMA0", O_WRONLY | O_NOCTTY);
    char buf[256];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
        if (cfd >= 0) (void)!write(cfd, buf, (size_t)n);
        else (void)!write(2, buf, (size_t)n);
    }
}
#define fprintf(stream, ...) elog(__VA_ARGS__)

static void io_init(void) {
    if (fd >= 0) return;
    const char *dev = getenv("EN1_GL_DEV");
    if (!dev || !*dev) dev = "/dev/ttyS0";
    fd = open(dev, O_RDWR | O_NOCTTY);
    if (fd >= 0) {
        struct termios t;
        if (tcgetattr(fd, &t) == 0) {
            cfmakeraw(&t);
            t.c_cc[VMIN] = 1;
            t.c_cc[VTIME] = 0;
            tcsetattr(fd, TCSANOW, &t);
        }
        elog("liben1gl: connected to %s\n", dev);
    } else {
        elog("liben1gl: FAILED to open %s\n", dev);
    }
}

static void flush_lk(void) {
    io_init();
    if (fd < 0) { ol = 0; return; }
    u32 o = 0;
    while (o < ol) {
        ssize_t n = write(fd, ob + o, ol - o);
        if (n <= 0) { usleep(500); continue; }
        o += (u32)n;
    }
    ol = 0;
}

static void raw_lk(const void *p, u32 n) {
    const u8 *s = (const u8 *)p;
    while (n) {
        u32 c = (u32)sizeof(ob) - ol;
        if (c > n) c = n;
        memcpy(ob + ol, s, c);
        ol += c;
        s += c;
        n -= c;
        if (ol == sizeof(ob)) flush_lk();
    }
}
static void p32(u32 v) { raw_lk(&v, 4); }
static void p64(u64 v) { raw_lk(&v, 8); }
static void hdr(u32 op, u32 len) { p32(op); p32(len); }

static void rd_lk(void *p, u32 n) {
    flush_lk();
    if (fd < 0) { memset(p, 0, n); return; }
    u8 *d = (u8 *)p;
    while (n) {
        ssize_t r = read(fd, d, n);
        if (r <= 0) { usleep(500); continue; }
        d += r;
        n -= (u32)r;
    }
}
static u32 rd32_lk(void) { u32 v = 0; rd_lk(&v, 4); return v; }

/* Minimal uniform reflection table for glGetActiveUniform / GL_ACTIVE_UNIFORMS
 * (glhost7 wire protocol doesn't expose OP_GET_ACTIVE_UNIFORM, and HmiMain3D discovers
 * every uniform location via glGetActiveUniform -> glGetUniformLocation!) */
#define MAX_SH_OBJ 2048
#define MAX_UNIS 64
typedef struct { char name[64]; GLenum type; GLint size; } UniInfo;
typedef struct { int n; UniInfo u[MAX_UNIS]; } UniList;
static UniList *sh_unis[MAX_SH_OBJ];
static UniList *pg_unis[MAX_SH_OBJ];
static GLuint pg_att[MAX_SH_OBJ][8];
static int pg_natt[MAX_SH_OBJ];

static GLenum glsl_type_enum(const char *t) {
    if (!strcmp(t, "float")) return 0x1406;
    if (!strcmp(t, "vec2")) return 0x8B50;
    if (!strcmp(t, "vec3")) return 0x8B51;
    if (!strcmp(t, "vec4")) return 0x8B52;
    if (!strcmp(t, "int")) return 0x1404;
    if (!strcmp(t, "ivec2")) return 0x8B53;
    if (!strcmp(t, "ivec3")) return 0x8B54;
    if (!strcmp(t, "ivec4")) return 0x8B55;
    if (!strcmp(t, "bool")) return 0x8B56;
    if (!strcmp(t, "mat2")) return 0x8B5A;
    if (!strcmp(t, "mat3")) return 0x8B5B;
    if (!strcmp(t, "mat4")) return 0x8B5C;
    if (!strcmp(t, "sampler2D")) return 0x8B5E;
    if (!strcmp(t, "samplerCube")) return 0x8B60;
    return 0;
}
static void add_uni(UniList *L, const char *name, GLenum type, GLint size) {
    if (!L || !name || !*name || !type) return;
    for (int i = 0; i < L->n; i++) if (!strcmp(L->u[i].name, name)) return;
    if (L->n >= MAX_UNIS) return;
    strncpy(L->u[L->n].name, name, 63); L->u[L->n].name[63] = 0;
    L->u[L->n].type = type; L->u[L->n].size = size; L->n++;
}
static void parse_shader_uniforms(GLuint sh, const char *src, u32 tot) {
    if (sh >= MAX_SH_OBJ) return;
    if (!sh_unis[sh]) sh_unis[sh] = (UniList *)calloc(1, sizeof(UniList));
    UniList *L = sh_unis[sh];
    L->n = 0;
    char *buf = (char *)malloc(tot + 1);
    if (!buf) return;
    memcpy(buf, src, tot); buf[tot] = 0;
    char *p = buf;
    while ((p = strstr(p, "uniform")) != NULL) {
        if (p != buf && (p[-1] == '_' || (p[-1] >= 'a' && p[-1] <= 'z') || (p[-1] >= 'A' && p[-1] <= 'Z') || (p[-1] >= '0' && p[-1] <= '9'))) { p += 7; continue; }
        if (p[7] != ' ' && p[7] != '\t' && p[7] != '\r' && p[7] != '\n') { p += 7; continue; }
        p += 7;
        char *semi = strchr(p, ';');
        if (!semi) break;
        char stmt[512];
        size_t sl = (size_t)(semi - p);
        if (sl >= sizeof(stmt)) sl = sizeof(stmt) - 1;
        memcpy(stmt, p, sl); stmt[sl] = 0;
        p = semi + 1;
        /* Strip precision qualifiers and parse type + comma-separated names */
        char *tok = stmt;
        char type[64] = {0};
        while (*tok) {
            while (*tok == ' ' || *tok == '\t' || *tok == '\r' || *tok == '\n') tok++;
            if (!*tok) break;
            char word[64]; int wi = 0;
            while (*tok && *tok != ' ' && *tok != '\t' && *tok != '\r' && *tok != '\n' && *tok != ',' && *tok != '[')
                if (wi < 63) word[wi++] = *tok++; else tok++;
            word[wi] = 0;
            if (!wi) { tok++; continue; }
            if (!strcmp(word, "lowp") || !strcmp(word, "mediump") || !strcmp(word, "highp")) continue;
            if (!type[0]) { strncpy(type, word, 63); continue; }
            int arr = 1;
            if (*tok == '[') { arr = atoi(tok + 1); if (arr < 1) arr = 1; while (*tok && *tok != ']') tok++; if (*tok == ']') tok++; }
            while (*tok == ' ' || *tok == '\t' || *tok == ',') tok++;
            if (!strcmp(type, "material")) {
                char fn[64];
                snprintf(fn, 64, "%s.ambient", word); add_uni(L, fn, 0x8B52, 1);
                snprintf(fn, 64, "%s.diffuse", word); add_uni(L, fn, 0x8B52, 1);
                snprintf(fn, 64, "%s.emissive", word); add_uni(L, fn, 0x8B52, 1);
                snprintf(fn, 64, "%s.specular", word); add_uni(L, fn, 0x8B52, 1);
                snprintf(fn, 64, "%s.shininess", word); add_uni(L, fn, 0x1406, 1);
            } else {
                add_uni(L, word, glsl_type_enum(type), arr);
            }
        }
    }
    free(buf);
}

static u32 cnt_tr = 0;
static void trace_simple(u32 fn, u64 *a, int n) {
    (void)fn; (void)a; (void)n; (void)cnt_tr;
}
static void simple(u32 fn, int n, ...) {
    va_list ap;
    va_start(ap, n);
    u64 a[12] = {0};
    for (int i = 0; i < n && i < 12; i++) {
        a[i] = va_arg(ap, u64);
    }
    va_end(ap);
    trace_simple(fn, a, n);
    pthread_mutex_lock(&gl_lk);
    if (fn == F_PixelStorei) {
        if (a[0] == 0x0CF5) unpack_align = (u32)a[1];
        else if (a[0] == 0x0CF2) unpack_rowlen = (u32)a[1];
    } else if (fn == F_BindFramebuffer) {
        cur_fbo = (GLuint)a[1];
    } else if (fn == F_BindBuffer) {
        if ((u32)a[0] == 0x8892) cur_vbo = (GLuint)a[1];
        else if ((u32)a[0] == 0x8893) cur_ebo = (GLuint)a[1];
    } else if (fn == F_DrawArrays) {
        cnt_draws++;
    } else if (fn == F_DrawElements) {
        cnt_draws++;
        if (cur_ebo == 0 && a[3] != 0 && cnt_client_i++ < 5)
            fprintf(stderr, "liben1gl: WARN client-side DrawElements ptr=0x%llx cnt=%llu\n", (unsigned long long)a[3], (unsigned long long)a[1]);
    } else if (fn == F_VertexAttribPointer) {
        if (cur_vbo == 0 && a[5] != 0 && cnt_client_v++ < 5)
            fprintf(stderr, "liben1gl: WARN client-side VertexAttribPointer idx=%llu ptr=0x%llx\n", (unsigned long long)a[0], (unsigned long long)a[5]);
    } else if (fn == F_Enable) {
        u32 cap = (u32)a[0];
        if (cap == 0x0B71) en_depth = 1; else if (cap == 0x0BE2) en_blend = 1;
        else if (cap == 0x0C11) en_scissor = 1; else if (cap == 0x0B90) en_stencil = 1;
        else if (cap == 0x0B44) en_cull = 1;
    } else if (fn == F_Disable) {
        u32 cap = (u32)a[0];
        if (cap == 0x0B71) en_depth = 0; else if (cap == 0x0BE2) en_blend = 0;
        else if (cap == 0x0C11) en_scissor = 0; else if (cap == 0x0B90) en_stencil = 0;
        else if (cap == 0x0B44) en_cull = 0;
    }
    hdr(OP_SIMPLE, (u32)(8 + 8 * n));
    p32(fn); p32((u32)n);
    for (int i = 0; i < n; i++) p64(a[i]);
    pthread_mutex_unlock(&gl_lk);
}

/* Explicit 64-bit casts for all scalar GLES2 calls matching glhost7.exe F_* enum IDs */
EXPORT void glActiveTexture(GLenum a0) { simple(F_ActiveTexture, 1, (u64)a0); }
EXPORT void glAttachShader(GLuint p, GLuint s) {
    if (p < MAX_SH_OBJ && pg_natt[p] < 8) pg_att[p][pg_natt[p]++] = s;
    simple(F_AttachShader, 2, (u64)p, (u64)s);
}
EXPORT void glBindBuffer(GLenum a0, GLuint a1) { simple(F_BindBuffer, 2, (u64)a0, (u64)a1); }
EXPORT void glBindFramebuffer(GLenum a0, GLuint a1) { simple(F_BindFramebuffer, 2, (u64)a0, (u64)a1); }
EXPORT void glBindRenderbuffer(GLenum a0, GLuint a1) { simple(F_BindRenderbuffer, 2, (u64)a0, (u64)a1); }
EXPORT void glBindTexture(GLenum a0, GLuint a1) { simple(F_BindTexture, 2, (u64)a0, (u64)a1); }
EXPORT void glBlendColor(GLfloat a0, GLfloat a1, GLfloat a2, GLfloat a3) { simple(F_BlendColor, 4, A_F(a0), A_F(a1), A_F(a2), A_F(a3)); }
EXPORT void glBlendEquation(GLenum a0) { simple(F_BlendEquation, 1, (u64)a0); }
EXPORT void glBlendEquationSeparate(GLenum a0, GLenum a1) { simple(F_BlendEquationSeparate, 2, (u64)a0, (u64)a1); }
EXPORT void glBlendFunc(GLenum a0, GLenum a1) { simple(F_BlendFunc, 2, (u64)a0, (u64)a1); }
EXPORT void glBlendFuncSeparate(GLenum a0, GLenum a1, GLenum a2, GLenum a3) { simple(F_BlendFuncSeparate, 4, (u64)a0, (u64)a1, (u64)a2, (u64)a3); }
EXPORT void glClear(GLbitfield a0) { simple(F_Clear, 1, (u64)a0); }
EXPORT void glClearColor(GLfloat a0, GLfloat a1, GLfloat a2, GLfloat a3) {
    clear_col[0]=a0; clear_col[1]=a1; clear_col[2]=a2; clear_col[3]=a3;
    simple(F_ClearColor, 4, A_F(a0), A_F(a1), A_F(a2), A_F(a3));
}
EXPORT void glClearDepthf(GLfloat a0) { simple(F_ClearDepthf, 1, A_F(a0)); }
EXPORT void glClearStencil(GLint a0) { simple(F_ClearStencil, 1, (u64)(uint32_t)a0); }
EXPORT void glColorMask(GLboolean a0, GLboolean a1, GLboolean a2, GLboolean a3) { simple(F_ColorMask, 4, (u64)a0, (u64)a1, (u64)a2, (u64)a3); }
EXPORT void glCompileShader(GLuint a0) { simple(F_CompileShader, 1, (u64)a0); }
EXPORT void glCullFace(GLenum a0) { simple(F_CullFace, 1, (u64)a0); }
EXPORT void glDepthFunc(GLenum a0) { simple(F_DepthFunc, 1, (u64)a0); }
EXPORT void glDepthMask(GLboolean a0) { simple(F_DepthMask, 1, (u64)a0); }
EXPORT void glDepthRangef(GLfloat a0, GLfloat a1) { simple(F_DepthRangef, 2, A_F(a0), A_F(a1)); }
EXPORT void glDisable(GLenum a0) { simple(F_Disable, 1, (u64)a0); }
EXPORT void glDisableVertexAttribArray(GLuint a0) { simple(F_DisableVertexAttribArray, 1, (u64)a0); }
EXPORT void glDrawArrays(GLenum a0, GLint a1, GLsizei a2) { simple(F_DrawArrays, 3, (u64)a0, (u64)(uint32_t)a1, (u64)(uint32_t)a2); }
EXPORT void glDrawElements(GLenum a0, GLsizei a1, GLenum a2, const void *a3) { simple(F_DrawElements, 4, (u64)a0, (u64)(uint32_t)a1, (u64)a2, (u64)(uintptr_t)a3); }
EXPORT void glEnable(GLenum a0) { simple(F_Enable, 1, (u64)a0); }
EXPORT void glEnableVertexAttribArray(GLuint a0) { simple(F_EnableVertexAttribArray, 1, (u64)a0); }
EXPORT void glFramebufferRenderbuffer(GLenum a0, GLenum a1, GLenum a2, GLuint a3) { simple(F_FramebufferRenderbuffer, 4, (u64)a0, (u64)a1, (u64)a2, (u64)a3); }
EXPORT void glFramebufferTexture2D(GLenum a0, GLenum a1, GLenum a2, GLuint a3, GLint a4) { simple(F_FramebufferTexture2D, 5, (u64)a0, (u64)a1, (u64)a2, (u64)a3, (u64)(uint32_t)a4); }
EXPORT void glFrontFace(GLenum a0) { simple(F_FrontFace, 1, (u64)a0); }
EXPORT void glGenerateMipmap(GLenum a0) { simple(F_GenerateMipmap, 1, (u64)a0); }
EXPORT void glHint(GLenum a0, GLenum a1) { simple(F_Hint, 2, (u64)a0, (u64)a1); }
EXPORT void glLineWidth(GLfloat a0) { simple(F_LineWidth, 1, A_F(a0)); }
EXPORT void glLinkProgram(GLuint p) {
    simple(F_LinkProgram, 1, (u64)p);
    if (p < MAX_SH_OBJ) {
        if (!pg_unis[p]) pg_unis[p] = (UniList *)calloc(1, sizeof(UniList));
        UniList *PL = pg_unis[p];
        PL->n = 0;
        for (int i = 0; i < pg_natt[p]; i++) {
            GLuint s = pg_att[p][i];
            if (s < MAX_SH_OBJ && sh_unis[s]) {
                for (int j = 0; j < sh_unis[s]->n; j++) {
                    add_uni(PL, sh_unis[s]->u[j].name, sh_unis[s]->u[j].type, sh_unis[s]->u[j].size);
                }
            }
        }
    }
}
EXPORT void glPixelStorei(GLenum a0, GLint a1) { simple(F_PixelStorei, 2, (u64)a0, (u64)(uint32_t)a1); }
EXPORT void glPolygonOffset(GLfloat a0, GLfloat a1) { simple(F_PolygonOffset, 2, A_F(a0), A_F(a1)); }
EXPORT void glRenderbufferStorage(GLenum t, GLenum ifmt, GLsizei w, GLsizei h) { simple(F_RenderbufferStorageMultisample, 5, (u64)t, (u64)0, (u64)ifmt, (u64)(uint32_t)w, (u64)(uint32_t)h); }
EXPORT void glSampleCoverage(GLfloat a0, GLboolean a1) { simple(F_SampleCoverage, 2, A_F(a0), (u64)a1); }
EXPORT void glScissor(GLint a0, GLint a1, GLsizei a2, GLsizei a3) { simple(F_Scissor, 4, (u64)(uint32_t)a0, (u64)(uint32_t)a1, (u64)(uint32_t)a2, (u64)(uint32_t)a3); }
EXPORT void glStencilFunc(GLenum a0, GLint a1, GLuint a2) { simple(F_StencilFunc, 3, (u64)a0, (u64)(uint32_t)a1, (u64)a2); }
EXPORT void glStencilFuncSeparate(GLenum a0, GLenum a1, GLint a2, GLuint a3) { simple(F_StencilFuncSeparate, 4, (u64)a0, (u64)a1, (u64)(uint32_t)a2, (u64)a3); }
EXPORT void glStencilMask(GLuint a0) { simple(F_StencilMask, 1, (u64)a0); }
EXPORT void glStencilMaskSeparate(GLenum a0, GLuint a1) { (void)a0; simple(F_StencilMask, 1, (u64)a1); }
EXPORT void glStencilOp(GLenum a0, GLenum a1, GLenum a2) { simple(F_StencilOp, 3, (u64)a0, (u64)a1, (u64)a2); }
EXPORT void glStencilOpSeparate(GLenum a0, GLenum a1, GLenum a2, GLenum a3) { simple(F_StencilOpSeparate, 4, (u64)a0, (u64)a1, (u64)a2, (u64)a3); }
EXPORT void glTexParameterf(GLenum a0, GLenum a1, GLfloat a2) { simple(F_TexParameterf, 3, (u64)a0, (u64)a1, A_F(a2)); }
EXPORT void glTexParameteri(GLenum a0, GLenum a1, GLint a2) { simple(F_TexParameteri, 3, (u64)a0, (u64)a1, (u64)(uint32_t)a2); }
EXPORT void glUniform1f(GLint a0, GLfloat a1) { simple(F_Uniform1f, 2, (u64)(uint32_t)a0, A_F(a1)); }
EXPORT void glUniform1i(GLint a0, GLint a1) { simple(F_Uniform1i, 2, (u64)(uint32_t)a0, (u64)(uint32_t)a1); }
EXPORT void glUniform2f(GLint a0, GLfloat a1, GLfloat a2) { simple(F_Uniform2f, 3, (u64)(uint32_t)a0, A_F(a1), A_F(a2)); }
EXPORT void glUniform3f(GLint a0, GLfloat a1, GLfloat a2, GLfloat a3) { simple(F_Uniform3f, 4, (u64)(uint32_t)a0, A_F(a1), A_F(a2), A_F(a3)); }
EXPORT void glUniform4f(GLint a0, GLfloat a1, GLfloat a2, GLfloat a3, GLfloat a4) { simple(F_Uniform4f, 5, (u64)(uint32_t)a0, A_F(a1), A_F(a2), A_F(a3), A_F(a4)); }
EXPORT void glUseProgram(GLuint a0) { simple(F_UseProgram, 1, (u64)a0); }
EXPORT void glVertexAttrib4f(GLuint a0, GLfloat a1, GLfloat a2, GLfloat a3, GLfloat a4) { simple(F_VertexAttrib4f, 5, (u64)a0, A_F(a1), A_F(a2), A_F(a3), A_F(a4)); }
EXPORT void glVertexAttribPointer(GLuint a0, GLint a1, GLenum a2, GLboolean a3, GLsizei a4, const void *a5) {
    simple(F_VertexAttribPointer, 6, (u64)a0, (u64)(uint32_t)a1, (u64)a2, (u64)a3, (u64)(uint32_t)a4, (u64)(uintptr_t)a5);
}
EXPORT void glViewport(GLint a0, GLint a1, GLsizei a2, GLsizei a3) { simple(F_Viewport, 4, (u64)(uint32_t)a0, (u64)(uint32_t)a1, (u64)(uint32_t)a2, (u64)(uint32_t)a3); }

/* Pixel data size helper */
static int comps(GLenum f) {
    switch (f) {
        case 0x1908: case 0x8D99: return 4; /* RGBA */
        case 0x1907: case 0x8D98: return 3; /* RGB */
        case 0x8227: case 0x8228: case 0x190A: case 0x84F9: return 2; /* RG, LA */
        default: return 1;
    }
}
static int pixb(GLenum f, GLenum t) {
    int c = comps(f);
    switch (t) {
        case 0x1401: case 0x1400: return c;
        case 0x1403: case 0x1402: case 0x140B: return 2 * c;
        case 0x8363: case 0x8033: case 0x8034: return 2;
        case 0x1405: case 0x1404: case 0x1406: return 4 * c;
    }
    return 4 * c;
}
static u32 dlen(int w, int h, GLenum f, GLenum t) {
    u32 pb = (u32)pixb(f, t), rl = unpack_rowlen ? unpack_rowlen : (u32)w, a = unpack_align ? unpack_align : 1;
    u32 stride = (rl * pb + a - 1) / a * a;
    return stride * (u32)h;
}

enum { K_TEX, K_BUF, K_FBO, K_RBO, K_SAMP, K_VAO };
static void gen(int kind, GLsizei n, GLuint *out) {
    if (n <= 0 || !out) return;
    pthread_mutex_lock(&gl_lk);
    hdr(OP_GEN, (u32)(8 + 4 * n)); p32((u32)kind); p32((u32)n);
    for (int i = 0; i < n; i++) { out[i] = next_id++; p32(out[i]); }
    pthread_mutex_unlock(&gl_lk);
}
static void del(int kind, GLsizei n, const GLuint *ids) {
    if (n <= 0 || !ids) return;
    pthread_mutex_lock(&gl_lk);
    hdr(OP_DELETE, (u32)(8 + 4 * n)); p32((u32)kind); p32((u32)n); raw_lk(ids, (u32)(4 * n));
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glGenTextures(GLsizei n, GLuint *o) { gen(K_TEX, n, o); }
EXPORT void glGenBuffers(GLsizei n, GLuint *o) { gen(K_BUF, n, o); }
EXPORT void glGenFramebuffers(GLsizei n, GLuint *o) { gen(K_FBO, n, o); }
EXPORT void glGenRenderbuffers(GLsizei n, GLuint *o) { gen(K_RBO, n, o); }
EXPORT void glDeleteTextures(GLsizei n, const GLuint *o) { del(K_TEX, n, o); }
EXPORT void glDeleteBuffers(GLsizei n, const GLuint *o) { del(K_BUF, n, o); }
EXPORT void glDeleteFramebuffers(GLsizei n, const GLuint *o) { del(K_FBO, n, o); }
EXPORT void glDeleteRenderbuffers(GLsizei n, const GLuint *o) { del(K_RBO, n, o); }

EXPORT GLuint glCreateShader(GLenum t) {
    pthread_mutex_lock(&gl_lk);
    GLuint id = next_id++;
    hdr(OP_CREATE_SHADER, 8); p32(id); p32(t);
    pthread_mutex_unlock(&gl_lk);
    return id;
}
EXPORT GLuint glCreateProgram(void) {
    pthread_mutex_lock(&gl_lk);
    GLuint id = next_id++;
    hdr(OP_CREATE_PROGRAM, 4); p32(id);
    pthread_mutex_unlock(&gl_lk);
    return id;
}
EXPORT void glDeleteShader(GLuint s) { pthread_mutex_lock(&gl_lk); hdr(OP_DELETE_SHADER, 4); p32(s); pthread_mutex_unlock(&gl_lk); }
EXPORT void glDeleteProgram(GLuint s) { pthread_mutex_lock(&gl_lk); hdr(OP_DELETE_PROGRAM, 4); p32(s); pthread_mutex_unlock(&gl_lk); }

EXPORT void glShaderSource(GLuint sh, GLsizei count, const GLchar *const *str, const GLint *len) {
    pthread_mutex_lock(&gl_lk);
    u32 tot = 0;
    for (int i = 0; i < count; i++) tot += (len && len[i] >= 0) ? (u32)len[i] : (u32)strlen(str[i]);
    char *flat = (char *)malloc(tot + 1);
    u32 off = 0;
    hdr(OP_SHADER_SOURCE, 8 + tot); p32(sh); p32(tot);
    for (int i = 0; i < count; i++) {
        u32 l = (len && len[i] >= 0) ? (u32)len[i] : (u32)strlen(str[i]);
        raw_lk(str[i], l);
        if (flat) { memcpy(flat + off, str[i], l); off += l; }
    }
    pthread_mutex_unlock(&gl_lk);
    if (flat) { flat[tot] = 0; parse_shader_uniforms(sh, flat, tot); free(flat); }
}
EXPORT void glBufferData(GLenum tg, GLsizeiptr size, const void *data, GLenum usage) {
    pthread_mutex_lock(&gl_lk);
    i64 sz64 = (i64)size;
    u32 dsz = (data && size > 0) ? (u32)size : 0;
    hdr(OP_BUFFER_DATA, 20 + dsz); p32(tg); p64((u64)sz64); p32(usage); p32(data != NULL ? 1 : 0);
    if (dsz) raw_lk(data, dsz);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glBufferSubData(GLenum tg, GLintptr off, GLsizeiptr size, const void *data) {
    if (!data || size <= 0) return;
    pthread_mutex_lock(&gl_lk);
    hdr(OP_BUFFER_SUBDATA, 20 + (u32)size); p32(tg); p64((u64)(i64)off); p64((u64)(i64)size); raw_lk(data, (u32)size);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glTexImage2D(GLenum tg, GLint lv, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum f, GLenum t, const void *px) {
    pthread_mutex_lock(&gl_lk);
    if (cnt_tx < 1) { cnt_tx++; }
    u32 n = px ? dlen(w, h, f, t) : 0;
    hdr(OP_TEX_IMAGE, 40 + n);
    p32(tg); p32((u32)lv); p32((u32)ifmt); p32((u32)w); p32((u32)h); p32(1); p32((u32)border); p32(f); p32(t); p32(n);
    if (n) raw_lk(px, n);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glTexSubImage2D(GLenum tg, GLint lv, GLint xo, GLint yo, GLsizei w, GLsizei h, GLenum f, GLenum t, const void *px) {
    if (!px || w <= 0 || h <= 0) return;
    pthread_mutex_lock(&gl_lk);
    u32 n = dlen(w, h, f, t);
    hdr(OP_TEX_SUBIMAGE, 48 + n);
    p32(tg); p32((u32)lv); p32((u32)xo); p32((u32)yo); p32(0); p32((u32)w); p32((u32)h); p32(1); p32(f); p32(t); p32(0); p32(n);
    raw_lk(px, n);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glCompressedTexImage2D(GLenum tg, GLint lv, GLenum ifmt, GLsizei w, GLsizei h, GLint b, GLsizei sz, const void *px) {
    (void)tg;(void)lv;(void)b;(void)px;
    if (cnt_comp++ < 10) fprintf(stderr, "liben1gl: WARN CompressedTexImage2D %dx%d ifmt=0x%x sz=%d\n", w, h, ifmt, sz);
}
EXPORT void glCopyTexSubImage2D(GLenum tg, GLint lv, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
    (void)tg;(void)lv;(void)xo;(void)yo;(void)x;(void)y;(void)w;(void)h;
    if (cnt_copy++ < 5) fprintf(stderr, "liben1gl: WARN CopyTexSubImage2D %dx%d\n", w, h);
}

static void uni(int kind, GLint loc, GLsizei count, GLboolean tr, const void *v, int per) {
    if (count <= 0 || !v) return;
    pthread_mutex_lock(&gl_lk);
    u32 n = (u32)(4 * per * count);
    hdr(OP_UNIFORMV, 20 + n); p32((u32)kind); p32((u32)loc); p32((u32)count); p32((u32)tr); p32(n); raw_lk(v, n);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glUniform1fv(GLint l, GLsizei c, const GLfloat *v) { uni(1, l, c, 0, v, 1); }
EXPORT void glUniform2fv(GLint l, GLsizei c, const GLfloat *v) { uni(2, l, c, 0, v, 2); }
EXPORT void glUniform3fv(GLint l, GLsizei c, const GLfloat *v) { uni(3, l, c, 0, v, 3); }
EXPORT void glUniform4fv(GLint l, GLsizei c, const GLfloat *v) { uni(4, l, c, 0, v, 4); }
EXPORT void glUniform1iv(GLint l, GLsizei c, const GLint *v) { uni(101, l, c, 0, v, 1); }
EXPORT void glUniform2iv(GLint l, GLsizei c, const GLint *v) { uni(102, l, c, 0, v, 2); }
EXPORT void glUniform3iv(GLint l, GLsizei c, const GLint *v) { uni(103, l, c, 0, v, 3); }
EXPORT void glUniform4iv(GLint l, GLsizei c, const GLint *v) { uni(104, l, c, 0, v, 4); }
EXPORT void glUniformMatrix2fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uni(202, l, c, t, v, 4); }
EXPORT void glUniformMatrix3fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uni(203, l, c, t, v, 9); }
EXPORT void glUniformMatrix4fv(GLint l, GLsizei c, GLboolean t, const GLfloat *v) { uni(204, l, c, t, v, 16); }

/* Queries (synchronous) */
EXPORT void glGetIntegerv(GLenum pn, GLint *out) {
    if (!out) return;
    if (pn == 0x8CA6) { out[0] = (GLint)cur_fbo; return; }
    if (pn == 0x821D || pn == 0x87FE) { out[0] = 0; return; }
    pthread_mutex_lock(&gl_lk);
    hdr(OP_GET_INTEGERV, 4); p32(pn);
    GLint v[16] = {0};
    rd_lk(v, 64);
    pthread_mutex_unlock(&gl_lk);
    int n = (pn == 0x0BA2 || pn == 0x0C10 || pn == 0x0C22) ? 4 :
            (pn == 0x846E || pn == 0x846D || pn == 0x0D3A || pn == 0x0B70) ? 2 : 1;
    for (int i = 0; i < n; i++) out[i] = v[i];
}
EXPORT void glGetBooleanv(GLenum pn, GLboolean *out) {
    if (!out) return;
    if (pn == 0x0B71) { out[0] = (GLboolean)en_depth; return; }
    if (pn == 0x0BE2) { out[0] = (GLboolean)en_blend; return; }
    if (pn == 0x0C11) { out[0] = (GLboolean)en_scissor; return; }
    if (pn == 0x0B90) { out[0] = (GLboolean)en_stencil; return; }
    if (pn == 0x0B44) { out[0] = (GLboolean)en_cull; return; }
    out[0] = 0;
}
EXPORT void glGetFloatv(GLenum pn, GLfloat *out) {
    if (!out) return;
    if (pn == 0x0C22) { memcpy(out, clear_col, 16); return; }
    if (pn == 0x846E || pn == 0x846D) { out[0] = 1.0f; out[1] = 16.0f; return; }
    out[0] = 0.0f;
}
EXPORT GLboolean glIsEnabled(GLenum cap) {
    if (cap == 0x0B71) return (GLboolean)en_depth;
    if (cap == 0x0BE2) return (GLboolean)en_blend;
    if (cap == 0x0C11) return (GLboolean)en_scissor;
    if (cap == 0x0B90) return (GLboolean)en_stencil;
    if (cap == 0x0B44) return (GLboolean)en_cull;
    return 0;
}
EXPORT void glGetVertexAttribiv(GLuint idx, GLenum pn, GLint *out) { (void)idx;(void)pn; if (out) *out = 0; }
EXPORT void glGetActiveUniform(GLuint p, GLuint i, GLsizei buf, GLsizei *len, GLint *sz, GLenum *t, GLchar *nm) {
    if (p < MAX_SH_OBJ && pg_unis[p] && (int)i < pg_unis[p]->n) {
        const UniInfo *u = &pg_unis[p]->u[i];
        if (sz) *sz = u->size;
        if (t) *t = u->type;
        if (nm && buf > 0) {
            size_t l = strlen(u->name);
            if (l >= (size_t)buf) l = (size_t)buf - 1;
            memcpy(nm, u->name, l); nm[l] = 0;
            if (len) *len = (GLsizei)l;
        } else if (len) *len = 0;
        return;
    }
    if (len) *len = 0; if (sz) *sz = 0; if (t) *t = 0; if (nm && buf > 0) nm[0] = 0;
}
EXPORT void glGetShaderiv(GLuint s, GLenum pn, GLint *o) {
    if (!o) return;
    /* Also check all shader/program compile/link logs! */
    GLint r = 0;
    pthread_mutex_lock(&gl_lk); hdr(OP_GET_SHADERIV, 8); p32(s); p32(pn); r = (GLint)rd32_lk(); *o = r;
    if (pn == 0x8B81 && r == 0 && cnt_shfail++ < 10) {
        hdr(OP_GET_SHADER_LOG, 8); p32(s); p32(512);
        u32 ln = rd32_lk(); char lb[512] = {0}; u32 cr = ln > 511 ? 511 : ln; if (cr) rd_lk(lb, cr);
        elog("SHFAIL %u: %s\n", s, lb);
    }
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glGetProgramiv(GLuint s, GLenum pn, GLint *o) {
    if (!o) return;
    if (pn == 0x8B86 && s < MAX_SH_OBJ && pg_unis[s]) { *o = pg_unis[s]->n; return; }
    if (pn == 0x8B87) { *o = 64; return; }
    pthread_mutex_lock(&gl_lk); hdr(OP_GET_PROGRAMIV, 8); p32(s); p32(pn); *o = (GLint)rd32_lk(); pthread_mutex_unlock(&gl_lk);
    if (pn == 0x8B82 && *o == 0 && cnt_pgfail++ < 10) fprintf(stderr, "liben1gl: WARN program %u LINK FAILED\n", s);
}
static void getlog(u32 op, GLuint s, GLsizei max, GLsizei *len, GLchar *buf) {
    pthread_mutex_lock(&gl_lk);
    hdr(op, 8); p32(s); p32((u32)max);
    u32 n = rd32_lk();
    u8 tmp[4096];
    u32 r = n > sizeof(tmp) ? (u32)sizeof(tmp) : n;
    if (r) rd_lk(tmp, r);
    for (u32 left = n - r; left; ) { u8 junk[256]; u32 c = left > 256 ? 256 : left; rd_lk(junk, c); left -= c; }
    pthread_mutex_unlock(&gl_lk);
    u32 c = (max > 1 && r < (u32)(max - 1)) ? r : (u32)(max > 0 ? max - 1 : 0);
    if (max > 0 && buf) { memcpy(buf, tmp, c); buf[c] = 0; }
    if (len) *len = (GLsizei)c;
}
EXPORT void glGetShaderInfoLog(GLuint s, GLsizei m, GLsizei *l, GLchar *b) { getlog(OP_GET_SHADER_LOG, s, m, l, b); }
EXPORT void glGetProgramInfoLog(GLuint s, GLsizei m, GLsizei *l, GLchar *b) { getlog(OP_GET_PROGRAM_LOG, s, m, l, b); }
static GLint getloc(u32 op, GLuint p, const GLchar *n) {
    u32 l = n ? (u32)strlen(n) : 0;
    pthread_mutex_lock(&gl_lk);
    hdr(op, 8 + l); p32(p); p32(l); if (l) raw_lk(n, l);
    GLint r = (GLint)rd32_lk();
    pthread_mutex_unlock(&gl_lk);
    return r;
}
EXPORT GLint glGetAttribLocation(GLuint p, const GLchar *n) {
    return getloc(OP_GET_ATTRIB_LOC, p, n);
}
EXPORT GLint glGetUniformLocation(GLuint p, const GLchar *n) {
    return getloc(OP_GET_UNIFORM_LOC, p, n);
}
static int cnt_fbo_chk = 0;
EXPORT GLenum glCheckFramebufferStatus(GLenum t) {
    pthread_mutex_lock(&gl_lk); hdr(OP_CHECK_FB, 4); p32(t); GLenum r = rd32_lk(); pthread_mutex_unlock(&gl_lk);
    (void)cnt_fbo_chk;
    return r;
}
EXPORT void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *px) {
    if (!px || w <= 0 || h <= 0) return;
    pthread_mutex_lock(&gl_lk);
    hdr(OP_READ_PIXELS, 24); p32((u32)x); p32((u32)y); p32((u32)w); p32((u32)h); p32(f); p32(t);
    u32 n = rd32_lk();
    if (n) rd_lk(px, n);
    pthread_mutex_unlock(&gl_lk);
}
EXPORT void glFinish(void) { pthread_mutex_lock(&gl_lk); hdr(OP_FINISH, 0); rd32_lk(); pthread_mutex_unlock(&gl_lk); }
EXPORT void glFlush(void) { pthread_mutex_lock(&gl_lk); flush_lk(); pthread_mutex_unlock(&gl_lk); }
EXPORT GLenum glGetError(void) { return 0; }
EXPORT const u8 *glGetString(GLenum n) {
    switch (n) {
        case 0x1F00: return (const u8 *)"IDEmu-EN1";
        case 0x1F01: return (const u8 *)"IDEmu RTX Bridge";
        case 0x1F02: return (const u8 *)"OpenGL ES 2.0 IDEmu";
        case 0x8B8C: return (const u8 *)"OpenGL ES GLSL ES 1.00";
        case 0x1F03: return (const u8 *)"GL_OES_rgb8_rgba8 GL_OES_depth24";
    }
    return (const u8 *)"";
}

/* EGL */
typedef void *EGLDisplay, *EGLSurface, *EGLContext, *EGLConfig;
typedef int EGLint;
typedef unsigned int EGLBoolean;
EXPORT EGLDisplay eglGetDisplay(void *d) { (void)d; return (EGLDisplay)1; }
EXPORT EGLBoolean eglInitialize(EGLDisplay d, EGLint *maj, EGLint *min) {
    (void)d;
    pthread_mutex_lock(&gl_lk); io_init(); pthread_mutex_unlock(&gl_lk);
    if (maj) *maj = 1; if (min) *min = 4; return 1;
}
EXPORT EGLBoolean eglTerminate(EGLDisplay d) { (void)d; return 1; }
EXPORT EGLBoolean eglBindAPI(unsigned a) { (void)a; return 1; }
EXPORT EGLint eglGetError(void) { return 0x3000; }
EXPORT const char *eglQueryString(EGLDisplay d, EGLint n) {
    (void)d;
    switch (n) {
        case 0x3053: return "IDEmu";
        case 0x3054: return "1.4 IDEmu";
        case 0x308D: return "OpenGL_ES";
        case 0x3055: return "";
    }
    return "";
}
EXPORT EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *a, EGLConfig *c, EGLint sz, EGLint *num) {
    (void)d; (void)a; if (c && sz > 0) c[0] = (EGLConfig)1; if (num) *num = 1;
    return 1;
}
EXPORT EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint at, EGLint *v) {
    (void)d; (void)c; if (!v) return 1;
    switch (at) {
        case 0x3024: case 0x3023: case 0x3022: case 0x3021: *v = 8; break;
        case 0x3025: *v = 24; break; case 0x3026: *v = 8; break; case 0x3027: *v = 0x3038; break;
        case 0x302E: *v = 1; break; /* EGL_NATIVE_VISUAL_ID = TrueColor? let wal2d match default */
        case 0x3040: *v = 0x4; break; /* EGL_OPENGL_ES2_BIT */
        case 0x3033: *v = 0x4 | 0x1; break; /* WINDOW | PBUFFER */
        default: *v = 0;
    }
    return 1;
}
EXPORT EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext s, const EGLint *a) {
    (void)d; (void)c; (void)s; (void)a; static intptr_t n = 100;
    return (EGLContext)(n++);
}
EXPORT EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c) { (void)d; (void)c; return 1; }
EXPORT EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, void *win, const EGLint *a) {
    (void)d; (void)c; (void)win; (void)a;
    const char *ew = getenv("EN1_W"), *eh = getenv("EN1_H");
    int w = ew ? atoi(ew) : 800, h = eh ? atoi(eh) : 480;
    pthread_mutex_lock(&gl_lk);
    u32 id = ++egl_surf_count; cur_w = w; cur_h = h;
    hdr(OP_INIT_SURFACE, 12); p32(id); p32((u32)w); p32((u32)h); flush_lk();
    pthread_mutex_unlock(&gl_lk);
    fprintf(stderr, "liben1gl: eglCreateWindowSurface id=%u %dx%d\n", id, w, h);
    return (EGLSurface)(intptr_t)id;
}
EXPORT EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *a) {
    (void)d; (void)c; (void)a; return (EGLSurface)(intptr_t)(++egl_surf_count);
}
EXPORT EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s) { (void)d; (void)s; return 1; }
EXPORT EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface a, EGLSurface b, EGLContext c) {
    (void)d; (void)a; (void)b; (void)c; return 1;
}
EXPORT EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s) {
    (void)d;
    pthread_mutex_lock(&gl_lk);
    hdr(OP_SWAP, 4); p32((u32)(uintptr_t)s);
    rd32_lk();
    pthread_mutex_unlock(&gl_lk);
    cnt_swap++;
    if (cnt_swap == 1)
        elog("liben1gl: first frame swapped (%dx%d, draws=%u, shf=%u, pgf=%u)\n",
             cur_w, cur_h, cnt_draws, cnt_shfail, cnt_pgfail);
    return 1;
}
EXPORT EGLBoolean eglSwapInterval(EGLDisplay d, EGLint i) { (void)d; (void)i; return 1; }
EXPORT EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint at, EGLint *v) {
    (void)d; (void)s; if (v) *v = (at == 0x3057) ? cur_w : (at == 0x3056) ? cur_h : 0; return 1;
}
EXPORT EGLContext eglGetCurrentContext(void) { return (EGLContext)100; }
EXPORT EGLDisplay eglGetCurrentDisplay(void) { return (EGLDisplay)1; }
EXPORT EGLSurface eglGetCurrentSurface(EGLint w) { (void)w; return (EGLSurface)1; }
EXPORT void *eglGetProcAddress(const char *n) { return dlsym(RTLD_DEFAULT, n); }

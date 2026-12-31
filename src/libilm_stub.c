/* Minimal GENIVI ILM stub (libilmClient.so) for EntryNav1 on IDEmu glhost7.
 * Removes the need for LayerManagerService when rendering directly to host RTX 4060!
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

typedef uint32_t U;
typedef uint8_t u8;
#define EXPORT __attribute__((visibility("default")))

typedef struct {
    U id, w, h, vis, sx, sy, sw, sh, dx, dy, dw, dh;
    float opacity;
} item_t;

static item_t layers[32], surfs[64];
static int nlay = 0, nsurf = 0;
static U next_lay = 0x80000000u, next_surf = 1;
static int g_is_app = -1;
static U g_app_surf = 0;
static int g_app_vis = 0;

static int is_app_proc(void) {
    if (g_is_app < 0) {
        const char *role = getenv("EN1_ROLE");
        g_is_app = (role && !strcmp(role, "app")) ? 1 : 0;
    }
    return g_is_app;
}

static void ctl_send(const char *msg) {
    if (!is_app_proc()) return;
    const char *dev = getenv("EN1_ILM_CTL");
    if (!dev || !*dev) dev = "/dev/vport0p4";
    int fd = open(dev, O_WRONLY | O_NOCTTY);
    if (fd >= 0) {
        (void)!write(fd, msg, strlen(msg));
        close(fd);
    }
}

__attribute__((destructor))
static void ilm_dtor(void) {
    if (is_app_proc() && g_app_vis) {
        g_app_vis = 0;
        ctl_send("LAYER:HMI\n");
    }
}

static item_t *get_lay(U id) {
    for (int i = 0; i < nlay; i++) if (layers[i].id == id) return &layers[i];
    if (nlay < 32) { item_t *l = &layers[nlay++]; memset(l, 0, sizeof(*l)); l->id = id; l->vis = 1; l->opacity = 1.0f; l->w = 800; l->h = 480; return l; }
    return &layers[31];
}
static item_t *get_surf(U id) {
    for (int i = 0; i < nsurf; i++) if (surfs[i].id == id) return &surfs[i];
    if (nsurf < 64) { item_t *s = &surfs[nsurf++]; memset(s, 0, sizeof(*s)); s->id = id; s->vis = 1; s->opacity = 1.0f; s->w = 800; s->h = 480; return s; }
    return &surfs[63];
}

EXPORT int ilm_init(void) { return 0; }
EXPORT int ilm_destroy(void) { return 0; }
EXPORT int ilm_commitChanges(void) {
    if (is_app_proc() && g_app_surf) {
        item_t *s = get_surf(g_app_surf);
        int want = s->vis ? 1 : 0;
        if (want != g_app_vis) {
            g_app_vis = want;
            ctl_send(want ? "LAYER:APP\n" : "LAYER:HMI\n");
        }
    }
    return 0;
}
EXPORT int ilm_getScreenIDs(U *n, U **ids) { if (n) *n = 1; if (ids) { *ids = calloc(1, 4); (*ids)[0] = 0; } return 0; }
EXPORT int ilm_getScreenResolution(U id, U *w, U *h) { (void)id; if (w) *w = 800; if (h) *h = 480; return 0; }
EXPORT int ilm_getNumberOfHardwareLayers(U s, U *n) { (void)s; if (n) *n = 1; return 0; }
EXPORT int ilm_displaySetRenderOrder(U s, U *arr, U n) { (void)s;(void)arr;(void)n; return 0; }

EXPORT int ilm_layerCreate(U *id, U w, U h) { if (!id) return -1; if (*id == 0 || *id == 0xffffffffu) *id = next_lay++; item_t *l = get_lay(*id); l->w = w; l->h = h; return 0; }
EXPORT int ilm_layerRemove(U id) { (void)id; return 0; }
EXPORT int ilm_layerAddSurface(U l, U s) { (void)l;(void)s; return 0; }
EXPORT int ilm_layerRemoveSurface(U l, U s) { (void)l;(void)s; return 0; }
EXPORT int ilm_layerSetVisibility(U id, u8 v) { get_lay(id)->vis = v; return 0; }
EXPORT int ilm_layerGetVisibility(U id, u8 *v) { if (v) *v = (u8)get_lay(id)->vis; return 0; }
EXPORT int ilm_layerSetOpacity(U id, float o) { get_lay(id)->opacity = o; return 0; }
EXPORT int ilm_layerGetOpacity(U id, float *o) { if (o) *o = get_lay(id)->opacity; return 0; }
EXPORT int ilm_layerSetSourceRectangle(U id, U x, U y, U w, U h) { item_t *l=get_lay(id); l->sx=x; l->sy=y; l->sw=w; l->sh=h; return 0; }
EXPORT int ilm_layerSetDestinationRectangle(U id, U x, U y, U w, U h) { item_t *l=get_lay(id); l->dx=x; l->dy=y; l->dw=w; l->dh=h; return 0; }
EXPORT int ilm_layerSetDimension(U id, U *d) { if (d) { get_lay(id)->w=d[0]; get_lay(id)->h=d[1]; } return 0; }
EXPORT int ilm_layerGetDimension(U id, U *d) { if (d) { d[0]=get_lay(id)->w; d[1]=get_lay(id)->h; } return 0; }
EXPORT int ilm_layerSetPixelAspectRatio(U id, float a) { (void)id;(void)a; return 0; }
EXPORT int ilm_layerSetRenderOrder(U id, U *arr, U n) { (void)id;(void)arr;(void)n; return 0; }
EXPORT int ilm_layerGetCapabilities(U id, U *c) { (void)id; if (c) *c = 0; return 0; }
EXPORT int ilm_layerGetType(U id, U *t) { (void)id; if (t) *t = 0; return 0; }
EXPORT int ilm_layerTypeGetCapabilities(U t, U *c) { (void)t; if (c) *c = 0; return 0; }
EXPORT int ilm_layerAddNotification(U id, void *cb) { (void)id;(void)cb; return 0; }
EXPORT int ilm_layerRemoveNotification(U id) { (void)id; return 0; }
EXPORT int ilm_getLayerIDs(int *n, U **ids) { if (n) *n = nlay; if (ids) { *ids = calloc((size_t)(nlay+1), 4); for (int i=0;i<nlay;i++) (*ids)[i]=layers[i].id; } return 0; }
EXPORT int ilm_getLayerIDsOnScreen(U s, int *n, U **ids) { (void)s; return ilm_getLayerIDs(n, ids); }
EXPORT int ilm_getPropertiesOfLayer(U id, void *p) { (void)id; if (p) memset(p, 0, 128); return 0; }

EXPORT int ilm_surfaceCreate(U nw, U w, U h, U fmt, U *id) { (void)nw;(void)fmt; U sid = (id && *id && *id != 0xffffffffu) ? *id : next_surf++; if (id) *id = sid; item_t *s = get_surf(sid); s->w=w; s->h=h; if (is_app_proc()) g_app_surf = sid; return 0; }
EXPORT int ilm_surfaceInitialize(U *id) { if (id && (*id==0 || *id==0xffffffffu)) *id = next_surf++; return 0; }
EXPORT int ilm_surfaceRemove(U id) { if (is_app_proc() && id == g_app_surf) { g_app_surf = 0; if (g_app_vis) { g_app_vis = 0; ctl_send("LAYER:HMI\n"); } } return 0; }
EXPORT int ilm_surfaceSetVisibility(U id, u8 v) { get_surf(id)->vis = v; return 0; }
EXPORT int ilm_surfaceGetVisibility(U id, u8 *v) { if (v) *v = (u8)get_surf(id)->vis; return 0; }
EXPORT int ilm_surfaceSetOpacity(U id, float o) { get_surf(id)->opacity = o; return 0; }
EXPORT int ilm_surfaceGetOpacity(U id, float *o) { if (o) *o = get_surf(id)->opacity; return 0; }
EXPORT int ilm_surfaceSetSourceRectangle(U id, U x, U y, U w, U h) { item_t *s=get_surf(id); s->sx=x; s->sy=y; s->sw=w; s->sh=h; return 0; }
EXPORT int ilm_surfaceSetDestinationRectangle(U id, U x, U y, U w, U h) { item_t *s=get_surf(id); s->dx=x; s->dy=y; s->dw=w; s->dh=h; return 0; }
EXPORT int ilm_surfaceGetDimension(U id, U *d) { if (d) { d[0]=get_surf(id)->w; d[1]=get_surf(id)->h; } return 0; }
EXPORT int ilm_surfaceGetPixelformat(U id, U *f) { (void)id; if (f) *f = 2; return 0; }
EXPORT int ilm_surfaceAddNotification(U id, void *cb) { (void)id;(void)cb; return 0; }
EXPORT int ilm_surfaceRemoveNotification(U id) { (void)id; return 0; }
EXPORT int ilm_getSurfaceIDsOnLayer(U l, int *n, U **ids) { (void)l; if (n) *n = 0; if (ids) *ids = calloc(1, 4); return 0; }
EXPORT int ilm_getPropertiesOfSurface(U id, void *p) { if (p) { memset(p, 0, 128); item_t *s = get_surf(id); ((U*)p)[6] = s->w; ((U*)p)[7] = s->h; } return 0; }

EXPORT int ilm_layergroupCreate(U *id) { if (id) *id = 1; return 0; }
EXPORT int ilm_layergroupRemove(U id) { (void)id; return 0; }
EXPORT int ilm_layergroupAddLayer(U g, U l) { (void)g;(void)l; return 0; }
EXPORT int ilm_layergroupRemoveLayer(U g, U l) { (void)g;(void)l; return 0; }
EXPORT int ilm_layergroupSetOpacity(U g, float o) { (void)g;(void)o; return 0; }
EXPORT int ilm_layergroupSetVisibility(U g, u8 v) { (void)g;(void)v; return 0; }
EXPORT int ilm_surfacegroupCreate(U *id) { if (id) *id = 1; return 0; }
EXPORT int ilm_surfacegroupRemove(U id) { (void)id; return 0; }
EXPORT int ilm_surfacegroupAddSurface(U g, U s) { (void)g;(void)s; return 0; }
EXPORT int ilm_surfacegroupRemoveSurface(U g, U s) { (void)g;(void)s; return 0; }
EXPORT int ilm_surfacegroupSetOpacity(U g, float o) { (void)g;(void)o; return 0; }
EXPORT int ilm_surfacegroupSetVisibility(U g, u8 v) { (void)g;(void)v; return 0; }
EXPORT int ilm_setSynchronizedSurfaces(U *arr, U n) { (void)arr;(void)n; return 0; }
EXPORT int ilm_removeSynchronizedSurfaces(U *arr, U n) { (void)arr;(void)n; return 0; }
EXPORT int ilm_takeScreenshot(U s, const char *f) { (void)s;(void)f; return 0; }
EXPORT int ilm_takeLayerScreenshot(const char *f, U l) { (void)f;(void)l; return 0; }
EXPORT int ilm_takeSurfaceScreenshot(const char *f, U s) { (void)f;(void)s; return 0; }

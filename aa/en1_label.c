/* Tiny LD_PRELOAD hook for HU_ENTRYNAV HmiMain3D.
 * Intercepts fribidi_get_bidi_types(FriBidiChar *str, FriBidiStrIndex len, ...)
 * and replaces the exact 12-char UTF-32 label "BMW Services" with "Android Auto"
 * (same length, zero heap alloc, zero binary patching of HmiMain3D or text.db!).
 *
 * EN1_LABEL_LOG=<file> logs the first labels, to find new ones. Off by default: iDrive's texts can be
 * names, numbers and addresses.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void (*real_get_bidi_types)(const uint32_t *str, int len, uint32_t *btypes) = NULL;
static int g_logged = 0;

static FILE *open_log(void) {
    const char *path = getenv("EN1_LABEL_LOG");
    return (path && *path) ? fopen(path, "a") : NULL;
}

static int eq_ascii(const uint32_t *s, int len, const char *lit) {
    if (len < 0) return 0;
    int ll = (int)strlen(lit);
    if (len != ll) return 0;
    for (int i = 0; i < ll; i++) {
        if (s[i] != (uint32_t)(unsigned char)lit[i]) return 0;
    }
    return 1;
}

void fribidi_get_bidi_types(const uint32_t *str, int len, uint32_t *btypes) {
    if (!real_get_bidi_types) {
        real_get_bidi_types = dlsym(RTLD_NEXT, "fribidi_get_bidi_types");
    }
    if (str && len > 0) {
        if (g_logged < 20) {
            char tmp[64];
            int n = len < 60 ? len : 60;
            for (int i = 0; i < n; i++) tmp[i] = (str[i] >= 32 && str[i] < 127) ? (char)str[i] : '?';
            tmp[n] = 0;
            FILE *f = open_log();
            if (f) { fprintf(f, "[lbl] len=%d '%s'\n", len, tmp); fclose(f); }
            g_logged++;
        }
        if (eq_ascii(str, len, "BMW Services")) {
            uint32_t *mut = (uint32_t *)(uintptr_t)str;
            const char *rep = "Android Auto";
            for (int i = 0; i < 12; i++) mut[i] = (uint32_t)(unsigned char)rep[i];
            FILE *f = open_log();
            if (f) { fprintf(f, "[lbl] REPLACED 'BMW Services' -> 'Android Auto'!\n"); fclose(f); }
        }
    }
    if (real_get_bidi_types) real_get_bidi_types(str, len, btypes);
}

// Optional shaping for non-ASCII text. Fixed Linux Pango/Cairo APIs, no
// host font names, paths, pointers or handles supplied by the guest.
#define _GNU_SOURCE
#include "internal.h"
#include <dlfcn.h>
#include <string.h>

struct rect { int x, y, width, height; };
struct metrics { int32_t x, y, width, height, advance; };
enum { A8 = 2, SCALE = 1024, MAX_BYTES = 4096, MAX_MASK = 2 << 20 };

#define TEXT_SYMBOLS(X) \
    X(int, g_utf8_validate, const char *, long, const char **) \
    X(void, g_object_unref, void *) \
    X(void *, pango_cairo_create_layout, void *) \
    X(void, pango_cairo_show_layout, void *, void *) \
    X(void *, pango_font_description_new, void) \
    X(void, pango_font_description_free, void *) \
    X(void, pango_font_description_set_weight, void *, int) \
    X(void, pango_font_description_set_absolute_size, void *, double) \
    X(void, pango_font_description_set_family, void *, const char *) \
    X(void, pango_layout_set_text, void *, const char *, int) \
    X(void, pango_layout_set_font_description, void *, const void *) \
    X(void, pango_layout_set_single_paragraph_mode, void *, int) \
    X(void, pango_layout_get_pixel_extents, void *, struct rect *, struct rect *) \
    X(int, pango_layout_get_baseline, void *) \
    X(void *, cairo_image_surface_create, int, int, int) \
    X(unsigned char *, cairo_image_surface_get_data, void *) \
    X(int, cairo_image_surface_get_stride, void *) \
    X(void, cairo_surface_flush, void *) \
    X(void, cairo_surface_destroy, void *) \
    X(void *, cairo_create, void *) \
    X(void, cairo_destroy, void *) \
    X(void, cairo_move_to, void *, double, double) \
    X(int, cairo_status, void *)

#define DECLARE(ret,name,...) ret (*name)(__VA_ARGS__);
static struct { TEXT_SYMBOLS(DECLARE) bool ready; } api;
#undef DECLARE

static void open_text(void) {
    void *lib = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
#define LOAD(ret,name,...) if (!(api.name = dlsym(lib, #name))) { dlclose(lib); return; }
    TEXT_SYMBOLS(LOAD)
#undef LOAD
    api.ready = true;
}

// Recreate the layout on draw. Never trust a previous size supplied in
// guest memory. Validate the entire destination before writing one byte.
static int render(void *layout, struct rect ink, struct bx_process *p,
                  uint64_t dst, uint64_t capacity) {
    size_t bytes = (size_t)ink.width * ink.height;
    if (capacity < bytes || !bx_access(p, dst, bytes, BX_W)) return 0;
    void *surface = api.cairo_image_surface_create(A8, ink.width, ink.height);
    void *c = api.cairo_create(surface);
    api.cairo_move_to(c, -(double)ink.x, -(double)ink.y);
    api.pango_cairo_show_layout(c, layout);
    api.cairo_surface_flush(surface);
    const unsigned char *data = api.cairo_image_surface_get_data(surface);
    int stride = api.cairo_image_surface_get_stride(surface);
    int ok = data && stride >= ink.width && !api.cairo_status(c);
    if (ok) for (int i = 0; i < ink.height; ++i)
        memcpy(p->ram + dst + (size_t)i * ink.width, data + (size_t)i * stride, ink.width);
    api.cairo_destroy(c);
    api.cairo_surface_destroy(surface);
    return ok;
}

int bx_text_call(struct bx_process *p, uint64_t *out) {
    const uint64_t *a = p->cpu.x;
    uint64_t src = a[0], n = a[1], size64 = a[2], bold = a[3], info = a[4], dst = a[5], cap = a[6];
    *out = 0;
    if (!n || n > MAX_BYTES || !size64 || size64 > 512*64 || bold > 1 ||
        !bx_access(p, src, n, BX_R) || !bx_access(p, info, sizeof(struct metrics), BX_W) ||
        (!dst && cap) || (dst && !cap)) return -1;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_text);
    if (!api.ready) return -1;
    char text[MAX_BYTES + 1];
    memcpy(text, p->ram + src, n);
    text[n] = 0;
    if (!api.g_utf8_validate(text, n, NULL)) return -1;
    void *probe = api.cairo_image_surface_create(A8, 1, 1);
    void *cr = api.cairo_create(probe);
    void *layout = api.cairo_status(cr) ? NULL : api.pango_cairo_create_layout(cr);
    api.cairo_destroy(cr);
    api.cairo_surface_destroy(probe);
    if (!layout) return -1;
    void *desc = api.pango_font_description_new();
    api.pango_font_description_set_family(desc, "DejaVu Sans, Noto Sans CJK SC, sans-serif");
    api.pango_font_description_set_weight(desc, bold ? 700 : 400);
    api.pango_font_description_set_absolute_size(desc, size64 * (SCALE / 64.0));
    api.pango_layout_set_font_description(layout, desc);
    api.pango_font_description_free(desc);
    api.pango_layout_set_single_paragraph_mode(layout, 1);
    api.pango_layout_set_text(layout, text, n);
    struct rect ink, logical;
    api.pango_layout_get_pixel_extents(layout, &ink, &logical);
    int baseline = api.pango_layout_get_baseline(layout) / SCALE;
    if (ink.width >= 0 && ink.width <= 16384 && ink.height >= 0 && ink.height <= 2048 &&
        ink.width * ink.height <= MAX_MASK && logical.width >= 0 && logical.width <= 16384 &&
        ink.y >= -8192 && ink.y <= 8192 &&
        (!dst || !ink.width || !ink.height || render(layout, ink, p, dst, cap))) {
        struct metrics result = {ink.x, ink.y-baseline, ink.width, ink.height, logical.width};
        memcpy(p->ram + info, &result, sizeof result);
        *out = 1;
    }
    api.g_object_unref(layout);
    return -1;
}

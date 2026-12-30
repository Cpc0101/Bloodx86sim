// A single, process-local CPU plane. No global IOSurface handles or GPU.
#include "surface.h"

Ref const kIOSurfaceWidth = BX_STRING("IOSurfaceWidth");
Ref const kIOSurfaceHeight = BX_STRING("IOSurfaceHeight");
Ref const kIOSurfaceBytesPerElement = BX_STRING("IOSurfaceBytesPerElement");
Ref const kIOSurfaceBytesPerRow = BX_STRING("IOSurfaceBytesPerRow");
Ref const kIOSurfacePixelFormat = BX_STRING("IOSurfacePixelFormat");
Ref const kIOSurfaceAllocSize = BX_STRING("IOSurfaceAllocSize");

struct surface {
    struct base base;
    uint32_t id, format;
    size_t w, h, bytes, stride, size;
    atomic_uint seed;
    atomic_int locks;
    void *data;
};

static void destroy(Ref obj) { free(((const struct surface *)obj)->data); }
Type IOSurfaceGetTypeID(void) {
    static atomic_bool guard;
    static Type tid;
    static const struct runtime_class cls = {.name = "IOSurface", .finalize = destroy};
    lock(&guard);
    if (!tid) tid = _CFRuntimeRegisterClass(&cls);
    Type value = tid;
    unlock(&guard);
    return value;
}

static size_t parameter(Ref dict, Ref key, size_t fallback) {
    Ref number;
    long result;
    if (!CFDictionaryGetValueIfPresent(dict, key, &number)) return fallback;
    if (!CFNumberGetValue(number, 10, &result) || result < 0) return SIZE_MAX;
    return result;
}

void *IOSurfaceCreate(Ref properties) {
    if (CFGetTypeID(properties) != CFDictionaryGetTypeID()) return NULL;
    size_t w = parameter(properties, kIOSurfaceWidth, 0);
    size_t h = parameter(properties, kIOSurfaceHeight, 0);
    size_t b = parameter(properties, kIOSurfaceBytesPerElement, 4);
    size_t format = parameter(properties, kIOSurfacePixelFormat, 0);
    if (!w || !h || !b || w > 16384 || h > 16384 || b > 16 || format > UINT32_MAX) return NULL;
    size_t stride = parameter(properties, kIOSurfaceBytesPerRow, (w * b + 63) & ~(size_t)63);
    if (stride < w * b || stride > 1024 * 1024) return NULL;
    size_t size = parameter(properties, kIOSurfaceAllocSize, stride * h);
    if (size < stride * h || size > 128 * 1024 * 1024) return NULL;
    struct surface *s = _CFRuntimeCreateInstance(NULL, IOSurfaceGetTypeID(),
                                                   sizeof *s - sizeof s->base, NULL);
    if (!s) return NULL;
    static atomic_uint serial = 1;
    s->data = calloc(1, size);
    if (!s->data) { CFRelease(s); return NULL; }
    s->id = atomic_fetch_add(&serial, 1);
    s->format = format;
    s->w = w;
    s->h = h;
    s->bytes = b;
    s->stride = stride;
    s->size = size;
    atomic_init(&s->seed, 0);
    atomic_init(&s->locks, 0);
    return s;
}

#define GET(type, name, field) type IOSurfaceGet##name(Ref s) { return s ? ((const struct surface *)s)->field : 0; }
GET(uint32_t, ID, id)
GET(uint32_t, Seed, seed)
GET(uint32_t, PixelFormat, format)
GET(size_t, Width, w)
GET(size_t, Height, h)
GET(size_t, BytesPerRow, stride)
GET(size_t, BytesPerElement, bytes)
GET(size_t, AllocSize, size)
GET(void *, BaseAddress, data)

int IOSurfaceLock(void *obj, uint32_t options, uint32_t *seed) {
    struct surface *s = obj;
    if (!s || CFGetTypeID(s) != IOSurfaceGetTypeID()) return 4;
    for (;;) {
        int old = atomic_load(&s->locks);
        bool reading = options & 1;
        if (reading ? old >= 0 && old < INT32_MAX : old == 0) {
            if (atomic_compare_exchange_weak(&s->locks, &old, reading ? old + 1 : -1)) break;
        } else if (options & 2) return 49;
        else sched_yield();
    }
    if (seed) *seed = atomic_load(&s->seed);
    return 0;
}
int IOSurfaceUnlock(void *obj, uint32_t options, uint32_t *seed) {
    struct surface *s = obj;
    if (!s || CFGetTypeID(s) != IOSurfaceGetTypeID()) return 4;
    uint32_t current;
    if (options & 1) {
        int old = atomic_load(&s->locks);
        current = atomic_load(&s->seed);
        do { if (old <= 0) return 4; } while (!atomic_compare_exchange_weak(&s->locks, &old, old - 1));
    } else {
        int old = -1;
        if (!atomic_compare_exchange_strong(&s->locks, &old, -2)) return 4;
        current = atomic_fetch_add(&s->seed, 1) + 1;
        atomic_store(&s->locks, 0);
    }
    if (seed) *seed = current;
    return 0;
}

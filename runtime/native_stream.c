// Fixed Linux LP64 ABIs. Libraries own all codec internals and never get
// a state, allocator, callback, path or symbol name from guest memory.
#include "codec_stream.h"
#include <dlfcn.h>
#include <stdlib.h>

struct raw_deflate {
    const uint8_t *next_in;
    unsigned avail_in;
    unsigned long total_in;
    uint8_t *next_out;
    unsigned avail_out;
    unsigned long total_out;
    void *msg, *internal, *alloc, *release, *opaque;
    int data_type;
    unsigned long adler, reserved;
};
struct xz {
    const uint8_t *next_in;
    size_t avail_in;
    uint64_t total_in;
    uint8_t *next_out;
    size_t avail_out;
    uint64_t total_out;
    void *allocator, *internal, *reserved_ptr[4];
    uint64_t reserved_int[4];
    int reserved_enum[2];
};
_Static_assert(sizeof(struct raw_deflate) == 112 && sizeof(struct xz) == 136, "LP64 codec ABI");
struct bx_native_codec {
    unsigned kind;
    bool encode;
    void *library, *brotli;
    union {
        struct raw_deflate z;
        struct xz x;
    };
    int (*code)(void *, int);
    int (*end_z)(void *);
    void (*end)(void *);
    int (*finished)(void *);
    int (*write)(void *, int, size_t *, const uint8_t **, size_t *, uint8_t **, size_t *);
    int (*read)(void *, size_t *, const uint8_t **, size_t *, uint8_t **, size_t *);
};

void bx_native_codec_close(struct bx_native_codec *c) {
    if (!c) return;
    if (c->kind == BX_DEFLATE && c->end_z) c->end_z(&c->z);
    if (c->kind == BX_LZMA && c->end) c->end(&c->x);
    if (c->brotli && c->end) c->end(c->brotli);
    if (c->library) dlclose(c->library);
    free(c);
}

static bool open_z(struct bx_native_codec *c) {
    void *h = c->library;
    c->code = dlsym(h, c->encode ? "deflate" : "inflate");
    c->end_z = dlsym(h, c->encode ? "deflateEnd" : "inflateEnd");
    if (!c->code || !c->end_z) return false;
    if (c->encode) {
        int (*init)(void *, int, int, int, int, int, const char *, int) = dlsym(h, "deflateInit2_");
        return init && init(&c->z, 6, 8, -15, 8, 0, "1", sizeof c->z) == 0;
    }
    int (*init)(void *, int, const char *, int) = dlsym(h, "inflateInit2_");
    return init && init(&c->z, -15, "1", sizeof c->z) == 0;
}

static bool open_xz(struct bx_native_codec *c) {
    void *h = c->library;
    c->code = dlsym(h, "lzma_code");
    c->end = dlsym(h, "lzma_end");
    if (!c->code || !c->end) return false;
    if (c->encode) {
        int (*init)(void *, uint32_t, int) = dlsym(h, "lzma_easy_encoder");
        return init && init(&c->x, 2, 0) == 0;
    }
    int (*init)(void *, uint64_t, uint32_t) = dlsym(h, "lzma_stream_decoder");
    return init && init(&c->x, 64u << 20, 0) == 0;
}

static bool open_brotli(struct bx_native_codec *c) {
    void *h = c->library;
    void *(*create)(void *, void *, void *) =
        dlsym(h, c->encode ? "BrotliEncoderCreateInstance" : "BrotliDecoderCreateInstance");
    c->end = dlsym(h, c->encode ? "BrotliEncoderDestroyInstance" : "BrotliDecoderDestroyInstance");
    if (!create || !c->end || !(c->brotli = create(NULL, NULL, NULL))) return false;
    if (c->encode) {
        int (*set)(void *, int, unsigned) = dlsym(h, "BrotliEncoderSetParameter");
        c->write = dlsym(h, "BrotliEncoderCompressStream");
        c->finished = dlsym(h, "BrotliEncoderIsFinished");
        return set && c->write && c->finished && set(c->brotli, 1, 2) && set(c->brotli, 2, 22);
    }
    c->read = dlsym(h, "BrotliDecoderDecompressStream");
    return c->read != NULL;
}

struct bx_native_codec *bx_native_codec_open(unsigned kind, bool encode) {
    const char *lib;
    switch (kind) {
    case BX_DEFLATE: lib = "libz.so.1"; break;
    case BX_LZMA: lib = "liblzma.so.5"; break;
    case BX_BROTLI: lib = encode ? "libbrotlienc.so.1" : "libbrotlidec.so.1"; break;
    default: return NULL;
    }
    struct bx_native_codec *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->kind = kind;
    c->encode = encode;
    c->library = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!c->library || !(kind == BX_DEFLATE ? open_z(c) : kind == BX_LZMA ? open_xz(c) : open_brotli(c))) {
        bx_native_codec_close(c);
        return NULL;
    }
    return c;
}

static int z_step(struct bx_native_codec *c, struct bx_io *io, bool final) {
    struct raw_deflate *z = &c->z;
    z->next_in = io->src;
    z->avail_in = io->input;
    z->next_out = io->dst;
    z->avail_out = io->room;
    int rc = c->code(z, final ? 4 : 0);
    io->input = z->avail_in;
    io->room = z->avail_out;
    z->next_in = NULL;
    z->next_out = NULL;
    if (rc == 1) {
        if (!c->encode) io->input = 0;
        return 1;
    }
    return (rc && rc != -5) || (final && io->room && !io->input) ? -1 : 0;
}

static int xz_step(struct bx_native_codec *c, struct bx_io *io, bool final) {
    struct xz *s = &c->x;
    s->next_in = io->src;
    s->avail_in = io->input;
    s->next_out = io->dst;
    s->avail_out = io->room;
    int rc = c->code(s, final ? 3 : 0);
    io->input = s->avail_in;
    io->room = s->avail_out;
    s->next_in = NULL;
    s->next_out = NULL;
    if (rc == 1) return 1;
    return rc || (final && !c->encode && io->room && !io->input) ? -1 : 0;
}

int bx_native_codec_process(struct bx_native_codec *c, struct bx_io *io, bool final) {
    if (c->kind == BX_DEFLATE) return z_step(c, io, final);
    if (c->kind == BX_LZMA) return xz_step(c, io, final);
    if (c->encode) {
        if (!c->write(c->brotli, final ? 2 : 0, &io->input, &io->src, &io->room, &io->dst, NULL))
            return -1;
        return c->finished(c->brotli) ? 1 : 0;
    }
    int rc = c->read(c->brotli, &io->input, &io->src, &io->room, &io->dst, NULL);
    if (rc == 1) return 1;
    return !rc || (rc == 2 && final) ? -1 : 0;
}

// Darwin's buffer decoder can return a prefix when the destination fills.
size_t bx_deflate_guest(bool encode, uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    struct bx_native_codec *c = bx_native_codec_open(BX_DEFLATE, encode);
    if (!c) return 0;
    struct bx_io io = {.dst = dst, .room = cap, .src = src, .input = n};
    int rc = z_step(c, &io, true);
    bx_native_codec_close(c);
    return rc == 1 || (!rc && !encode && !io.room) ? cap - io.room : 0;
}

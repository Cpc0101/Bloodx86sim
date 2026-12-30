#define _GNU_SOURCE
#include "loader.h"
#include "codec_stream.h"
#include "entropy.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

// Fixed host interface to zlib's buffer-only functions. The guest never
// supplies an ELF path, dlsym name, allocator, z_stream or function pointer.
struct bx_zlib {
    void *handle;
    uint64_t version;
    unsigned long (*bound)(unsigned long);
    unsigned long (*crc)(unsigned long, const uint8_t *, unsigned);
    unsigned long (*adler)(unsigned long, const uint8_t *, unsigned);
    int (*compress)(uint8_t *, unsigned long *, const uint8_t *, unsigned long, int);
    int (*uncompress)(uint8_t *, unsigned long *, const uint8_t *, unsigned long);
};

struct bx_image *bx_zlib_open(struct bx_process *p, bool no_load) {
    struct bx_loader *l = p->loader;
    if (l->z) return &l->zlib;
    if (no_load) return NULL;
    struct bx_zlib *z = calloc(1, sizeof *z);
    if (!z) return NULL;
    z->handle = dlopen("libz.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!z->handle) { free(z); return NULL; }
    const char *(*version)(void) = dlsym(z->handle, "zlibVersion");
    z->bound = dlsym(z->handle, "compressBound");
    z->crc = dlsym(z->handle, "crc32");
    z->adler = dlsym(z->handle, "adler32");
    z->compress = dlsym(z->handle, "compress2");
    z->uncompress = dlsym(z->handle, "uncompress");
    const char *v = version ? version() : NULL;
    if (!v || strlen(v) >= 128 || !z->bound || !z->crc || !z->adler || !z->compress || !z->uncompress) {
        dlclose(z->handle);
        free(z);
        return NULL;
    }
    // Keep this address valid even when a later dependency of dlopen()
    // fails and its temporary image/string pool is rolled back.
    z->version = p->gateway + BX_DARWIN_PAGE + 512;
    memcpy(p->ram + z->version, v, strlen(v) + 1);
    l->z = z;
    return &l->zlib;
}

void bx_zlib_close(struct bx_loader *l) {
    if (l->z) {
        dlclose(l->z->handle);
        free(l->z);
        l->z = NULL;
    }
}

int bx_zlib_call(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_zlib *z = p->loader->z;
    if (!z) return 132;
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]), b = bx_strip(x[1]), c = bx_strip(x[2]);
    switch (nr) {
    case BX_zlibVersion: *out = z->version; break;
    case BX_compressBound: *out = z->bound(x[0]); break;
    case BX_crc32: case BX_adler32: {
        unsigned n = x[2];
        if (b && !bx_access(p, b, n ? n : 1, BX_R)) return 139;
        const uint8_t *src = b ? p->ram + b : NULL;
        *out = nr == BX_crc32 ? z->crc(x[0], src, n) : z->adler(x[0], src, n);
        break;
    }
    case BX_compress: case BX_compress2: case BX_uncompress: {
        unsigned long cap;
        if (!bx_access(p, b, 8, BX_R | BX_W)) return 139;
        memcpy(&cap, p->ram + b, 8);
        if (cap > BX_HEAP || x[3] > BX_HEAP ||
            !bx_access(p, a, cap ? cap : 1, BX_W) || !bx_access(p, c, x[3] ? x[3] : 1, BX_R)) return 139;
        if (a < c + x[3] && c < a + cap) { *out = (uint32_t)-2; break; }
        int rc = nr == BX_uncompress ? z->uncompress(p->ram + a, &cap, p->ram + c, x[3]) :
            z->compress(p->ram + a, &cap, p->ram + c, x[3], nr == BX_compress ? -1 : (int)x[4]);
        memcpy(p->ram + b, &cap, 8);
        *out = (uint32_t)rc;
        break;
    }
    default: return 132;
    }
    return -1;
}

int bx_codec_call(struct bx_process *p, enum call nr, uint64_t *out) {
    if (!p->loader->has_compression) return 132;
    *out = 0;
    if (nr >= BX_compression_stream_init) return bx_codec_stream_call(p, nr, out);
    if (nr == BX_compression_encode_scratch_buffer_size || nr == BX_compression_decode_scratch_buffer_size) {
        // Report our actual workspace size for clients that preallocate.
        // Host workspaces remain private even when the guest offers one.
        if ((unsigned)p->cpu.x[0] == BX_LZFSE) *out = bx_fse_workspace(nr == BX_compression_encode_scratch_buffer_size);
        return -1;
    }
    uint64_t *x = p->cpu.x, dst = bx_strip(x[0]), src = bx_strip(x[2]), cap = x[1], n = x[3];
    if (!cap || cap > BX_HEAP || n > BX_HEAP) return -1;
    if (!bx_access(p, dst, cap, BX_W) || (n && !bx_access(p, src, n, BX_R))) return 139;
    if (n && dst < src + n && src < dst + cap) return -1;
    const uint8_t *input = n ? p->ram + src : (const uint8_t *)"";
    bool encode = nr == BX_compression_encode_buffer;
    unsigned kind = x[5];
    if (!encode && kind == BX_LZ4_RAW) {
        size_t written;
        if (bx_raw_lz4(p->ram + dst, 0, cap, input, n, &written, true)) *out = written;
    } else if (!encode && (kind == BX_LZ4 || kind == BX_LZFSE))
        *out = bx_unpack(kind, p->ram + dst, cap, input, n, true);
    else if (kind == BX_DEFLATE)
        *out = bx_deflate_guest(encode, p->ram + dst, cap, input, n);
    else *out = bx_codec(kind, encode, p->ram + dst, cap, input, n);
    return -1;
}

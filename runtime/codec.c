#include "codec.h"
#include "entropy.h"
#include <dlfcn.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

// These helpers operate on checked disjoint buffers. No stream state,
// allocator or scratch pointer is shared with the guest.
static uint32_t read32(const uint8_t *p) {
    uint32_t n;
    memcpy(&n, p, 4);
    return n;
}
static void write32(uint8_t *p, uint32_t n) { memcpy(p, &n, 4); }

// LZVN has separate literal and match opcodes. Emit long-distance matches
// and extend them with the previous-distance form. One candidate per hash
// keeps the search bounded even on highly repetitive input.
static size_t run(uint8_t *dst, size_t room, const uint8_t *literal, size_t length) {
    size_t used = 0;
    while (length) {
        size_t n = length > 271 ? 271 : length;
        size_t bytes = 1 + (n >= 16) + (literal ? n : 0);
        if (bytes > room - used) return 0;
        dst[used++] = (literal ? 0xe0 : 0xf0) | (n < 16 ? n : 0);
        if (n >= 16) dst[used++] = n - 16;
        if (literal) {
            memcpy(dst + used, literal, n);
            used += n;
            literal += n;
        }
        length -= n;
    }
    return used;
}

static size_t lzvn_pack(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (cap < 8) return 0;
    cap -= 8;
    uint32_t table[4096] = {0};
    size_t start = 0, i = 0, used = 0;
    while (i + 4 <= n) {
        uint32_t slot = (read32(src + i) * 2654435761u) >> 20;
        uint32_t prev = table[slot];
        table[slot] = i + 1;
        size_t d = i + 1 - prev;
        if (!prev || d > UINT16_MAX || memcmp(src + i, src + i - d, 4)) { ++i; continue; }
        if (i > start) {
            size_t bytes = run(dst + used, cap - used, src + start, i - start);
            if (!bytes) return 0;
            used += bytes;
        }
        if (cap - used < 3) return 0;
        size_t length = 4;
        while (i + length < n && src[i + length] == src[i + length - d]) ++length;
        unsigned first = length > 10 ? 10 : length;
        dst[used++] = 7 | ((first - 3) << 3);
        dst[used++] = d;
        dst[used++] = d >> 8;
        if (length > first) {
            size_t bytes = run(dst + used, cap - used, NULL, length - first);
            if (!bytes) return 0;
            used += bytes;
        }
        i += length;
        start = i;
    }
    if (start < n) {
        size_t bytes = run(dst + used, cap - used, src + start, n - start);
        if (!bytes) return 0;
        used += bytes;
    }
    memset(dst + used, 0, 8);
    dst[used] = 6;
    return used + 8;
}

static size_t lzvn_unpack(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    size_t i = 0, out = 0, distance = 0;
    while (i < n) {
        unsigned op = src[i++], literals = 0, match = 0;
        if (op == 6) return n - i == 7 ? out : 0;
        if (op == 14 || op == 22) continue;
        if (op >= 0xe0) {
            unsigned length = op & 15;
            if (!length) {
                if (i == n) return 0;
                length = 16 + src[i++];
            }
            if (op >= 0xf0) match = length;
            else literals = length;
        } else if ((op & 0xe0) == 0xa0) {
            if (n - i < 2) return 0;
            unsigned word = src[i] | src[i + 1] << 8;
            i += 2;
            literals = (op >> 3) & 3;
            match = ((op & 7) << 2) + (word & 3) + 3;
            distance = word >> 2;
        } else {
            if ((op >> 4) == 7 || (op >> 4) == 13) return 0;
            literals = op >> 6;
            match = ((op >> 3) & 7) + 3;
            if ((op & 7) == 7) {
                if (n - i < 2) return 0;
                distance = src[i] | src[i + 1] << 8;
                i += 2;
            } else if ((op & 7) == 6) {
                if (op < 0x40) return 0;
            } else {
                if (i == n) return 0;
                distance = ((op & 7) << 8) | src[i++];
            }
        }
        if (literals > n - i || literals + match > cap - out) return 0;
        memcpy(dst + out, src + i, literals);
        out += literals;
        i += literals;
        if (match && (!distance || distance > out)) return 0;
        // LZ matches are allowed to reference bytes just emitted.
        for (unsigned j = 0; j < match; ++j, ++out) dst[out] = dst[out - distance];
    }
    return 0;
}

// Select a stored, LZVN or entropy-coded block by its complete encoded
// length, including the variable header and reserving the final marker.
static size_t pack_blocks(bool lz4, uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (cap < 4) return 0;
    size_t used = 0;
    cap -= 4;
    while (n) {
        // With a minimum match of four, a 32 KiB window fits both the
        // 10,000-triple and 40,000-literal limits even for noisy input.
        size_t window = lz4 ? 65536 : 32768;
        size_t len = n < window ? n : window, bytes = 0;
        if (cap - used < 8) return 0;
        uint8_t *block = dst + used;
        write32(block + 4, len);
        if (cap - used > 12)
            bytes = bx_codec(lz4 ? BX_LZ4_RAW : BX_LZVN, true, block + 12, cap - used - 12, src, len);
        size_t best = cap - used;
        if (bytes && best >= bytes + 12) best = bytes + 11;
        if (best >= len + 8) best = len + 7;
        size_t entropy = lz4 ? 0 : bx_fse_pack(block, best, src, len);
        if (entropy) used += entropy;
        else if (bytes && bytes + 4 < len) {
            memcpy(block, lz4 ? "bv41" : "bvxn", 4);
            write32(block + 8, bytes);
            used += 12 + bytes;
        } else {
            if (len > cap - used - 8) return 0;
            memcpy(block, lz4 ? "bv4-" : "bvx-", 4);
            memcpy(block + 8, src, len);
            used += 8 + len;
        }
        n -= len;
        src += len;
    }
    memcpy(dst + used, lz4 ? "bv4$" : "bvx$", 4);
    return used + 4;
}

static size_t deflate_buffer(bool encode, bool wrapper, uint8_t *dst, size_t cap,
                             const uint8_t *src, size_t n) {
    void *h = dlopen("libdeflate.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h) return 0;
    size_t bytes = 0;
    if (encode) {
        void *(*create)(int) = dlsym(h, "libdeflate_alloc_compressor");
        void (*destroy)(void *) = dlsym(h, "libdeflate_free_compressor");
        size_t (*pack)(void *, const void *, size_t, void *, size_t) = dlsym(h, "libdeflate_deflate_compress");
        void *ctx = create && destroy && pack ? create(6) : NULL;
        if (ctx) {
            bytes = pack(ctx, src, n, dst, cap);
            destroy(ctx);
        }
    } else {
        void *(*create)(void) = dlsym(h, "libdeflate_alloc_decompressor");
        void (*destroy)(void *) = dlsym(h, "libdeflate_free_decompressor");
        int (*unpack)(void *, const void *, size_t, void *, size_t, size_t *, size_t *) =
            dlsym(h, wrapper ? "libdeflate_zlib_decompress_ex" : "libdeflate_deflate_decompress_ex");
        void *ctx = create && destroy && unpack ? create() : NULL;
        if (ctx) {
            size_t consumed = 0;
            if (unpack(ctx, src, n, dst, cap, &consumed, &bytes) || consumed != n) bytes = 0;
            destroy(ctx);
        }
    }
    dlclose(h);
    return bytes;
}

// decmpfs stores a full zlib stream (including Adler-32), unlike
// compression_encode_buffer(COMPRESSION_ZLIB), which emits raw DEFLATE.
bool bx_zstream(uint8_t *dst, size_t size, const uint8_t *src, size_t n) {
    return size && deflate_buffer(false, true, dst, size, src, n) == size;
}

size_t bx_codec(unsigned kind, bool encode, uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (!cap || cap > INT_MAX || n > INT_MAX) return 0;
    switch (kind) {
    case BX_LZVN: return encode ? lzvn_pack(dst, cap, src, n) : lzvn_unpack(dst, cap, src, n);
    case BX_LZ4: case BX_LZFSE:
        return encode ? pack_blocks(kind == BX_LZ4, dst, cap, src, n)
                      : bx_unpack(kind, dst, cap, src, n, false);
    case BX_DEFLATE: return deflate_buffer(encode, false, dst, cap, src, n);
    case BX_LZ4_RAW: {
        if (!encode) {
            size_t made;
            return bx_raw_lz4(dst, 0, cap, src, n, &made, false) ? made : 0;
        }
        void *h = dlopen("liblz4.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return 0;
        int (*fn)(const char *, char *, int, int) =
            dlsym(h, "LZ4_compress_default");
        int rc = fn ? fn((const char *)src, (char *)dst, n, cap) : 0;
        dlclose(h);
        return rc > 0 ? (size_t)rc : 0;
    }
    case BX_LZMA: {
        void *h = dlopen("liblzma.so.5", RTLD_NOW | RTLD_LOCAL);
        if (!h) return 0;
        size_t used = 0, read = 0;
        uint64_t limit = 64 << 20;
        if (encode) {
            int (*fn)(uint32_t, int, const void *, const uint8_t *, size_t, uint8_t *, size_t *, size_t) =
                dlsym(h, "lzma_easy_buffer_encode");
            if (!fn || fn(6, 0, NULL, src, n, dst, &used, cap)) used = 0;
        } else {
            int (*fn)(uint64_t *, uint32_t, const void *, const uint8_t *, size_t *, size_t,
                      uint8_t *, size_t *, size_t) = dlsym(h, "lzma_stream_buffer_decode");
            if (!fn || fn(&limit, 0, NULL, src, &read, n, dst, &used, cap) || read != n) used = 0;
        }
        dlclose(h);
        return used;
    }
    case BX_BROTLI: {
        void *h = dlopen(encode ? "libbrotlienc.so.1" : "libbrotlidec.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!h) return 0;
        size_t used = cap;
        if (encode) {
            int (*fn)(int, int, int, size_t, const uint8_t *, size_t *, uint8_t *) = dlsym(h, "BrotliEncoderCompress");
            if (!fn || !fn(2, 22, 0, n, src, &used, dst)) used = 0;
        } else {
            int (*fn)(size_t, const uint8_t *, size_t *, uint8_t *) = dlsym(h, "BrotliDecoderDecompress");
            if (!fn || fn(n, src, &used, dst) != 1) used = 0;
        }
        dlclose(h);
        return used;
    }
    default: return 0;
    }
}

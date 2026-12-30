// Shared parser for Apple's bv4 and bvx framed buffer and stream APIs.
// A stream requests precisely the next header boundary or block end. This
// keeps trailing input with the caller even when the terminator is split.
#include "codec.h"
#include "entropy.h"
#include <stdlib.h>
#include <string.h>

static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

size_t bx_block_need(unsigned kind, const uint8_t *p, size_t n, size_t *raw) {
    *raw = 0;
    if (n < 4) return 4;
    bool lz4 = kind == BX_LZ4;
    if (memcmp(p, lz4 ? "bv4" : "bvx", 3)) return 0;
    unsigned tag = p[3];
    if (tag == '$') return 4;
    if (tag != '-' && (lz4 ? tag != '1' : tag != 'n' && tag != '1' && tag != '2')) return 0;
    if (n < 8) return 8;
    size_t size = get32(p + 4);
    if (!size || size > BX_BLOCK_LIMIT) return 0;
    uint64_t needed = 8;
    if (tag == '-') needed += size;
    else if (lz4 || tag == 'n') {
        if (n < 12) return 12;
        size_t bytes = get32(p + 8);
        if (!bytes || (!lz4 && bytes < 8)) return 0;
        needed = 12 + bytes;
    } else if (tag == '1') {
        if (n < 28) return 28;
        uint64_t payload = (uint64_t)get32(p + 20) + get32(p + 24);
        if (payload != get32(p + 8)) return 0;
        needed = 772 + payload;
    } else {
        if (n < 32) return 32;
        unsigned header = get32(p + 24);
        if (header < 32 || header > 752) return 0;
        needed = header + ((get32(p + 10) >> 4) & 0xfffff) + ((get32(p + 21)) & 0xfffff);
    }
    if (needed > BX_BLOCK_LIMIT + 12) return 0;
    *raw = size;
    return needed;
}

static bool length(const uint8_t *s, size_t n, size_t *pos, size_t *value) {
    if (*value < 15) return true;
    unsigned v;
    do {
        if (*pos >= n) return false;
        v = s[(*pos)++];
        *value += v;
    } while (v == 255);
    return true;
}

// Apple's block format permits a final empty sequence and matches into
// a previous block, unlike a standalone LZ4_decompress_safe invocation.
bool bx_raw_lz4(uint8_t *dst, size_t prior, size_t limit, const uint8_t *s, size_t n,
                size_t *made, bool partial) {
    size_t i = 0;
    *made = 0;
    while (i < n) {
        unsigned token = s[i++];
        size_t plain = token >> 4, repeat = token & 15;
        if (!length(s, n, &i, &plain) || plain > n - i) return false;
        if (plain > limit - *made) {
            if (!partial) return false;
            memcpy(dst + prior + *made, s + i, limit - *made);
            *made = limit;
            return true;
        }
        memcpy(dst + prior + *made, s + i, plain);
        *made += plain;
        i += plain;
        if (i == n) return true;
        if (n - i < 2) return false;
        size_t dist = s[i] | s[i + 1] << 8;
        i += 2;
        if (!dist || dist > prior + *made || !length(s, n, &i, &repeat)) return false;
        repeat += 4;
        bool clipped = repeat > limit - *made;
        if (clipped && !partial) return false;
        if (clipped) repeat = limit - *made;
        uint8_t *start = dst + prior + *made;
        size_t written = repeat < dist ? repeat : dist;
        memcpy(start, start - dist, written);
        while (written < repeat) {
            size_t copy = repeat - written < written ? repeat - written : written;
            memcpy(start + written, start, copy);
            written += copy;
        }
        *made += repeat;
        if (clipped) return true;
    }
    return false;
}

// Call only after bx_block_need returned n and the allocation fits
// prior + raw. On failure, made counts complete sequences already copied.
bool bx_block_decode(unsigned kind, uint8_t *dst, size_t prior, size_t raw,
                     const uint8_t *src, size_t n, size_t *made) {
    *made = 0;
    if (src[3] == '-') memcpy(dst + prior, src + 8, raw);
    else if (kind == BX_LZ4)
        return bx_raw_lz4(dst, prior, raw, src + 12, n - 12, made, false) && *made == raw;
    else if (src[3] == 'n') {
        if (bx_codec(BX_LZVN, false, dst + prior, raw, src + 12, n - 12) != raw) return false;
    } else if (bx_fse_unpack(dst, prior, raw, src, n) != n) return false;
    *made = raw;
    return true;
}

size_t bx_unpack(unsigned kind, uint8_t *dst, size_t cap, const uint8_t *src, size_t n, bool partial) {
    size_t pos = 0;
    while (n >= 4) {
        size_t raw, made;
        size_t block = bx_block_need(kind, src, n, &raw);
        if (!block || block > n || (!raw && block != 4)) return 0;
        if (!raw) return n == 4 ? pos : 0;
        if (raw > cap - pos) {
            if (!partial) return 0;
            size_t prior = pos < BX_HISTORY ? pos : BX_HISTORY;
            uint8_t *tmp = malloc(prior + raw);
            if (!tmp) return 0;
            memcpy(tmp, dst + pos - prior, prior);
            bool ok = bx_block_decode(kind, tmp, prior, raw, src, block, &made);
            if (ok) memcpy(dst + pos, tmp + prior, cap - pos);
            free(tmp);
            return ok ? cap : 0;
        }
        if (!bx_block_decode(kind, dst, pos, raw, src, block, &made)) return 0;
        src += block;
        n -= block;
        pos += made;
    }
    return 0;
}

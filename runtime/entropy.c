// LZFSE entropy-coded blocks. The on-disk field layout and length codes
// follow Apple's LZFSE format (see LZFSE-LICENSE). Decode with bit indices
// relative to each payload, never by reading before its start.
#include "entropy.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { L = 0, M = 20, D = 40, LIT = 104, SYMBOLS = 360,
       MAX_TRIPLES = 10000, MAX_LITERALS = 40000, V1 = 772 };
struct header {
    unsigned literals, triples, literal_bytes, match_bytes, literal_skip, match_skip;
    unsigned states[7]; // L, M, D, four interleaved literal lanes
    uint16_t freq[SYMBOLS];
};

static uint32_t load32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t load64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// Frequency words are written forwards, least-significant bit first.
// A unary prefix selects one of five ranges.
static bool frequencies(const uint8_t *data, unsigned n, uint16_t *freq) {
    unsigned at = 0, bits = 0, word = 0;
    for (unsigned i = 0; i < SYMBOLS; ++i) {
        while (bits < 14 && at < n) {
            word |= (unsigned)data[at++] << bits;
            bits += 8;
        }
        unsigned width, value;
        if (!(word & 1)) { width = 2; value = (word >> 1) & 1; }
        else if (!(word & 2)) { width = 3; value = 2 + ((word >> 2) & 1); }
        else if (!(word & 4)) { width = 5; value = 4 + ((word >> 3) & 3); }
        else if (!(word & 8)) { width = 8; value = 8 + ((word >> 4) & 15); }
        else { width = 14; value = 24 + ((word >> 4) & 1023); }
        if (bits < width) return false;
        bits -= width;
        word >>= width;
        freq[i] = value;
    }
    return at == n && bits < 8;
}

static unsigned parse(struct header *h, const uint8_t *s, size_t n) {
    unsigned len;
    if (n < 32) return 0;
    if (s[3] == '1') {
        if (n < V1) return 0;
        h->literals = load32(s + 12);
        h->triples = load32(s + 16);
        h->literal_bytes = load32(s + 20);
        h->match_bytes = load32(s + 24);
        if ((uint64_t)h->literal_bytes + h->match_bytes != load32(s + 8)) return 0;
        h->literal_skip = 0u - load32(s + 28);
        h->match_skip = 0u - load32(s + 40);
        for (unsigned i = 0; i < 7; ++i) {
            const uint8_t *p = s + (i < 3 ? 44 : 26) + 2 * i;
            h->states[i] = p[0] | p[1] << 8;
        }
        memcpy(h->freq, s + 50, sizeof h->freq);
        len = V1;
    } else {
        uint64_t a = load64(s + 8), b = load64(s + 16), c = load64(s + 24);
        h->literals = a & 0xfffff;
        h->literal_bytes = (a >> 20) & 0xfffff;
        h->triples = (a >> 40) & 0xfffff;
        h->match_bytes = (b >> 40) & 0xfffff;
        h->literal_skip = 7 - ((a >> 60) & 7);
        h->match_skip = 7 - ((b >> 60) & 7);
        for (unsigned i = 0; i < 3; ++i) h->states[i] = (c >> (32 + 10 * i)) & 1023;
        for (unsigned i = 0; i < 4; ++i) h->states[3 + i] = (b >> (10 * i)) & 1023;
        len = (uint32_t)c;
        if (len < 32 || len > 32 + 2 * SYMBOLS || len > n ||
            !frequencies(s + 32, len - 32, h->freq)) return 0;
    }
    if (h->literals > MAX_LITERALS || (h->literals & 3) ||
        !h->triples || h->triples > MAX_TRIPLES || h->literal_skip > 7 || h->match_skip > 7 ||
        (uint64_t)h->literal_bytes + h->match_bytes > n - len ||
        h->literal_bytes > MAX_LITERALS * 10 / 8 + 8 ||
        h->match_bytes > MAX_TRIPLES * 8 + 8 || h->match_bytes < 8 ||
        (!h->literal_bytes && h->literal_skip)) return 0;
    return len;
}

// Each symbol occupies a contiguous frequency-sized interval of states.
// Renormalize its ordinal into [N,2N), appending bits from the stream.
struct step { uint16_t next; uint8_t bits, symbol; };

static bool table(struct step *steps, unsigned states, const uint16_t *freq, unsigned count) {
    unsigned filled = 0;
    for (unsigned symbol = 0; symbol < count; ++symbol) {
        unsigned f = freq[symbol];
        if (f > states - filled) return false;
        for (unsigned v = f; v < 2 * f; ++v) {
            unsigned shift = __builtin_clz(v) - __builtin_clz(states);
            steps[filled++] = (struct step){(v << shift) - states, shift, symbol};
        }
    }
    return filled == states;
}

struct bits { const uint8_t *p; unsigned left; bool failed; };

// A transition takes at most 10 bits. A distance takes at most 15 more.
// Never assume that a trailing word is mapped or aligned.
static unsigned pull(struct bits *b, unsigned count) {
    if (!count) return 0;
    if (b->left < count) { b->failed = true; return 0; }
    b->left -= count;
    unsigned pos = b->left & 7;
    const uint8_t *p = b->p + (b->left >> 3);
    unsigned v = p[0];
    if (pos + count > 8) v |= p[1] << 8;
    if (pos + count > 16) v |= p[2] << 16;
    return (v >> pos) & ((1u << count) - 1);
}

static unsigned symbol(struct bits *b, unsigned *state, const struct step *steps) {
    struct step e = steps[*state];
    *state = e.next + pull(b, e.bits);
    return e.symbol;
}

static unsigned extra(unsigned type, unsigned code) {
    if (type == D) return code >> 2;
    if (code < 16) return 0;
    static const uint8_t lengths[][4] = {{2,3,5,8}, {3,5,8,11}};
    return lengths[type == M][code - 16];
}

static unsigned base(unsigned type, unsigned code) {
    if (type == D) return ((4u + (code & 3)) << (code >> 2)) - 4;
    if (code < 16) return code;
    static const uint16_t lengths[][4] = {{16,20,28,60}, {16,24,56,312}};
    return lengths[type == M][code - 16];
}

static unsigned value(struct bits *b, unsigned *state, const struct step *steps, unsigned type) {
    unsigned code = symbol(b, state, steps);
    return base(type, code) + pull(b, extra(type, code));
}

struct decoder {
    struct step l[64], m[64], d[256], literal[1024];
    uint8_t bytes[MAX_LITERALS];
};

static bool decode(struct decoder *ctx, struct header *h, const uint8_t *data, uint8_t *dst,
                   size_t pos, size_t end) {
    if (!table(ctx->l, 64, h->freq + L, 20) || !table(ctx->m, 64, h->freq + M, 20) ||
        !table(ctx->d, 256, h->freq + D, 64) ||
        (h->literals && !table(ctx->literal, 1024, h->freq + LIT, 256))) return false;
    unsigned *state = h->states;
    if (state[0] >= 64 || state[1] >= 64 || state[2] >= 256) return false;
    for (unsigned i = 3; i < 7; ++i) if (state[i] >= 1024) return false;
    struct bits a = {data, h->literal_bytes * 8 - h->literal_skip, false};
    for (unsigned i = 0; i < h->literals; ++i)
        ctx->bytes[i] = symbol(&a, state + 3 + (i & 3), ctx->literal);
    if (a.failed || a.left) return false;
    struct bits b = {data + h->literal_bytes, h->match_bytes * 8 - h->match_skip, false};
    unsigned at = 0, distance = 0;
    for (unsigned i = 0; i < h->triples; ++i) {
        unsigned len = value(&b, state, ctx->l, L);
        unsigned repeat = value(&b, state + 1, ctx->m, M);
        unsigned dist = value(&b, state + 2, ctx->d, D);
        if (dist) distance = dist;
        if (b.failed || len > h->literals - at || len + repeat > end - pos ||
            !distance || distance > pos + len) return false;
        memcpy(dst + pos, ctx->bytes + at, len);
        at += len;
        pos += len;
        unsigned copied = repeat < distance ? repeat : distance;
        memcpy(dst + pos, dst + pos - distance, copied);
        while (copied < repeat) {
            unsigned n = repeat - copied < copied ? repeat - copied : copied;
            memcpy(dst + pos + copied, dst + pos, n);
            copied += n;
        }
        pos += repeat;
    }
    // The literal lanes are padded to four and the match bitstream
    // starts with an eight-byte guard for word-at-a-time decoders.
    return pos == end && h->literals - at < 4 && b.left == 64;
}

size_t bx_fse_unpack(uint8_t *dst, size_t previous, size_t size, const uint8_t *src, size_t n) {
    struct header h;
    unsigned offset = parse(&h, src, n);
    if (!offset || size > MAX_LITERALS + 2359u * h.triples) return 0;
    struct decoder *ctx = malloc(sizeof *ctx);
    if (!ctx) return 0;
    bool ok = decode(ctx, &h, src + offset, dst, previous, previous + size);
    free(ctx);
    return ok ? offset + h.literal_bytes + h.match_bytes : 0;
}

// Encode a bounded 32 KiB input window. Trial encoding stays in scratch
// until it beats the existing LZVN or stored representation.
struct triple { uint16_t length, match, distance; };
struct encoder {
    uint16_t seen[8192], freq[SYMBOLS], offset[SYMBOLS];
    unsigned literals, triples, distance;
    struct triple matches[MAX_TRIPLES];
    uint8_t literal[32768], payload[32768];
};

static unsigned code(unsigned type, unsigned x) {
    if (type == D) {
        unsigned log = 29u - __builtin_clz(x + 4);
        return 4 * log + (((x + 4) >> log) & 3);
    }
    if (x < 16) return x;
    return x >= base(type, 19) ? 19 : x >= base(type, 18) ? 18 : x >= base(type, 17) ? 17 : 16;
}

static bool record(struct encoder *c, const uint8_t *begin, unsigned len, unsigned match, unsigned dist) {
    if (c->triples >= MAX_TRIPLES || len > sizeof c->literal - c->literals) return false;
    if (c->distance == dist) dist = 0;
    else c->distance = dist;
    c->matches[c->triples++] = (struct triple){len, match, dist};
    ++c->freq[L + code(L, len)];
    ++c->freq[M + code(M, match)];
    ++c->freq[D + code(D, dist)];
    memcpy(c->literal + c->literals, begin, len);
    c->literals += len;
    return true;
}

static bool tokenize(struct encoder *c, const uint8_t *src, unsigned n) {
    memset(c->seen, 0, sizeof c->seen);
    memset(c->freq, 0, sizeof c->freq);
    c->literals = c->triples = c->distance = 0;
    unsigned at = 0, start = 0;
    while (at < n) {
        unsigned length = 0, distance = 1;
        if (at + 4 <= n) {
            uint32_t word = load32(src + at);
            unsigned slot = (word * 2654435761u) >> 19;
            unsigned prior = c->seen[slot];
            c->seen[slot] = at + 1;
            if (prior && load32(src + prior - 1) == word) {
                distance = at + 1 - prior;
                length = 4;
                while (at + length < n && length < 2359 &&
                       src[at + length] == src[at + length - distance]) ++length;
            }
        }
        if (!length) {
            ++at;
            if (at - start < 315 && at < n) continue;
        }
        if (!record(c, src + start, at - start, length, distance)) return false;
        at += length;
        start = at;
    }
    while (c->literals & 3) c->literal[c->literals++] = 0;
    for (unsigned i = 0; i < c->literals; ++i) ++c->freq[LIT + c->literal[i]];
    return true;
}

// Reserve one state for each observed symbol. Rounding the cumulative
// distribution ensures that the final interval ends at exactly N.
static void normalize(struct encoder *c, unsigned type, unsigned count, unsigned states) {
    uint16_t *freq = c->freq + type;
    unsigned active = 0, total = 0, offset = 0;
    for (unsigned i = 0; i < count; ++i) {
        active += freq[i] != 0;
        total += freq[i];
    }
    unsigned remainder = total / 2;
    for (unsigned i = 0; i < count; ++i) {
        if (!freq[i]) continue;
        remainder += freq[i] * (states - active);
        freq[i] = 1 + remainder / total;
        remainder %= total;
        c->offset[type + i] = offset;
        offset += freq[i];
    }
}

struct writer {
    uint8_t *out;
    unsigned pos, limit, bits, word;
    bool full;
};

static void push(struct writer *w, unsigned x, unsigned width) {
    w->word |= (x & ((1u << width) - 1)) << w->bits;
    w->bits += width;
    while (w->bits >= 8) {
        if (w->pos >= w->limit) w->full = true;
        else w->out[w->pos++] = w->word;
        w->bits -= 8;
        w->word >>= 8;
    }
}

static unsigned align_bits(struct writer *w) {
    unsigned pad = (8 - w->bits) & 7;
    push(w, 0, pad);
    return pad;
}

static void emit_freq(struct writer *w, unsigned f) {
    if (f < 2) push(w, f << 1, 2);
    else if (f < 4) push(w, 1 | (f - 2) << 2, 3);
    else if (f < 8) push(w, 3 | (f - 4) << 3, 5);
    else if (f < 24) push(w, 7 | (f - 8) << 4, 8);
    else push(w, 15 | (f - 24) << 4, 14);
}

static void emit(struct encoder *c, struct writer *w, unsigned *state, unsigned type, unsigned value) {
    unsigned sym = value, N = 1024;
    if (type != LIT) {
        N = type == D ? 256 : 64;
        sym = code(type, value);
        push(w, value - base(type, sym), extra(type, sym));
    }
    unsigned f = c->freq[type + sym], x = *state + N;
    unsigned shift = __builtin_clz(f) - __builtin_clz(N);
    if ((x >> shift) < f) --shift;
    push(w, x, shift);
    *state = c->offset[type + sym] + (x >> shift) - f;
}

static size_t encode(struct encoder *c, unsigned n, unsigned cap) {
    normalize(c, L, 20, 64);
    normalize(c, M, 20, 64);
    normalize(c, D, 64, 256);
    normalize(c, LIT, 256, 1024);
    struct writer w = {.out = c->payload, .pos = 32, .limit = cap};
    for (unsigned i = 0; i < SYMBOLS; ++i) emit_freq(&w, c->freq[i]);
    align_bits(&w);
    unsigned header = w.pos, states[7] = {0};
    for (unsigned i = c->literals; i-- > 0 && !w.full;)
        emit(c, &w, states + 3 + (i & 3), LIT, c->literal[i]);
    unsigned literal_skip = align_bits(&w), literal_bytes = w.pos - header;
    if (w.full || cap - w.pos < 8) return 0;
    unsigned start = w.pos;
    memset(c->payload + w.pos, 0, 8);
    w.pos += 8;
    for (unsigned i = c->triples; i-- > 0 && !w.full;) {
        const struct triple *t = c->matches + i;
        emit(c, &w, states + 2, D, t->distance);
        emit(c, &w, states + 1, M, t->match);
        emit(c, &w, states, L, t->length);
    }
    unsigned match_skip = align_bits(&w);
    if (w.full) return 0;
    uint64_t fields[3] = {
        c->literals | (uint64_t)literal_bytes << 20 | (uint64_t)c->triples << 40 |
        (uint64_t)(7 - literal_skip) << 60,
        (uint64_t)(w.pos - start) << 40 | (uint64_t)(7 - match_skip) << 60, header
    };
    for (unsigned i = 0; i < 4; ++i) fields[1] |= (uint64_t)states[3 + i] << (10 * i);
    for (unsigned i = 0; i < 3; ++i) fields[2] |= (uint64_t)states[i] << (32 + 10 * i);
    memcpy(c->payload, "bvx2", 4);
    memcpy(c->payload + 4, &n, 4);
    memcpy(c->payload + 8, fields, sizeof fields);
    return w.pos;
}

size_t bx_fse_workspace(bool encode) {
    return encode ? sizeof(struct encoder) : sizeof(struct decoder);
}

size_t bx_fse_pack(uint8_t *dst, size_t cap, const uint8_t *src, size_t n) {
    if (n < 4096 || n > 32768 || cap < 130) return 0;
    struct encoder *c = malloc(sizeof *c);
    if (!c) return 0;
    if (cap > sizeof c->payload) cap = sizeof c->payload;
    size_t used = tokenize(c, src, n) ? encode(c, n, cap) : 0;
    if (used) memcpy(dst, c->payload, used);
    free(c);
    return used;
}

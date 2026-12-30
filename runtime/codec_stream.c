// Darwin compression_stream. The guest owns five 64-bit fields. State is a
// per-task generation number, never an address of a host allocation.
#include "internal.h"
#include "codec_stream.h"
#include <stdlib.h>
#include <string.h>

struct stream_args { uint64_t dst, room, src, input, token; };
struct buffer { uint8_t *p; size_t cap, used; };
struct bx_stream {
    struct bx_stream *next;
    struct bx_native_codec *native;
    uint64_t token, owner;
    struct buffer compressed, plain;
    size_t sent;
    unsigned kind;
    bool encode, ended, failed;
};

static bool reserve(struct bx_task *task, struct buffer *b, size_t need) {
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap * 2 : 256;
    if (cap < need) cap = need;
    if (cap > BX_BLOCK_LIMIT + 2 * BX_HISTORY) cap = need;
    if (cap - b->cap > (128u << 20) - task->stream_bytes) return false;
    void *data = realloc(b->p, cap);
    if (!data) return false;
    task->stream_bytes += cap - b->cap;
    b->p = data;
    b->cap = cap;
    return true;
}

static void discard(struct bx_task *t, struct bx_stream **slot) {
    struct bx_stream *s = *slot;
    *slot = s->next;
    bx_native_codec_close(s->native);
    t->stream_bytes -= s->compressed.cap + s->plain.cap;
    free(s->plain.p);
    free(s->compressed.p);
    free(s);
}

void bx_streams_close(struct bx_task *t) {
    while (t->streams) discard(t, &t->streams);
}

static int start(struct bx_task *t, struct stream_args *arg, uint64_t owner,
                 unsigned operation, unsigned kind, bool reinit) {
    if (operation > 1) return -1;
    unsigned count = 0, xz = 0;
    struct bx_stream **old = &t->streams;
    while (*old && (*old)->owner != owner) old = &(*old)->next;
    if (reinit && arg->token && (!*old || (*old)->token != arg->token)) return -1;
    for (struct bx_stream *s = t->streams; s; s = s->next) {
        if (s == *old) continue;
        ++count;
        xz += s->kind == BX_LZMA;
    }
    if (count >= 16 || (kind == BX_LZMA && xz >= 2)) return -1;
    struct bx_stream *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->kind = kind;
    s->encode = operation == 0;
    if (kind != BX_LZ4 && kind != BX_LZFSE) {
        s->native = bx_native_codec_open(kind, s->encode);
        if (!s->native) { free(s); return -1; }
    }
    if (*old) discard(t, old);
    s->owner = owner;
    arg->token = s->token = ++t->stream_serial;
    s->next = t->streams;
    t->streams = s;
    return 0;
}

static bool feed(struct bx_task *t, struct buffer *b, struct bx_io *io, size_t until) {
    size_t n = until - b->used;
    if (n > io->input) n = io->input;
    if (!n) return true;
    if (!reserve(t, b, b->used + n)) return false;
    memcpy(b->p + b->used, io->src, n);
    b->used += n;
    io->src += n;
    io->input -= n;
    return true;
}

static int encode_frame(struct bx_task *t, struct bx_stream *s, struct bx_io *io, bool final) {
    struct buffer *input = &s->plain, *out = &s->compressed;
    unsigned window = s->kind == BX_LZ4 ? 65536 : 32768;
    if (!feed(t, input, io, window)) return -1;
    if (input->used < window && !final) return 0;
    if (!reserve(t, out, input->used + 12)) return -1;
    size_t bytes = bx_codec(s->kind, true, out->p, out->cap, input->p, input->used);
    if (bytes < 4) return -1;
    s->ended = final && !io->input;
    out->used = bytes - (s->ended ? 0 : 4);
    s->sent = input->used = 0;
    return 1;
}

static int decode_frame(struct bx_task *t, struct bx_stream *s, struct bx_io *io, bool final) {
    struct buffer *input = &s->compressed, *out = &s->plain;
    size_t raw;
    for (;;) {
        size_t need = bx_block_need(s->kind, input->p, input->used, &raw);
        if (!need || need < input->used) return -1;
        if (need == input->used) break;
        if (!feed(t, input, io, need)) return -1;
        if (input->used < need) return final ? -1 : 0;
    }
    if (!raw) { s->ended = true; return 1; }
    // Amortize history compaction for runs of very small stored blocks.
    size_t keep = s->kind == BX_LZ4 ? 65535 : BX_HISTORY;
    if (out->used > keep && (out->used > 2 * keep || raw > out->cap - out->used)) {
        memmove(out->p, out->p + out->used - keep, keep);
        out->used = keep;
    }
    if (!reserve(t, out, out->used + raw)) return -1;
    size_t made;
    s->sent = out->used;
    s->failed = !bx_block_decode(s->kind, out->p, out->used, raw, input->p, input->used, &made);
    out->used += made;
    input->used = 0;
    return 1;
}

static int process(struct bx_task *t, struct bx_stream *s, struct bx_io *io, bool final) {
    if (s->failed) return -1;
    if (s->native) {
        if (s->ended) return s->kind == BX_DEFLATE ? -1 : 1;
        int rc = bx_native_codec_process(s->native, io, final);
        s->ended = rc == 1;
        return rc;
    }
    struct buffer *out = s->encode ? &s->compressed : &s->plain;
    for (;;) {
        size_t n = out->used - s->sent;
        if (n > io->room) n = io->room;
        if (n) {
            memcpy(io->dst, out->p + s->sent, n);
            io->dst += n;
            io->room -= n;
            s->sent += n;
        }
        if (s->failed) return -1;
        if (s->sent != out->used) return 0;
        if (s->ended) return 1;
        int rc = s->encode ? encode_frame(t, s, io, final) : decode_frame(t, s, io, final);
        if (rc <= 0) return rc;
    }
}

static bool overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
    return n && m && a < b + m && b < a + n;
}

int bx_codec_stream_call(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_task *t = p->task;
    struct stream_args arg;
    uint64_t *x = p->cpu.x, addr = bx_strip(x[0]);
    *out = UINT32_MAX;
    if (!bx_access(p, addr, sizeof arg, BX_R | BX_W)) return -1;
    memcpy(&arg, p->ram + addr, sizeof arg);
    if (nr == BX_compression_stream_init || nr == BX_compression_stream_reinit) {
        if (start(t, &arg, addr, x[1], x[2], nr == BX_compression_stream_reinit)) return -1;
        *out = 0;
    } else {
        struct bx_stream **slot = &t->streams;
        while (*slot && ((*slot)->owner != addr || (*slot)->token != arg.token)) slot = &(*slot)->next;
        if (!*slot) return -1;
        if (nr == BX_compression_stream_destroy) {
            discard(t, slot);
            arg.token = *out = 0;
        } else {
            uint64_t src = bx_strip(arg.src), dst = bx_strip(arg.dst);
            if ((uint32_t)x[1] > 1 || arg.input > BX_HEAP || arg.room > BX_HEAP ||
                (arg.input && !bx_access(p, src, arg.input, BX_R)) ||
                (arg.room && !bx_access(p, dst, arg.room, BX_W)) ||
                overlap(src, arg.input, dst, arg.room) || overlap(dst, arg.room, addr, sizeof arg)) return -1;
            uint8_t empty;
            struct bx_io io = {arg.input ? p->ram + src : &empty, arg.room ? p->ram + dst : &empty,
                               arg.input, arg.room};
            int rc = process(t, *slot, &io, (uint32_t)x[1] != 0);
            if (rc < 0) (*slot)->failed = true;
            arg.src += arg.input - io.input;
            arg.dst += arg.room - io.room;
            arg.input = io.input;
            arg.room = io.room;
            *out = (uint32_t)rc;
        }
    }
    memcpy(p->ram + addr, &arg, sizeof arg);
    return -1;
}

// Walk the same compact unwind pages as the guest linker emits. A cursor
// describes only guest registers. Installation never crosses into host code.
#include "unwind.h"
struct image_info { const char *path; const uint8_t *base; const char *name; const void *address; };
extern int dladdr(const void *, struct image_info *);
extern void bx_install(const struct cursor *) __attribute__((noreturn));
struct image {
    const uint8_t *base, *table, *lsda, *eh;
    size_t size, lsda_size, eh_size;
};
static uint16_t short_at(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t word(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static bool sections(uintptr_t pc, struct image *image) {
    struct image_info info;
    if (!dladdr((const void *)pc, &info) || !info.base || word(info.base) != 0xfeedfacf) return false;
    image->base = info.base;
    const uint8_t *cmd = info.base + 32, *end = cmd + word(info.base + 20);
    for (uint32_t n = word(info.base + 16); n; --n) {
        if (end - cmd < 8) return false;
        uint32_t size = word(cmd + 4);
        if (size < 8 || size > (size_t)(end - cmd)) return false;
        if (word(cmd) == 0x19 && size >= 72 && !strncmp((const char *)cmd + 8, "__TEXT", 16)) {
            uint64_t start = *(const uint64_t *)(cmd + 24), len = *(const uint64_t *)(cmd + 32);
            uint32_t count = word(cmd + 64);
            if (count > (size - 72) / 80) return false;
            for (uint32_t j = 0; j < count; ++j) {
                const char *name = (const char *)cmd + 72 + 80 * j;
                const uint64_t *range = (const uint64_t *)(name + 32);
                uint64_t offset = range[0] - start;
                if (offset > len || range[1] > len - offset) return false;
                if (!strncmp(name, "__unwind_info", 16)) {
                    image->table = info.base + offset;
                    image->size = range[1];
                } else if (!strncmp(name, "__gcc_except_tab", 16)) {
                    image->lsda = info.base + offset;
                    image->lsda_size = range[1];
                } else if (!strncmp(name, "__eh_frame", 16)) {
                    image->eh = info.base + offset;
                    image->eh_size = range[1];
                }
            }
            return image->size >= 28 && word(image->table) == 1;
        }
        cmd += size;
    }
    return false;
}

// Locate the last function start at or below the return address minus one.
// Common encodings are shared across pages. Compressed pages use 24-bit
// relative offsets and 8-bit indices into common and page-local encodings.
static bool lookup(struct cursor *c, struct image *im, uint32_t *encoding) {
    if (!c->ip || !sections(c->ip - 1, im)) return false;
    const uint8_t *p = im->table;
    size_t size = im->size;
    uint64_t pc = c->ip - 1 - (uintptr_t)im->base;
    unsigned off = word(p + 20), num = word(p + 24);
    if (off > size || num < 2 || num > (size - off) / 12) return false;
    const uint8_t *index = p + off;
    if (pc < word(index) || pc >= word(index + (num - 1) * 12)) return false;
    while (pc >= word(index + 12)) index += 12;
    unsigned page = word(index + 4);
    if (page > size - 12) return false;
    const uint8_t *header = p + page;
    unsigned kind = word(header), first = short_at(header + 4), count = short_at(header + 6);
    if ((kind != 2 && kind != 3) || !count || first > size - page) return false;
    unsigned stride = kind == 2 ? 8 : 4;
    if (count > (size - page - first) / stride) return false;
    const uint8_t *row = header + first;
    uint32_t start = 0, enc = 0;
    for (unsigned i = 0; i < count; ++i, row += stride) {
        uint32_t item = word(row);
        uint64_t current = kind == 2 ? item : (uint64_t)word(index) + (item & 0xffffffu);
        if (current > pc) break;
        start = current;
        enc = kind == 2 ? word(row + 4) : item >> 24;
    }
    if (!start) return false;
    if (kind == 3) {
        unsigned common = word(p + 8);
        uint64_t slot;
        if (enc < common) slot = word(p + 4) + (uint64_t)enc * 4;
        else {
            if (enc - common >= short_at(header + 10)) return false;
            slot = (uint64_t)page + short_at(header + 8) + 4 * (enc - common);
        }
        if (slot > size - 4) return false;
        enc = word(p + slot);
    }
    *encoding = enc;
    c->region = (uintptr_t)im->base + start;
    c->personality = NULL;
    c->lsda = c->end = NULL;
    if (enc & 0x40000000) {
        uint32_t selector = (enc >> 28) & 3;
        size_t entry = (size_t)word(p + 12) + 4 * (selector - 1);
        if (!selector || selector > word(p + 16) || entry > size - 4 || !im->lsda) return false;
        memcpy(&c->personality, im->base + word(p + entry), sizeof c->personality);
        size_t begin = word(index + 8), end = word(index + 20);
        if (end > size || begin > end || ((end - begin) & 7)) return false;
        for (size_t i = begin; i < end; i += 8) {
            if (word(p + i) != start) continue;
            c->lsda = im->base + word(p + i + 4);
            c->end = im->lsda + im->lsda_size;
            return c->lsda >= im->lsda && c->lsda < c->end && c->personality;
        }
        return false;
    }
    return true;
}

// Frame records that cannot be expressed as a compact bit mask (e.g.
// assembly trampolines) use a DWARF FDE. Support AArch64 zR CIEs with
// word-relative or pointer-relative initial locations and offset rules.
static bool uleb(const uint8_t **p, const uint8_t *end, uint32_t *n) {
    *n = 0;
    for (unsigned shift = 0; shift <= 28 && *p < end; shift += 7) {
        uint8_t op = *(*p)++;
        if (shift == 28 && op > 15) return false;
        *n |= (uint32_t)(op & 127) << shift;
        if (!(op & 128)) return true;
    }
    return false;
}
struct rules { uint32_t reg, offset, saved[32]; };
static bool instructions(struct rules *r, const uint8_t *p, const uint8_t *end, uint64_t until) {
    uint64_t pos = 0;
    while (p < end) {
        unsigned op = *p++;
        if (!op) continue;
        if (op >> 6 == 1) {
            pos += op & 63;
            if (pos > until) break;
        } else if (op >> 6 == 2) {
            unsigned reg = op & 63;
            if (reg >= 32 || !uleb(&p, end, &r->saved[reg])) return false;
        } else if (op == 12 || op == 13 || op == 14) {
            if (op != 14 && !uleb(&p, end, &r->reg)) return false;
            if (op != 13 && !uleb(&p, end, &r->offset)) return false;
        } else if (op >= 2 && op <= 4) {
            unsigned n = 1u << (op - 2);
            if ((size_t)(end - p) < n) return false;
            pos += n == 1 ? *p : n == 2 ? short_at(p) : word(p);
            if (pos > until) break;
            p += n;
        } else return false;
    }
    return true;
}
static bool dwarf_step(struct cursor *c, const struct image *im, size_t offset) {
    if (!im->eh || offset > im->eh_size || im->eh_size - offset < 8) return false;
    const uint8_t *fde = im->eh + offset;
    size_t len = word(fde), delta = word(fde + 4);
    if (len > im->eh_size - offset - 4 || delta > offset + 4 || delta < 20) return false;
    const uint8_t *cie = fde + 4 - delta;
    size_t size = word(cie);
    if (size < 13 || size + 8 > delta || word(cie + 4) || memcmp(cie + 8, "\1zR\0", 4) ||
        cie[12] != 1 || cie[13] != 0x78 || cie[14] != 30 || cie[15] != 1) return false;
    unsigned bytes = cie[16] == 0x10 ? 8 : cie[16] == 0x1b ? 4 : 0;
    if (!bytes || len < 5 + bytes * 2) return false;
    const uint8_t *p = fde + 8 + bytes * 2, *end = fde + 4 + len;
    uint32_t skip;
    if (!uleb(&p, end, &skip) || skip > (size_t)(end - p)) return false;
    struct rules r = {0};
    if (!instructions(&r, cie + 17, cie + 4 + size, UINT64_MAX) ||
        !instructions(&r, p + skip, end, c->ip - 1 - c->region) ||
        (r.reg != 29 && r.reg != 31) || !r.saved[30]) return false;
    uintptr_t cfa = (r.reg == 29 ? c->x[10] : c->sp) + r.offset;
    if (cfa <= c->sp || cfa - c->sp > (8 << 20) || (cfa & 7)) return false;
    for (unsigned i = 19; i <= 30; ++i) {
        if (!r.saved[i]) continue;
        if (r.saved[i] > (cfa - c->sp) / 8) return false;
        c->x[i - 19] = *((const uint64_t *)cfa - r.saved[i]);
    }
    c->sp = cfa;
    c->ip = c->x[11];
    return true;
}

static bool step(struct cursor *c, const struct image *im, uint32_t encoding) {
    if ((encoding & 0x0f000000) == 0x03000000)
        return dwarf_step(c, im, encoding & 0xffffff);
    if ((encoding & 0x0f000000) != 0x04000000) return false;
    uintptr_t fp = c->x[10];
    if (!fp || (fp & 7) || fp < c->sp || fp - c->sp > (8 << 20)) return false;
    const uint64_t *frame = (const uint64_t *)fp, *saved = frame;
    // x19/x20 ... x27/x28, then d8/d9 ... d14/d15, in descending slots.
    for (unsigned i = 0; i < 9; ++i) {
        unsigned bit = i < 5 ? i : i + 3;
        if (!(encoding & (1u << bit))) continue;
        if ((uintptr_t)saved - c->sp < 16) return false;
        uint64_t *regs = i < 5 ? c->x + 2 * i : c->d + 2 * (i - 5);
        regs[0] = *--saved;
        regs[1] = *--saved;
    }
    c->sp = fp + 16;
    c->x[10] = frame[0];
    c->ip = c->x[11] = frame[1];
    return true;
}

struct walk { struct cursor cursor; uintptr_t handler; };
static int phase2(struct exception *exception) {
    struct walk *w = (struct walk *)exception->private1;
    for (unsigned n = 0; n < 512; ++n) {
        struct cursor c = w->cursor;
        struct image image = {0};
        uint32_t encoding;
        if (!lookup(&c, &image, &encoding)) break;
        bool target = c.sp == w->handler;
        w->cursor.region = c.region;
        if (!target && !step(&w->cursor, &image, encoding)) break;
        if (!c.personality) continue;
        int rc = c.personality(1, CLEANUP | (target ? HANDLER : 0), exception->tag, exception, &c);
        if (rc == INSTALL) {
            if (target) { free(w); exception->private1 = 0; }
            bx_install(&c);
        }
        if (target || rc != CONTINUE) break;
    }
    free(w);
    exception->private1 = 0;
    return FATAL;
}

__attribute__((visibility("hidden"))) int bx_raise(struct exception *exception, const struct cursor *initial) {
    if (!exception) return FATAL;
    struct cursor c = *initial;
    for (unsigned n = 0; n < 512; ++n) {
        struct image image = {0};
        uint32_t encoding;
        if (!lookup(&c, &image, &encoding)) break;
        if (c.personality) {
            int rc = c.personality(1, SEARCH, exception->tag, exception, &c);
            if (rc == FOUND) {
                struct walk *w = malloc(sizeof *w);
                if (!w) return FATAL;
                w->cursor = *initial;
                w->handler = c.sp;
                exception->private1 = (uintptr_t)w;
                return phase2(exception);
            }
            if (rc != CONTINUE) return FATAL;
        }
        if (!step(&c, &image, encoding)) break;
    }
    return END;
}

void _Unwind_Resume(struct exception *exception) {
    if (exception && exception->private1) phase2(exception);
    abort();
}

void _Unwind_DeleteException(struct exception *exception) {
    if (exception && exception->cleanup) exception->cleanup(1, exception);
}
uintptr_t _Unwind_GetIP(const struct cursor *c) { return c->ip; }
uintptr_t _Unwind_GetRegionStart(const struct cursor *c) { return c->region; }
uintptr_t _Unwind_GetCFA(const struct cursor *c) { return c->sp; }
const void *_Unwind_GetLanguageSpecificData(const struct cursor *c) { return c->lsda; }
void _Unwind_SetIP(struct cursor *c, uintptr_t ip) { c->ip = ip; }
void _Unwind_SetGR(struct cursor *c, int reg, uintptr_t value) {
    if (reg == 0 || reg == 1) c->result[reg] = value;
}

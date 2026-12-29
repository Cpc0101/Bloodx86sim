#define _GNU_SOURCE
#include "loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The export trie is a prefix tree of bounded byte strings. Cap both its
// depth and number of visits, including malformed shared subtrees/cycles.
static bool leb(const uint8_t **cursor, const uint8_t *end, uint64_t *value) {
    *value = 0;
    for (unsigned shift = 0; shift < 64 && *cursor < end; shift += 7) {
        uint8_t b = *(*cursor)++;
        if (shift == 63 && b > 1) return false;
        *value |= (uint64_t)(b & 127) << shift;
        if (b < 128) return true;
    }
    return false;
}

int bx_add_export(struct bx_image *im, const char *name, uint64_t addr, unsigned flags,
                  const char *alias) {
    size_t size = strlen(name) + 1 + (alias ? strlen(alias) + 1 : 0);
    if (!*name || size > 8192 || im->nexports >= BX_SYMBOLS ||
        im->name_bytes + size > BX_INDEX_LIMIT / 2) return -1;
    if ((im->nexports & (im->nexports - 1)) == 0) {
        size_t n = im->nexports ? im->nexports * 2 : 1;
        void *buf = reallocarray(im->exports, n, sizeof(*im->exports));
        if (!buf) return -1;
        im->exports = buf;
    }
    struct bx_export *exp = &im->exports[im->nexports++];
    im->name_bytes += size;
    *exp = (struct bx_export){.name = strdup(name), .address = addr, .flags = flags,
                              .alias = alias ? strdup(alias) : NULL};
    return !exp->name || (alias && !exp->alias) ? -1 : 0;
}

struct trie {
    const uint8_t *start, *end;
    char name[4096];
    unsigned visits;
};

static int walk(struct bx_image *im, struct trie *tree, uint64_t pos, size_t used, unsigned depth) {
    if (depth >= 128 || ++tree->visits > 4 * BX_SYMBOLS ||
        pos >= (size_t)(tree->end - tree->start)) return -1;
    const uint8_t *cur = tree->start + pos;
    uint64_t size, flags, value;
    if (!leb(&cur, tree->end, &size) || size >= (size_t)(tree->end - cur)) return -1;
    const uint8_t *children = cur + size;
    if (size) {
        if (!leb(&cur, children, &flags) || !leb(&cur, children, &value) ||
            flags > 0x1f || (flags & 3) == 3) return -1;
        const char *alias = NULL;
        if (flags & BX_REEXPORT) {
            if (!value || value > im->info.dependencies || cur == children ||
                memchr(cur, 0, children - cur) != children - 1) return -1;
            if (*cur) alias = (const char *)cur;
        } else {
            if ((flags & 3) != 2) {
                if (value > im->info.span) return -1;
                value += im->base;
            }
            // The public address of a stub-and-resolver export is the stub.
            if (flags & 16) {
                uint64_t resolver;
                if (!leb(&cur, children, &resolver) || resolver >= im->info.span) return -1;
            }
            if (cur != children) return -1;
        }
        tree->name[used] = 0;
        if (bx_add_export(im, tree->name, value, flags, alias)) return -1;
    }
    unsigned count = *children++;
    while (count--) {
        const uint8_t *end = memchr(children, 0, tree->end - children);
        if (!end || end == children) return -1;
        size_t len = end - children;
        if (len >= sizeof(tree->name) - used) return -1;
        memcpy(tree->name + used, children, len);
        children = end + 1;
        uint64_t next;
        if (!leb(&children, tree->end, &next) || next <= pos ||
            walk(im, tree, next, used + len, depth + 1)) return -1;
    }
    return 0;
}

static int compare_name(const void *left, const void *right) {
    const struct bx_export *a = left, *b = right;
    return strcmp(a->name, b->name);
}

void bx_sort_exports(struct bx_image *im) {
    if (im->nexports > 1) qsort(im->exports, im->nexports, sizeof(*im->exports), compare_name);
}

int bx_read_exports(struct bx_image *im, const uint8_t *data, size_t size, const uint8_t *symtab) {
    if (size) {
        struct trie tree = {.start = data, .end = data + size};
        if (walk(im, &tree, 0, 0, 0)) return -1;
    } else if (symtab) {
        // Legacy images without an export trie use external N_SECT or N_ABS
        // symbols. Respect N_PEXT, n_strx and the selected FAT slice.
        uint32_t v[4];
        memcpy(v, symtab + 8, sizeof v);
        uint64_t limit = im->info.slice_size;
        if (v[0] > limit || v[1] > (limit - v[0]) / 16 ||
            v[2] > limit || v[3] > limit - v[2] || v[1] > (1u << 20)) return -1;
        const uint8_t *slice = im->raw + im->info.slice_start;
        for (uint32_t i = 0; i < v[1]; ++i) {
            const uint8_t *n = slice + v[0] + i * 16;
            if (n[4] != 0x0f && n[4] != 0x03) continue;
            uint32_t idx;
            uint64_t addr;
            memcpy(&idx, n, 4);
            memcpy(&addr, n + 8, 8);
            if (idx >= v[3]) return -1;
            size_t len = v[3] - idx;
            const char *name = (const char *)slice + v[2] + idx;
            if (!memchr(name, 0, len < 4096 ? len : 4096)) return -1;
            if (n[4] == 0x0f) {
                if (addr < im->info.text || addr - im->info.text > im->info.span) return -1;
                addr = im->base + (addr - im->info.text);
            }
            if (bx_add_export(im, name, addr, (n[6] & 0x80) ? BX_WEAK : 0, NULL)) return -1;
        }
    }
    bx_sort_exports(im);
    for (unsigned i = 1; i < im->nexports; ++i)
        if (!compare_name(im->exports + i - 1, im->exports + i)) return -1;
    return 0;
}

static uint64_t lookup(struct bx_image *im, const char *name, bool recurse, bool *seen) {
    if (!im || seen[im->index]) return 0;
    seen[im->index] = true;
    struct bx_export key = {.name = (char *)name};
    struct bx_export *e = im->nexports ? bsearch(&key, im->exports, im->nexports,
                                                 sizeof *e, compare_name) : NULL;
    if (e) {
        if (!(e->flags & BX_REEXPORT)) return e->address;
        return lookup(im->deps[e->address - 1].target, e->alias ? e->alias : name, false, seen);
    }
    for (unsigned i = 0; i < im->info.dependencies; ++i) {
        if (!recurse && !im->deps[i].reexport) continue;
        uint64_t addr = lookup(im->deps[i].target, name, recurse, seen);
        if (addr) return addr;
    }
    return 0;
}

uint64_t bx_lookup(struct bx_loader *l, struct bx_image *im, const char *name, bool recurse) {
    bool seen[BX_IMAGES + 2] = {0};
    if (im) return lookup(im, name, recurse, seen);
    for (unsigned i = 0; i < l->count; ++i) {
        if (l->images[i].local) continue;
        uint64_t addr = lookup(l->images + i, name, false, seen);
        if (addr) return addr;
    }
    uint64_t system = lookup(&l->system, name, false, seen);
    return !system && l->z ? lookup(&l->zlib, name, false, seen) : system;
}

struct binding {
    const char *name;
    uint64_t value;
    uint32_t ordinal, priority;
};
struct index {
    struct binding *items;
    size_t count, bytes;
    bool seen[BX_IMAGES + 2];
};

static int add_bindings(struct index *idx, struct bx_image *im, uint32_t ord) {
    if (!im || idx->seen[im->index]) return 0;
    idx->seen[im->index] = true;
    size_t size = 16 * im->nexports + im->name_bytes;
    if (size > BX_INDEX_LIMIT - idx->bytes) return -1;
    if (im->nexports) {
        void *buf = reallocarray(idx->items, idx->count + im->nexports, sizeof *idx->items);
        if (!buf) return -1;
        idx->items = buf;
    }
    idx->bytes += size;
    for (unsigned i = 0; i < im->nexports; ++i) {
        struct bx_export *e = im->exports + i;
        uint64_t value = e->address;
        if (e->flags & BX_REEXPORT) {
            bool seen[BX_IMAGES + 2] = {0};
            value = lookup(im, e->name, false, seen);
            if (!value) continue;
        }
        uint32_t priority = idx->count;
        if (ord == UINT32_MAX - 2 && (e->flags & BX_WEAK)) priority |= 0x80000000;
        idx->items[idx->count++] = (struct binding){e->name, value, ord, priority};
    }
    for (unsigned i = 0; i < im->info.dependencies; ++i)
        if (im->deps[i].reexport && add_bindings(idx, im->deps[i].target, ord)) return -1;
    return 0;
}

static int compare_binding(const void *l, const void *r) {
    const struct binding *a = l, *b = r;
    if (a->ordinal != b->ordinal) return a->ordinal < b->ordinal ? -1 : 1;
    int order = strcmp(a->name, b->name);
    return order ? order : (a->priority > b->priority) - (a->priority < b->priority);
}

static int serialize(struct index *idx, struct bx_loader *l, struct bx_image *im,
                     uint8_t **symbols, size_t *size) {
    idx->bytes = 8;
    for (unsigned i = 0; i <= im->info.dependencies; ++i) {
        memset(idx->seen, 0, sizeof idx->seen);
        if (add_bindings(idx, i ? im->deps[i - 1].target : im, i)) return -1;
    }
    memset(idx->seen, 0, sizeof idx->seen);
    if (add_bindings(idx, l->images, UINT32_MAX)) return -1;
    // BIND_SPECIAL_DYLIB_FLAT_LOOKUP and WEAK_LOOKUP.
    for (unsigned n = 1; n <= 2; ++n) {
        memset(idx->seen, 0, sizeof idx->seen);
        for (unsigned i = 0; i < l->count; ++i)
            if ((!l->images[i].local || &l->images[i] == im) &&
                add_bindings(idx, l->images + i, UINT32_MAX - n)) return -1;
        if (add_bindings(idx, &l->system, UINT32_MAX - n)) return -1;
        if (l->z && add_bindings(idx, &l->zlib, UINT32_MAX - n)) return -1;
    }
    if (idx->count > 1) qsort(idx->items, idx->count, sizeof(*idx->items), compare_binding);
    uint8_t *out = calloc(1, idx->bytes);
    if (!out) return -1;
    uint32_t pos = 8 + 16 * idx->count;
    uint64_t used = 0;
    for (size_t i = 0; i < idx->count; ++i) {
        struct binding *b = idx->items + i;
        if (i && b->ordinal == b[-1].ordinal && !strcmp(b->name, b[-1].name)) continue;
        uint8_t *entry = out + 8 + 16 * used++;
        memcpy(entry, &b->ordinal, 4);
        memcpy(entry + 4, &pos, 4);
        memcpy(entry + 8, &b->value, 8);
        size_t n = strlen(b->name) + 1;
        memcpy(out + pos, b->name, n);
        pos += n;
    }
    memcpy(out, &used, 8);
    *symbols = out;
    *size = pos;
    return 0;
}

int bx_bind_image(struct bx_process *p, struct bx_image *im) {
    struct index idx = {0};
    uint8_t *symbols;
    size_t bytes;
    int rc = serialize(&idx, p->loader, im, &symbols, &bytes);
    free(idx.items);
    if (rc) return -1;
    rc = bloodx86_image_link(im->raw, im->identity.st_size, p->ram + im->base, im->info.span,
        p->pages + im->base / BX_PAGE, (im->info.span + BX_PAGE - 1) / BX_PAGE,
        im->base, symbols, bytes);
    free(symbols);
    if (rc != 1) {
        fprintf(stderr, "blood dyld: %s in %s\n",
                rc == -2 ? "unresolved import or unsupported fixup" : "invalid relocation", im->path);
        return -1;
    }
    return 0;
}

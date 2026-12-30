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
    uint64_t ancestors[128];
    unsigned visits;
};

static int walk(struct bx_image *im, struct trie *tree, uint64_t pos, size_t used, unsigned depth) {
    if (depth >= 128 || ++tree->visits > 4 * BX_SYMBOLS ||
        pos >= (size_t)(tree->end - tree->start)) return -1;
    // Child offsets are relative to the trie, not to their parent. Some
    // Apple linkers lay terminal records out before the branch that uses
    // them. Reject a cycle on the current path, not every backward edge.
    for (unsigned i = 0; i < depth; ++i)
        if (tree->ancestors[i] == pos) return -1;
    tree->ancestors[depth] = pos;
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
        if (!leb(&children, tree->end, &next) ||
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

struct search {
    const char *name;
    uint64_t value;
    bool seen[BX_IMAGE_SLOTS], active[BX_IMAGE_SLOTS];
    bool prefer_strong, found, weak;
    unsigned visits;
};

// Traversal order is significant for flat and weak binds. A zero-valued
// N_ABS symbol is still a definition. Aliased re-exports may revisit a
// previously searched image under another name, but never a cycle.
static bool lookup(struct search *s, struct bx_image *im, const char *name, bool recurse) {
    if (!im || s->active[im->index] || s->visits >= BX_IMAGE_SLOTS * 8) return false;
    if (name == s->name) {
        if (s->seen[im->index]) return false;
        s->seen[im->index] = true;
    }
    ++s->visits;
    struct bx_export key = {.name = (char *)name};
    struct bx_export *e = im->nexports ? bsearch(&key, im->exports, im->nexports,
                                                 sizeof *e, compare_name) : NULL;
    bool done = false;
    s->active[im->index] = true;
    if (e && (e->flags & BX_REEXPORT)) {
        done = lookup(s, im->deps[e->address - 1].target, e->alias ? e->alias : name, false);
    } else if (e && (!s->found || (s->weak && !(e->flags & BX_WEAK)))) {
        s->value = e->address;
        s->found = true;
        s->weak = e->flags & BX_WEAK;
        done = !s->weak || !s->prefer_strong;
    }
    for (unsigned i = 0; !done && i < im->info.dependencies; ++i) {
        if (!recurse && !im->deps[i].reexport) continue;
        done = lookup(s, im->deps[i].target, name, recurse);
    }
    s->active[im->index] = false;
    return done;
}

static void flat(struct search *s, struct bx_loader *l, const struct bx_image *from) {
    for (unsigned i = 0; i < l->count; ++i) {
        if (l->images[i].local && l->images + i != from) continue;
        if (lookup(s, l->images + i, s->name, false)) return;
    }
    if (lookup(s, &l->system, s->name, false)) return;
    if (l->z && lookup(s, &l->zlib, s->name, false)) return;
    if (l->has_compression) lookup(s, &l->compression, s->name, false);
}

uint64_t bx_lookup(struct bx_loader *l, struct bx_image *im, const char *name, bool recurse) {
    struct search s = {.name = name};
    if (im) lookup(&s, im, name, recurse);
    else flat(&s, l, NULL);
    return s.value;
}

// The Blood decoder returns a bounded vector of borrowed name offsets. Sort
// only the imports of this image, rather than materializing every export of
// every image twice (once for flat lookup, once for weak coalescing).
struct request {
    uint32_t ordinal, weak;
    union { uint64_t offset; const char *name; };
};
_Static_assert(sizeof(struct request) == 16 && offsetof(struct request, offset) == 8, "import ABI");

static int compare_request(const void *l, const void *r) {
    const struct request *a = l, *b = r;
    if (a->ordinal != b->ordinal) return a->ordinal < b->ordinal ? -1 : 1;
    return strcmp(a->name, b->name);
}

static int plan(struct bx_loader *l, struct bx_image *im, struct request *items, int count,
                uint8_t **symbols, size_t *size) {
    size_t bytes = 8, length = im->identity.st_size;
    for (int i = 0; i < count; ++i) {
        uint64_t off = items[i].offset;
        if (off >= length) return -1;
        size_t len = length - off;
        items[i].name = (const char *)im->raw + off;
        if (!memchr(items[i].name, 0, len < 4097 ? len : 4097)) return -1;
    }
    if (count > 1) qsort(items, count, sizeof *items, compare_request);
    unsigned n = 0;
    for (int i = 0; i < count; ++i) {
        if (n && !compare_request(items + i, items + n - 1)) {
            items[n - 1].weak &= items[i].weak;
            continue;
        }
        bytes += 16 + strlen(items[i].name) + 1;
        if (bytes > BX_INDEX_LIMIT) return -1;
        items[n++] = items[i];
    }
    uint8_t *out = malloc(bytes);
    if (!out) return -1;
    uint32_t pos = 8 + 16 * n;
    uint64_t used = 0;
    unsigned missing = 0;
    for (unsigned i = 0; i < n; ++i) {
        const struct request *r = items + i;
        uint32_t ord = r->ordinal;
        struct search s = {.name = r->name, .prefer_strong = ord == UINT32_MAX - 2};
        if (!ord) lookup(&s, im, s.name, false);
        else if (ord <= im->info.dependencies) lookup(&s, im->deps[ord - 1].target, s.name, false);
        else if (ord == UINT32_MAX) lookup(&s, l->images, s.name, false);
        else if (ord == UINT32_MAX - 1 || ord == UINT32_MAX - 2) flat(&s, l, im);
        else { free(out); return -1; }
        if (!s.found) {
            if (!r->weak && ++missing <= (l->trace ? 64u : 1u))
                fprintf(stderr, "blood dyld: unresolved import %.256s (ordinal %d) in %s\n",
                        r->name, (int32_t)ord, im->path);
            continue;
        }
        uint8_t *entry = out + 8 + 16 * used++;
        memcpy(entry, &ord, 4);
        memcpy(entry + 4, &pos, 4);
        memcpy(entry + 8, &s.value, 8);
        size_t len = strlen(s.name) + 1;
        memcpy(out + pos, s.name, len);
        pos += len;
    }
    if (missing) { free(out); return -1; }
    if (l->trace) fprintf(stderr, "blood dyld: image %u linked %llu of %u imports (%u bytes)\n",
                          im->index, (unsigned long long)used, n, pos);
    memcpy(out, &used, 8);
    *symbols = out;
    *size = pos;
    return 0;
}

int bx_bind_image(struct bx_process *p, struct bx_image *im) {
    struct request small[64], *items = small;
    int count = bloodx86_image_imports(im->raw, im->identity.st_size, (uint8_t *)small, sizeof small);
    if (count < 0 || (size_t)count > BX_INDEX_LIMIT / sizeof *items) {
        fprintf(stderr, "blood dyld: invalid import table in %s\n", im->path);
        return -1;
    }
    if ((size_t)count > sizeof small / sizeof *items) {
        items = malloc(count * sizeof *items);
        if (!items) return -1;
        int got = bloodx86_image_imports(im->raw, im->identity.st_size,
                                         (uint8_t *)items, count * sizeof *items);
        if (got != count) { free(items); return -1; }
    }
    uint8_t *symbols;
    size_t bytes;
    int rc = plan(p->loader, im, items, count, &symbols, &bytes);
    if (items != small) free(items);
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

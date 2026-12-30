#define _GNU_SOURCE
#include "storage.h"
#include "codec.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { X_CREATE = 2, X_REPLACE = 4, X_NOFOLLOW = 1, X_NOATTR = 93,
       X_MAX = 128, UF_COMPRESSED = 32, CHUNK = 65536 };
static const char resource[] = "com.apple.ResourceFork", metadata[] = "com.apple.decmpfs";
static const char finder[] = "com.apple.FinderInfo";


static struct bx_xattr **find(struct bx_node *node, const char *name) {
    struct bx_xattr **ptr = &node->xattrs;
    while (*ptr && strcmp((*ptr)->name, name)) ptr = &(*ptr)->next;
    return ptr;
}

static void discard(struct bx_node *node, struct bx_xattr **link) {
    struct bx_xattr *a = *link;
    *link = a->next;
    node->backing->owner->capacity -= sizeof *a + a->n;
    free(a);
}

void bx_xattr_clear(struct bx_node *node) {
    while (node->xattrs) discard(node, &node->xattrs);
}

static uint32_t word(const uint8_t *bytes) {
    uint32_t n;
    memcpy(&n, bytes, sizeof n);
    return n;
}

static int block(uint32_t type, uint8_t *dst, size_t size, const uint8_t *src, size_t n) {
    if (!n) return 22;
    if (type == 1 || type == 9 || type == 10) {
        if (n == size + 1) { ++src; --n; }
    } else if ((type <= 4 && (*src & 15) == 15) ||
               (type <= 8 && type >= 7 && *src == 6) || (type >= 11 && *src == 255)) {
        ++src;
        --n;
    } else {
        if (type <= 4) return bx_zstream(dst, size, src, n) ? 0 : 22;
        if (type >= 13) return 45; // LZBITMAP, stored chunks only
        return bx_codec(type <= 8 ? BX_LZVN : BX_LZFSE, false, dst, size, src, n) == size ? 0 : 22;
    }
    if (n != size) return 22;
    memcpy(dst, src, size);
    return 0;
}

static int chunks(uint32_t type, uint8_t *dst, size_t size, const struct bx_xattr *fork) {
    if (!fork) return X_NOATTR;
    const uint8_t *src = fork->bytes;
    size_t n = fork->n, count = (size + CHUNK - 1) / CHUNK;
    size_t table = 4 + 4 * count;
    if (type == 4) {
        // Classic resource fork header (big endian), then a little-endian
        // table of offset/length pairs relative to the byte after its size.
        if (n < 16) return 22;
        size_t base = __builtin_bswap32(word(src)), len = __builtin_bswap32(word(src + 8));
        if (base < 16 || base > n || len > n - base || len < 8 + 8 * count) return 22;
        src += base + 4;
        n = len - 4;
        if (word(src) != count) return 22;
        table = 4 + 8 * count;
    }
    if (n < table) return 22;
    for (size_t i = 0; i < count; ++i) {
        size_t start, bytes;
        if (type == 4) {
            start = word(src + 4 + 8 * i);
            bytes = word(src + 8 + 8 * i);
        } else {
            start = word(src + 4 * i);
            size_t end = word(src + 4 * i + 4);
            if (end <= start) return 22;
            bytes = end - start;
        }
        if (start < table || start > n || bytes > n - start || bytes > 2 * CHUNK) return 22;
        size_t want = size > CHUNK ? CHUNK : size;
        int err = block(type, dst, want, src + start, bytes);
        if (err) return err;
        dst += want;
        size -= want;
    }
    return 0;
}

static int materialize(struct bx_node *node) {
    struct bx_xattr **link = find(node, metadata), *attr = *link;
    if (!attr) return 0;
    if (node->size || attr->n < 16 || memcmp(attr->bytes, "fpmc", 4)) return 22;
    uint32_t type = word(attr->bytes + 4);
    uint64_t size;
    memcpy(&size, attr->bytes + 8, 8);
    if (type != 1 && type != 3 && type != 4 && (type < 7 || type > 14)) return 45;
    if (size > BX_FILE_LIMIT) return 27;
    // Validate the entire stream before changing any byte of the backing.
    // Preserve the same memfd for file locks and already-shared mappings.
    int err = 0;
    if (size) {
        uint8_t *dst = malloc(size);
        if (!dst) return 12;
        err = type & 1 ? block(type, dst, size, attr->bytes + 16, attr->n - 16)
                       : chunks(type, dst, size, *find(node, resource));
        if (!err && bx_backing_grow(node->backing, size)) err = 28;
        if (!err && pwrite(node->backing->fd, dst, size, 0) != (ssize_t)size) err = 5;
        free(dst);
    }
    if (!err) {
        node->size = size;
        discard(node, link);
        if (!(type & 1) && *(link = find(node, resource))) discard(node, link);
    }
    return err;
}

static bool has_finder(const struct bx_node *node) {
    return memcmp(node->attr.finder, (uint8_t[32]){0}, 32) != 0;
}

static int list(struct bx_process *p, struct bx_node *node, const uint64_t *x, uint64_t *out) {
    uint64_t addr = bx_strip(x[1]);
    size_t len = has_finder(node) ? sizeof finder : 0;
    for (struct bx_xattr *a = node->xattrs; a; a = a->next) len += strlen(a->name) + 1;
    if (addr && x[2] && len) {
        if (x[2] < len) return 34;
        if (!bx_access(p, addr, len, BX_W)) return 14;
        if (has_finder(node)) {
            memcpy(p->ram + addr, finder, sizeof finder);
            addr += sizeof finder;
        }
        for (struct bx_xattr *a = node->xattrs; a; a = a->next) {
            size_t n = strlen(a->name) + 1;
            memcpy(p->ram + addr, a->name, n);
            addr += n;
        }
    }
    *out = len;
    return 0;
}

// Path and fd variants share these operations. Guest names and values
// never reach a host xattr or filesystem API.
int bx_xattr(struct bx_process *p, struct bx_node *node, int nr, const uint64_t *x, uint64_t *out) {
    struct bx_storage *s = node->backing->owner;
    if (!s || node->backing->frame) return 45;
    if (nr == 34) {
        if (x[1] & UF_COMPRESSED) {
            int err = materialize(node);
            if (err) return err;
        }
        node->attr.flags = x[1] & ~UF_COMPRESSED;
        return 0;
    }
    unsigned flags = x[nr == 240 ? 3 : nr == 238 ? 2 : 5];
    unsigned mode = flags & (X_CREATE | X_REPLACE);
    if (flags & ~(X_NOFOLLOW | X_CREATE | X_REPLACE) || mode == (X_CREATE | X_REPLACE) ||
        (nr != 236 && mode)) return 22;
    if (nr == 240) return list(p, node, x, out);
    const char *name = bx_string(p, x[1], 129);
    if (!name) return 14;
    if (!*name || strlen(name) > 127) return 22;
    bool info = !strcmp(name, finder), fork = !strcmp(name, resource);
    struct bx_xattr **link = find(node, name), *a = *link;
    bool exists = info ? has_finder(node) : a != NULL;
    if (!exists && (nr != 236 || mode == X_REPLACE)) return X_NOATTR;
    if (exists && mode == X_CREATE) return 17;
    if (nr == 238) {
        if (info) memset(node->attr.finder, 0, 32);
        else discard(node, link);
        return 0;
    }
    uint64_t addr = bx_strip(x[2]), bytes = x[3];
    size_t pos = (uint32_t)x[4], old = info ? 32 : a ? a->n : 0;
    if (pos && !fork) return 22;
    if (nr == 234) {
        size_t len = old > pos ? old - pos : 0;
        if (addr && bytes && len) {
            if (bytes < len && !fork) return 34;
            if (bytes < len) len = bytes;
            if (!bx_access(p, addr, len, BX_W)) return 14;
            memcpy(p->ram + addr, (info ? node->attr.finder : a->bytes) + pos, len);
        }
        *out = len;
        return 0;
    }
    if (pos > BX_FILE_LIMIT || bytes > BX_FILE_LIMIT - pos) return 27;
    if (bytes && !bx_access(p, addr, bytes, BX_R)) return 14;
    if (info) {
        if (bytes != 32) return 34;
        memcpy(node->attr.finder, p->ram + addr, 32);
        return 0;
    }
    if (!a) {
        unsigned count = 0;
        for (struct bx_xattr *b = node->xattrs; b; b = b->next)
            if (++count >= X_MAX) return 28;
    }
    size_t len = pos + bytes;
    if (fork && old > len) len = old;
    size_t charge = sizeof *a + len, credit = a ? sizeof *a + old : 0;
    if (charge > BX_STORAGE_LIMIT - s->capacity + credit) return 28;
    struct bx_xattr *new = calloc(1, charge);
    if (!new) return 12;
    memcpy(new->name, name, strnlen(name, sizeof new->name - 1));
    new->n = len;
    if (fork && old) memcpy(new->bytes, a->bytes, old);
    if (bytes) memcpy(new->bytes + pos, p->ram + addr, bytes);
    if (a) discard(node, link);
    new->next = *link;
    *link = new;
    s->capacity += charge;
    return 0;
}

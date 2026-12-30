#define _GNU_SOURCE
#include "storage.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// Guest spans can contain several different backing objects per Darwin
// page. Retain references at host page granularity, including repeated
// offsets from ring-buffer mirrors. Neither ports nor guest descriptors
// contain host fds or host addresses.
struct bx_entry {
    struct bx_entry *next;
    uint32_t port, prot;
    uint64_t size;
    struct bx_page page[];
};

static uint64_t rounded(uint64_t n) {
    return (n + BX_PAGE - 1) & -(uint64_t)BX_PAGE;
}

int bx_backing_grow(struct bx_backing *o, uint64_t n) {
    if (!o->owner || n > BX_STORAGE_LIMIT) return -1;
    n = rounded(n);
    if (n <= o->capacity) return 0;
    if (n - o->capacity > BX_STORAGE_LIMIT - o->owner->capacity) return -1;
    // The public ring is fixed size. Reserve tmpfs space before guest stores
    // so a full /dev/shm is reported as ENOSPC instead of a host SIGBUS.
    if (o->frame ? (o->capacity || posix_fallocate(o->fd, 0, n)) : ftruncate(o->fd, n)) return -1;
    o->owner->capacity += n - o->capacity;
    o->capacity = n;
    return 0;
}

void bx_backing_drop(struct bx_backing *o) {
    if (!o || --o->refs) return;
    if (o->owner) o->owner->capacity -= o->capacity;
    close(o->fd);
    free(o);
}

struct bx_backing *bx_backing_new(struct bx_storage *s, uint64_t n) {
    struct bx_backing *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->fd = memfd_create("bloodx86:guest", MFD_CLOEXEC);
    if (o->fd < 0) { free(o); return NULL; }
    o->owner = s;
    o->refs = 1;
    if (bx_backing_grow(o, n)) { bx_backing_drop(o); return NULL; }
    return o;
}

static void dispose(struct bx_entry *e) {
    if (!e) return;
    for (size_t i = 0; i < e->size / BX_PAGE; ++i) bx_backing_drop(e->page[i].object);
    free(e);
}

bool bx_share_port_drop(struct bx_process *p, uint32_t port) {
    struct bx_storage *s = p->task->fs;
    for (struct bx_entry **link = &s->entries; *link; link = &(*link)->next) {
        struct bx_entry *e = *link;
        if (e->port != port) continue;
        *link = e->next;
        --s->entry_count;
        dispose(e);
        return true;
    }
    return false;
}

void bx_sharing_close(struct bx_storage *s) {
    while (s->entries) {
        struct bx_entry *e = s->entries;
        s->entries = e->next;
        dispose(e);
    }
    if (!s->pages) return;
    for (size_t i = 0; i < BX_HEAP / BX_PAGE; ++i) bx_backing_drop(s->pages[i].object);
    free(s->pages);
}

static bool valid_span(struct bx_process *p, uint64_t a, uint64_t n) {
    if (!n || ((a | n) & (BX_PAGE - 1)) || a < p->heap || a >= p->heap_end ||
        n > p->heap_end - a) return false;
    for (size_t i = 0; i < n; i += BX_PAGE)
        if (p->pages[(a + i) / BX_PAGE] & BX_MANAGED) return false;
    return true;
}

static struct bx_page *slot(struct bx_process *p, uint64_t a) {
    struct bx_storage *s = p->task->fs;
    if (!s->pages) s->pages = calloc(BX_HEAP / BX_PAGE, sizeof *s->pages);
    return s->pages ? &s->pages[(a - p->heap) / BX_PAGE] : NULL;
}

// MAP_FIXED can only replace an aligned subrange of our reserved guest
// heap. Host mappings stay NX even for guest executable private snapshots.
int bx_share_reset(struct bx_process *p, uint64_t a, uint64_t n) {
    if (!valid_span(p, a, n)) return 22;
    if (mmap(p->ram + a, n, PROT_READ | PROT_WRITE,
             MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0) == MAP_FAILED)
        return 12;
    if (p->task->fs->pages) {
        struct bx_page *pages = slot(p, a);
        for (size_t i = 0; i < n / BX_PAGE; ++i) {
            bx_backing_drop(pages[i].object);
            pages[i] = (struct bx_page){0};
        }
    }
    memset(p->pages + a / BX_PAGE, 0, n / BX_PAGE);
    return 0;
}

static int attach(struct bx_process *p, uint64_t a, uint64_t n, struct bx_page page, unsigned flags) {
    struct bx_backing *o = page.object;
    if (!valid_span(p, a, n) || !o || !o->owner || page.offset > o->capacity ||
        n > o->capacity - page.offset || (flags & BX_X)) return 22;
    struct bx_page *pages = slot(p, a);
    if (!pages || mmap(p->ram + a, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                       o->fd, page.offset) == MAP_FAILED) return 12;
    for (size_t i = 0; i < n / BX_PAGE; ++i) {
        ++o->refs;
        bx_backing_drop(pages[i].object);
        pages[i] = (struct bx_page){o, page.offset + i * BX_PAGE};
    }
    memset(p->pages + a / BX_PAGE, flags | BX_PRESENT | BX_ALIAS, n / BX_PAGE);
    return 0;
}

static int reserve(struct bx_process *p, uint64_t *address, uint64_t n, bool anywhere, bool overwrite) {
    if (anywhere) {
        if (bx_vm_allocate(p, address, n, true)) return 12;
        uint64_t tail = (-(uint64_t)n) & (BX_DARWIN_PAGE - 1);
        memset(p->pages + (*address + n) / BX_PAGE, 0, tail / BX_PAGE);
        return 0;
    }
    if (!valid_span(p, *address, n)) return 22;
    bool executable = false;
    for (size_t i = 0; i < n; i += BX_PAGE) {
        unsigned f = p->pages[(*address + i) / BX_PAGE];
        if (f && !overwrite) return 12;
        if (f & BX_X) executable = true;
    }
    if (executable && bloodx86_engine_invalidate(p->engine) != 1) return 12;
    return 0;
}

static int read_bytes(int fd, uint8_t *dst, size_t n, uint64_t offset) {
    while (n) {
        ssize_t rc = pread(fd, dst, n, offset);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return 5;
        dst += rc;
        offset += rc;
        n -= rc;
    }
    return 0;
}

int bx_file_mapping(struct bx_process *p, const uint64_t *x, uint64_t *ret) {
    unsigned flags = x[3], prot = x[2];
    uint64_t a = bx_strip(x[0]), n = rounded(x[1]), off = x[5], size;
    bool shared = flags & 1, fixed = flags & 0x10;
    if (shared == !!(flags & 2) || off & (BX_PAGE - 1) || !n || n > BX_HEAP) return 22;
    if (shared && (prot & BX_X)) return 13;
    struct bx_backing *o = bx_file_backing(p, x[4], shared && (prot & BX_W), &size);
    if (!o) return 9;
    if (off >= size || n > rounded(size - off)) return 22;
    if (shared && !o->owner) return 13;
    uint8_t *snapshot = NULL;
    int err = 0;
    if (!shared) {
        snapshot = calloc(1, n);
        if (!snapshot) return 12;
        err = read_bytes(o->fd, snapshot, n < size - off ? n : size - off, off);
    }
    if (!err) err = reserve(p, &a, n, !fixed, true);
    if (!err && shared) {
        if (!bx_file_backing(p, x[4], true, &size)) prot |= BX_NOWRITE;
        err = attach(p, a, n, (struct bx_page){o, off}, prot | BX_FILE);
        if (err && !fixed) bx_share_reset(p, a, n);
    } else if (!err) {
        if (fixed) err = bx_share_reset(p, a, n);
        if (!err) {
            memcpy(p->ram + a, snapshot, n);
            memset(p->pages + a / BX_PAGE, BX_FILE | BX_PRESENT | prot, n / BX_PAGE);
        }
    }
    free(snapshot);
    if (!err) *ret = a;
    return err;
}

static uint64_t contiguous(struct bx_page *page, uint64_t size) {
    uint64_t n = BX_PAGE;
    while (n < size && page[n / BX_PAGE].object == page->object &&
           page[n / BX_PAGE].offset == page->offset + n) n += BX_PAGE;
    return n;
}

// Snapshot unshareable fragments (e.g. an adjacent private RX image)
// and retain existing aliases. Writable anonymous fragments are promoted
// in place, without changing their guest permissions or bytes.
static struct bx_entry *capture(struct bx_process *p, uint64_t a, uint64_t n, unsigned prot) {
    if (!valid_span(p, a, n) || !bx_access(p, a, n, BX_R)) return NULL;
    struct bx_page *pages = slot(p, a);
    if (!pages) return NULL;
    struct bx_entry *e = calloc(1, sizeof *e + n / BX_PAGE * sizeof *pages);
    if (!e) return NULL;
    e->size = n;
    e->prot = prot;
    uint64_t needed = 0;
    for (size_t i = 0; i < n / BX_PAGE; ++i) {
        unsigned f = p->pages[a / BX_PAGE + i];
        if (pages[i].object && !((prot & BX_W) && (f & BX_NOWRITE))) {
            e->page[i] = pages[i];
            ++pages[i].object->refs;
        } else needed += BX_PAGE;
    }
    if (!needed) return e;
    struct bx_backing *o = bx_backing_new(p->task->fs, needed);
    if (!o) goto error;
    uint64_t off = 0;
    for (size_t i = 0; i < n / BX_PAGE; ++i) {
        if (e->page[i].object) continue;
        if (pwrite(o->fd, p->ram + a + i * BX_PAGE, BX_PAGE, off) != BX_PAGE) goto error;
        e->page[i] = (struct bx_page){o, off};
        ++o->refs;
        off += BX_PAGE;
    }
    for (size_t i = 0, len; i < n / BX_PAGE; i += len) {
        unsigned f = p->pages[a / BX_PAGE + i];
        len = 1;
        if (e->page[i].object != o || (f & (BX_FILE | BX_X | BX_NOWRITE))) continue;
        while (i + len < n / BX_PAGE && e->page[i+len].object == o &&
               p->pages[a / BX_PAGE + i + len] == f) ++len;
        if (attach(p, a + i * BX_PAGE, len * BX_PAGE, e->page[i], f)) goto error;
    }
    bx_backing_drop(o);
    return e;
error:
    bx_backing_drop(o);
    dispose(e);
    return NULL;
}

static int make_entry(struct bx_process *p, uint64_t *x) {
    struct bx_storage *s = p->task->fs;
    uint64_t size = bx_strip(x[1]), addr = bx_strip(x[2]), name = bx_strip(x[4]), n;
    if (x[5] || (x[3] & ~3u) || !bx_access(p, size, 8, BX_R | BX_W) ||
        !bx_access(p, name, 4, BX_W)) return 4;
    memcpy(&n, p->ram + size, 8);
    if (!n || n > BX_HEAP || s->entry_count >= 128) return 3;
    n = rounded(n);
    struct bx_entry *e = capture(p, addr, n, x[3]);
    if (!e) return 1;
    e->next = s->entries;
    e->port = ++p->task->serial;
    s->entries = e;
    ++s->entry_count;
    memcpy(p->ram + name, &e->port, 4);
    memcpy(p->ram + size, &n, 8);
    return 0;
}

static int install(struct bx_process *p, struct bx_entry *e, uint64_t off, uint64_t a, uint64_t n,
                   unsigned prot, unsigned max, bool copy) {
    if (copy && bx_share_reset(p, a, n)) return 3;
    if (!(max & BX_W)) prot |= BX_NOWRITE;
    for (size_t i = 0, len; i < n; i += len) {
        struct bx_page *page = &e->page[(i + off) / BX_PAGE];
        len = contiguous(page, n - i);
        if (copy) {
            if (read_bytes(page->object->fd, p->ram + a + i, len, page->offset)) return 3;
            memset(p->pages + (a + i) / BX_PAGE, BX_PRESENT | prot, len / BX_PAGE);
        } else if (attach(p, a + i, len, *page, prot)) return 3;
    }
    return 0;
}

static int map_entry(struct bx_process *p, uint64_t *x, bool remap) {
    uint64_t ptr = bx_strip(x[1]), a, n = x[2], off = x[6], sp = p->cpu.sp;
    uint32_t flags = x[4], prot, max;
    uint64_t cur[2] = {0};
    if (!n || n > BX_HEAP || x[3] >= BX_DARWIN_PAGE || (flags & ~0x4001u) ||
        (off & (BX_PAGE - 1)) || !bx_access(p, ptr, 8, BX_R | BX_W) ||
        !bx_access(p, sp, remap ? 16 : 8, BX_R)) return 4;
    memcpy(&a, p->ram + ptr, 8);
    n = rounded(n);
    struct bx_entry *e;
    if (remap) {
        memcpy(cur, p->ram + sp, sizeof cur);
        cur[0] = bx_strip(cur[0]);
        cur[1] = bx_strip(cur[1]);
        if ((uint32_t)x[5] != BX_TASK_PORT || !bx_access(p, cur[0], 4, BX_W) ||
            !bx_access(p, cur[1], 4, BX_W) || !valid_span(p, off, n)) return 4;
        prot = max = 3;
        for (size_t i = 0; i < n; i += BX_PAGE) {
            unsigned f = p->pages[(off + i) / BX_PAGE];
            prot &= f;
            if (f & (BX_NOWRITE | BX_X)) max &= ~BX_W;
        }
        e = capture(p, off, n, prot);
        if (!e) return 1;
        off = 0;
    } else {
        memcpy(&prot, p->ram + sp, 4);
        memcpy(&max, p->ram + sp + 4, 4);
        for (e = p->task->fs->entries; e && e->port != (uint32_t)x[5]; e = e->next) {}
        if (!e || off > e->size || n > e->size - off) return 4;
        if ((prot & ~max) || (max & ~e->prot)) return 2;
    }
    int rc = reserve(p, &a, n, flags & 1, flags & 0x4000) ? 3 : 0;
    if (!rc) {
        rc = install(p, e, off, a, n, prot, max, x[7] != 0);
        if (rc) bx_share_reset(p, a, n);
    }
    if (remap) dispose(e);
    if (rc) return rc;
    if (!bx_access(p, ptr, 8, BX_W)) return 1;
    if (remap) {
        if (!bx_access(p, cur[0], 4, BX_W) || !bx_access(p, cur[1], 4, BX_W)) return 1;
        memcpy(p->ram + cur[0], &prot, 4);
        memcpy(p->ram + cur[1], &max, 4);
    }
    memcpy(p->ram + ptr, &a, 8);
    return 0;
}

int bx_share_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    if ((uint32_t)x[0] != BX_TASK_PORT) *out = 4;
    else if (nr == BX_mach_make_memory_entry_64) *out = make_entry(p, x);
    else *out = map_entry(p, x, nr == BX_vm_remap || nr == BX_mach_vm_remap);
    return -1;
}

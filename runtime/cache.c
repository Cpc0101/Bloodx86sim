#define _GNU_SOURCE
#include "loader.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// Only explicitly selected, immutable local caches are mapped. Each file's
// mapping table uses offsets relative to that file. Image names and the
// subcache table are relative to the main cache.
enum { MAX_CACHE_MAPPINGS = 512, MAX_CACHE_IMAGES = 65536 };

struct cache_mapping {
    uint64_t address, size, offset, slide, slide_size;
    uint32_t maxprot, initprot;
};

static uint32_t u32(const uint8_t *b) { uint32_t x; memcpy(&x, b, 4); return x; }
static uint64_t u64(const uint8_t *b) { uint64_t x; memcpy(&x, b, 8); return x; }

static bool range(uint64_t pos, uint64_t n, uint64_t limit) {
    return pos <= limit && n <= limit - pos;
}

static int map_file(struct bx_process *p, int fd, const uint8_t *raw, size_t len,
                    const a64_core_DyldCacheHeader *h, bool main) {
    struct bx_cache *c = &p->loader->cache;
    if (!h->mapping_count || h->mapping_count > MAX_CACHE_MAPPINGS ||
        h->mapping_offset < 104 || !range(h->mapping_offset, 32ull * h->mapping_count, len))
        return -1;
    uint32_t slide_offset = h->mapping_offset >= 320 ? u32(raw + 312) : 0;
    uint32_t slide_count = h->mapping_offset >= 320 ? u32(raw + 316) : 0;
    if (slide_count && (slide_count != h->mapping_count || !range(slide_offset, 56ull * slide_count, len)))
        return -1;
    for (unsigned i = 0; i < h->mapping_count; ++i) {
        const uint8_t *m = raw + h->mapping_offset + i * 32;
        struct cache_mapping map = {u64(m), u64(m + 8), u64(m + 16), 0, 0, u32(m + 24), u32(m + 28)};
        if (slide_count) {
            const uint8_t *detail = raw + slide_offset + i * 56;
            if (memcmp(m, detail, 24)) return -1;
            map.slide = u64(detail + 24);
            map.slide_size = u64(detail + 32);
        } else if (i == 1) {
            map.slide = u64(raw + 56);
            map.slide_size = u64(raw + 64);
        }
        uint64_t addr = map.address, n = map.size;
        uint32_t prot = map.initprot;
        if (!n || ((addr | n | map.offset) & (BX_PAGE - 1)) ||
            addr < bx_library_end(p) || !range(addr, n, p->heap) ||
            !range(map.offset, n, len) || !range(map.slide, map.slide_size, len) ||
            (prot & ~7u) || !(prot & BX_R) || ((prot & map.maxprot) != prot) ||
            ((prot & BX_X) && ((prot & BX_W) || map.slide_size))) return -1;
        for (uint64_t page = addr / BX_PAGE; page < (addr + n) / BX_PAGE; ++page)
            if (p->pages[page]) return -1;
        // MAP_FIXED only replaces our own untouched sparse reservation. The
        // Linux VMA remains NX even when a guest text page is executable.
        void *dest = mmap(p->ram + addr, n, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE,
                          fd, (off_t)map.offset);
        if (dest == MAP_FAILED) return -1;
        if (map.slide_size && bloodx86_cache_slide(raw + map.slide, map.slide_size, dest, n) != 1)
            return -1;
        memset(p->pages + addr / BX_PAGE, prot | BX_PRESENT, n / BX_PAGE);
        if (main && i == 0) {
            if (map.offset || n < 256 || (h->shared_region_start && addr != h->shared_region_start))
                return -1;
            c->start = addr;
        }
        if (addr < c->start) return -1;
        if (addr + n > c->end) c->end = addr + n;
    }
    return 0;
}

static int catalog(struct bx_cache *c, const uint8_t *raw, size_t size,
                   const a64_core_DyldCacheHeader *h) {
    if (h->images_count > MAX_CACHE_IMAGES ||
        !range(h->images_offset, 32ull * h->images_count, size)) return -1;
    c->entries = calloc(h->images_count + 1, sizeof(*c->entries));
    if (!c->entries) return -1;
    size_t total = 0;
    for (unsigned i = 0; i < h->images_count; ++i) {
        const uint8_t *record = raw + h->images_offset + 32 * i;
        uint64_t addr = u64(record);
        uint32_t offset = u32(record + 24);
        if (offset >= size || !addr || (addr & 3)) return -1;
        size_t n = size - offset;
        const char *path = (const char *)raw + offset;
        const char *end = memchr(path, 0, n < PATH_MAX ? n : PATH_MAX);
        if (!end || end == path || (total += end - path + 1) > BX_INDEX_LIMIT) return -1;
        c->entries[i].addr = addr;
        if (!(c->entries[i].path = strdup(path))) return -1;
        ++c->count;
    }
    return 0;
}

static int open_part(struct bx_process *p, const char *path, const uint8_t *uuid, uint64_t delta) {
    int fd = bx_open_cache_file(p, path);
    struct stat st;
    int result = -1;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) ||
        st.st_size < 256 || (uint64_t)st.st_size > BX_CACHE_TOP) goto done;
    size_t len = st.st_size;
    uint8_t *raw = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    if (raw == MAP_FAILED) goto done;
    a64_core_DyldCacheHeader h;
    struct bx_cache *c = &p->loader->cache;
    if (memcmp(raw, "dyld_v1   arm64", 15) || raw[15] ||
        bloodx86_cache_header(raw, len, &h) != 1 || h.mapping_offset > len ||
        (uuid && memcmp(uuid, raw + 88, 16))) goto unmap;
    if (map_file(p, fd, raw, len, &h, !uuid)) goto unmap;
    if (uuid) {
        if (u64(raw + h.mapping_offset) - c->start != delta || c->nparts >= BX_CACHE_PARTS) goto unmap;
        c->parts[c->nparts++] = st;
    } else {
        if (catalog(c, raw, len, &h)) goto unmap;
        memcpy(c->uuid, raw + 88, 16);
        c->identity = st;
        uint32_t off = h.mapping_offset >= 400 ? u32(raw + 392) : 0;
        uint32_t count = h.mapping_offset >= 400 ? u32(raw + 396) : 0;
        size_t stride = h.mapping_offset >= 460 ? 56 : 24;
        if (count > BX_CACHE_PARTS || !range(off, stride * count, len)) goto unmap;
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t *sub = raw + off + stride * i;
            char name[PATH_MAX];
            int n;
            if (stride == 56) {
                const char *suffix = (const char *)sub + 24;
                if (suffix[0] != '.' || !memchr(suffix, 0, 32) || strchr(suffix, '/')) goto unmap;
                n = snprintf(name, sizeof name, "%s%s", path, suffix);
            } else n = snprintf(name, sizeof name, "%s.%u", path, i + 1);
            if (n <= 0 || (size_t)n >= sizeof name || open_part(p, name, sub, u64(sub + 16))) goto unmap;
        }
        if (h.shared_region_size && c->end - c->start > h.shared_region_size) goto unmap;
        for (unsigned i = 0; i < c->count; ++i) {
            uint64_t addr = c->entries[i].addr;
            if (addr < c->start || !range(addr, 32, c->end) || !bx_access(p, addr, 32, BX_R) ||
                u32(p->ram + addr) != 0xfeedfacf || u32(p->ram + addr + 4) != 0x0100000c)
                goto unmap;
        }
    }
    result = 0;
unmap:
    munmap(raw, len);
done:
    if (fd >= 0) close(fd);
    return result;
}

int bx_cache_open(struct bx_process *p, const char *path) {
    if (!path) return 0;
    struct bx_cache *c = &p->loader->cache;
    if (*path != '/' || !(c->path = bx_loader_string(p, path)) || open_part(p, path, NULL, 0)) {
        fprintf(stderr, "blood dyld: missing, invalid or unsupported ARM64 cache %s\n", path);
        return -1;
    }
    if (p->loader->trace)
        fprintf(stderr, "blood dyld: %u cached images at 0x%llx..0x%llx\n", c->count,
                (unsigned long long)c->start, (unsigned long long)c->end);
    return 0;
}

void bx_cache_close(struct bx_cache *c) {
    for (unsigned i = 0; i < c->count; ++i) free(c->entries[i].path);
    free(c->entries);
}

uint64_t bx_cache_find(struct bx_cache *c, const char *name) {
    for (unsigned i = 0; i < c->count; ++i)
        if (!strcmp(name, c->entries[i].path)) return c->entries[i].addr;
    return 0;
}

// A cached image is not a standalone file. Its __LINKEDIT file offset
// must be translated through its own LC_SEGMENT_64, including split caches.
int bx_cache_image(struct bx_process *p, struct bx_image *im) {
    struct bx_cache *c = &p->loader->cache;
    const uint8_t *raw = p->ram + im->base;
    if (u32(raw + 12) != 6) return -1;
    uint32_t count = u32(raw + 16);
    uint64_t size = 32ull + u32(raw + 20);
    if (!count || count > 65536 || size > (16u << 20) || !range(im->base, size, c->end) ||
        !bx_access(p, im->base, size, BX_R | BX_X)) return -1;
    im->info = (x64_jit_MachOInfo){.text = im->base, .slice_size = size};
    im->raw = raw;
    size_t off = 32;
    for (unsigned i = 0; i < count; ++i) {
        if (!range(off, 8, size)) return -1;
        const uint8_t *lc = raw + off;
        uint32_t cmd = u32(lc), n = u32(lc + 4);
        if (n < 8 || (n & 7) || !range(off, n, size)) return -1;
        if (cmd == 25) {
            if (n < 72 || u32(lc + 64) > (n - 72) / 80) return -1;
            uint64_t addr = u64(lc + 24), span = u64(lc + 32);
            if (addr < im->base || !range(addr, span, c->end) || !bx_access(p, addr, span, BX_R))
                return -1;
            if (!strncmp((const char *)lc + 8, "__TEXT", 16)) {
                if (addr != im->base || span < size || im->text_size ||
                    !bx_access(p, addr, span, BX_R | BX_X)) return -1;
                im->text_size = span;
            }
            if (!strncmp((const char *)lc + 8, "__LINKEDIT", 16)) {
                if (im->link_addr) return -1;
                im->link_addr = addr;
                im->link_size = span;
                im->link_offset = u64(lc + 40);
            }
            for (unsigned j = 0; j < u32(lc + 64); ++j) {
                const uint8_t *sec = lc + 72 + j * 80;
                if (u64(sec + 32) < addr || !range(u64(sec + 32) - addr, u64(sec + 40), span))
                    return -1;
            }
            if (addr + span - im->base > im->info.span) im->info.span = addr + span - im->base;
            ++im->info.segments;
        } else if (cmd == 12 || cmd == 32 || cmd == 0x80000018 || cmd == 0x8000001f ||
                   cmd == 0x80000023) ++im->info.dependencies;
        off += n;
    }
    return off == size && im->text_size ? 0 : -1;
}

int bx_cache_call(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_cache *c = &p->loader->cache;
    uint64_t a = bx_strip(p->cpu.x[0]);
    switch (nr) {
    case BX__dyld_get_shared_cache_range: {
        if (a && !bx_access(p, a, 8, BX_W)) return 139;
        uint64_t size = c->end - c->start;
        if (a) memcpy(p->ram + a, &size, 8);
        *out = c->start;
        break;
    }
    case BX__dyld_get_shared_cache_uuid:
        if (!c->start) break;
        if (!bx_access(p, a, 16, BX_W)) return 139;
        memcpy(p->ram + a, c->uuid, 16);
        *out = 1;
        break;
    case BX_dyld_shared_cache_file_path: *out = c->path; break;
    case BX___shared_region_check_np: {
        int err = bx_shared_region(p, a);
        if (err) return bx_errno(p, out, err);
        break;
    }
    default: return 132;
    }
    return -1;
}

int bx_shared_region(struct bx_process *p, uint64_t out) {
    if (!bx_access(p, out, 8, BX_W)) return 14;
    if (!p->loader->cache.start) return 2;
    memcpy(p->ram + out, &p->loader->cache.start, 8);
    return 0;
}

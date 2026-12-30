#define _GNU_SOURCE
#include "loader.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// In addition to the Blood parser's structural checks, bound every host
// pointer dereference to the chosen slice. No host struct casts on disk data.
enum { SEGMENT_64 = 25, LOAD_DYLIB = 12, ID_DYLIB = 13, LAZY_LOAD = 32,
       DYLD_INFO = 34, SYMTAB = 2, ENCRYPTION_INFO = 33, ENCRYPTION_INFO_64 = 44 };
#define LOAD_WEAK UINT32_C(0x80000018)
#define RPATH UINT32_C(0x8000001c)
#define REEXPORT UINT32_C(0x8000001f)
#define LOAD_UPWARD UINT32_C(0x80000023)
#define DYLD_INFO_ONLY UINT32_C(0x80000022)
#define EXPORTS_TRIE UINT32_C(0x80000033)

static uint32_t get32(const uint8_t *data) { uint32_t x; memcpy(&x, data, 4); return x; }
static uint64_t get64(const uint8_t *data) { uint64_t x; memcpy(&x, data, 8); return x; }
static uint64_t round_up(uint64_t n) { return (n + BX_DARWIN_PAGE - 1) & -(uint64_t)BX_DARWIN_PAGE; }

static bool is_dependency(uint32_t cmd) {
    return cmd == LOAD_DYLIB || cmd == LOAD_WEAK || cmd == LAZY_LOAD ||
           cmd == REEXPORT || cmd == LOAD_UPWARD;
}

static bool system_library(const char *s) {
    static const char *const system[] = {
        "/usr/lib/libSystem.B.dylib", "/usr/lib/libSystem.dylib",
        "/usr/lib/system/libsystem_kernel.dylib", "/usr/lib/system/libsystem_pthread.dylib",
        "/usr/lib/system/libsystem_platform.dylib", "/usr/lib/system/libsystem_c.dylib",
        "/usr/lib/system/libdyld.dylib", "/usr/lib/system/libsystem_malloc.dylib"
    };
    for (size_t i = 0; i < sizeof system / sizeof *system; ++i)
        if (!strcmp(s, system[i])) return true;
    return false;
}

uint64_t bx_loader_string(struct bx_process *p, const char *s) {
    size_t n = strlen(s) + 1;
    uint64_t addr = p->loader->pool;
    if (n > p->gateway + BX_DYLD_DATA + BX_IMAGE_POOL - addr) return 0;
    memcpy(p->ram + addr, s, n);
    p->loader->pool += n;
    return addr;
}

// An immutable file snapshot prevents a replaced/truncated file from
// changing a previously validated command or faulting the host in memcpy.
uint8_t *bx_read_image(int fd, struct stat *st) {
    if (fd < 0 || fstat(fd, st) || !S_ISREG(st->st_mode) ||
        st->st_size < 32 || st->st_size > (INT64_C(4) << 30)) return NULL;
    uint8_t *buf = malloc(st->st_size);
    if (!buf) return NULL;
    for (off_t pos = 0; pos < st->st_size;) {
        ssize_t n = pread(fd, buf + pos, st->st_size - pos, pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { free(buf); return NULL; }
        pos += n;
    }
    return buf;
}

static bool same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

bool bx_image_path_conflict(struct bx_process *p, const char *path) {
    struct stat output;
    if (!path || stat(path, &output)) return false;
    struct bx_loader *l = p->loader;
    for (unsigned i = 0; i < l->count; ++i)
        if (!l->images[i].cached && same_file(&l->images[i].identity, &output)) return true;
    struct bx_cache *c = &l->cache;
    if (c->path && same_file(&c->identity, &output)) return true;
    for (unsigned i = 0; i < c->nparts; ++i)
        if (same_file(c->parts + i, &output)) return true;
    return false;
}

static char *canonical(struct bx_process *p, const char *path) {
    if (!p->api) return realpath(path, NULL);
    char *(*darwin_path)(const char *, char *) = bx_symbol(p, "realpath");
    char resolved[PATH_MAX];
    if (darwin_path && darwin_path(path, resolved)) return strdup(resolved);
    return NULL;
}

static int directory_len(const char *path) {
    const char *last = strrchr(path, '/');
    return last ? (int)(last - path) : 0;
}

static bool in_runtime(struct bx_loader *l, const char *path) {
    if (!l->runtime) return false;
    size_t n = strlen(l->runtime);
    return !strncmp(path, l->runtime, n) && path[n] == '/';
}

static bool below_root(struct bx_loader *l, const char *path) {
    if (in_runtime(l, path)) return true;
    const char *exe = l->images[0].path;
    int len = directory_len(exe);
    if (len > 0 && !strncmp(exe, path, len) && path[len] == '/') return true;
    const char *r = l->roots;
    while (r && *r) {
        size_t n = strcspn(r, ":");
        if (n > 1 && *r == '/' && !strncmp(r, path, n) && path[n] == '/') return true;
        r += n;
        if (*r) ++r;
    }
    return false;
}

// Canonicalize before the root check. In the ELF launcher, open the
// canonical path one component at a time without following symlinks,
// including a path component swapped concurrently after realpath.
static int open_dependency(struct bx_process *p, const char *path) {
    if (*path != '/' || !below_root(p->loader, path)) return -1;
    if (p->api) return bx_open_image(p, path);
    return bx_open_canonical(path, O_RDONLY | O_NONBLOCK);
}

int bx_open_canonical(const char *path, int final_flags) {
    if (*path != '/') return -1;
    int dir = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    char part[NAME_MAX + 1];
    const char *s = path + 1;
    while (dir >= 0) {
        size_t n = strcspn(s, "/");
        if (!n || n >= sizeof part) { close(dir); return -1; }
        memcpy(part, s, n);
        part[n] = 0;
        if (!strcmp(part, "..") || !strcmp(part, ".")) { close(dir); return -1; }
        int flags = s[n] ? O_PATH | O_DIRECTORY : final_flags;
        int fd = openat(dir, part, flags | O_CLOEXEC | O_NOFOLLOW);
        close(dir);
        if (!s[n]) return fd;
        dir = fd;
        s += n + 1;
    }
    return -1;
}

int bx_open_cache_file(struct bx_process *p, const char *path) {
    if (!p->loader->runtime) return bx_open_image(p, path);
    // Open every part of the selected runtime cache without following
    // symlinks. A subcache must not redirect the loader into another tree.
    if (!in_runtime(p->loader, path)) return -1;
    if (p->api) {
        // Resolve in the Darwin namespace too. A link to another directory
        // (even an otherwise allowed library root) is not a cache part.
        char *resolved = canonical(p, path);
        bool exact = resolved && !strcmp(resolved, path);
        free(resolved);
        if (!exact) return -1;
    }
    return open_dependency(p, path);
}

static char *expand(struct bx_process *p, struct bx_image *from,
                    const char *path, const char *tail) {
    const char *prefix = NULL;
    if (!strncmp(path, "@loader_path/", 13) || !strcmp(path, "@loader_path")) {
        prefix = from->path;
        path += 12;
    } else if (!strncmp(path, "@executable_path/", 17) || !strcmp(path, "@executable_path")) {
        prefix = p->loader->images->path;
        path += 16;
    } else if (path[0] != '/') {
        if (path[0] == '@') return NULL;
        prefix = from->path;
    }
    char buf[PATH_MAX];
    if (!prefix && p->loader->runtime &&
        (!strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/System/Library/", 16))) {
        int len = snprintf(buf, sizeof buf, "%s%s%s", p->loader->runtime, path, tail);
        if (len < 0 || (size_t)len >= sizeof buf) return NULL;
        char *resolved = canonical(p, buf);
        if (resolved && !in_runtime(p->loader, resolved)) {
            free(resolved);
            return NULL;
        }
        return resolved;
    }
    int n = snprintf(buf, sizeof buf, "%.*s%s%s%s", prefix ? directory_len(prefix) : 0,
                     prefix ? prefix : "", prefix && *path && *path != '/' ? "/" : "", path, tail);
    if (n < 1 || (size_t)n >= sizeof buf) return NULL;
    char *out = canonical(p, buf);
    if (out && !below_root(p->loader, out)) { free(out); return NULL; }
    return out;
}

static char *resolve_path(struct bx_process *p, struct bx_image *from, const char *name) {
    if (!strncmp(name, "@rpath/", 7)) {
        for (struct bx_image *im = from; im; im = im->parent) {
            for (unsigned i = 0; i < im->npaths; ++i) {
                char *path = expand(p, im, im->rpaths[i], name + 6);
                if (path) return path;
            }
        }
    } else {
        char *path = expand(p, from, name, "");
        if (path) return path;
    }
    const char *root = p->loader->roots;
    while (root && *root) {
        size_t n = strcspn(root, ":");
        const char *base = strrchr(name, '/');
        if (*root == '/' && n < PATH_MAX) {
            char buf[PATH_MAX];
            int len = snprintf(buf, sizeof buf, "%.*s/%s", (int)n, root, base ? base + 1 : name);
            if (len > 0 && (size_t)len < sizeof buf) {
                char *path = expand(p, from, buf, "");
                if (path) return path;
            }
        }
        root += n;
        if (*root) ++root;
    }
    return NULL;
}

static int section(struct bx_image *im, const uint8_t *sec) {
    unsigned kind = get32(sec + 64) & 255;
    if (kind != 9 && kind != 10 && kind != 17 && kind != 18 && kind != 19 &&
        kind != 21 && kind != 22) return 0;
    uint64_t preferred = get64(sec + 32), bytes = get64(sec + 40);
    if (!bytes) return 0;
    if (preferred < im->info.text || preferred - im->info.text >= im->info.span ||
        bytes > im->info.span - (preferred - im->info.text)) return -1;
    uint64_t addr = im->base + (preferred - im->info.text);
    unsigned stride = kind == 22 ? 4 : kind == 19 ? 24 : 8;
    if (kind == 17 || kind == 18) {
        uint64_t start = im->tlv_size && im->tlv_start < addr ? im->tlv_start : addr;
        uint64_t end = im->tlv_start + im->tlv_size;
        if (end < addr + bytes) end = addr + bytes;
        im->tlv_start = start;
        im->tlv_size = end - start;
        if (im->tlv_size > BX_TLV_SPACE) return -1;
    } else if (bytes % stride || bytes / stride > BX_SYMBOLS) return -1;
    if (im->nsections >= 1024) return -1;
    void *buf = reallocarray(im->sections, im->nsections + 1, sizeof *im->sections);
    if (!buf) return -1;
    im->sections = buf;
    im->sections[im->nsections++] = (struct bx_section){addr, bytes, kind};
    return 0;
}

static int scan(struct bx_process *p, struct bx_image *im) {
    struct bx_loader *l = p->loader;
    const uint8_t *data = im->raw + im->info.slice_start;
    size_t limit = im->info.slice_size, off = 32;
    uint32_t commands = get32(data + 16);
    const uint8_t *trie = NULL, *symtab = NULL;
    uint32_t bytes = 0;
    if (im->info.dependencies > BX_DEPENDENCIES) return -1;
    im->deps = calloc(im->info.dependencies + 1, sizeof(*im->deps));
    if (!im->deps) return -1;
    for (uint32_t i = 0; i < commands; ++i) {
        if (off > limit || limit - off < 8) return -1;
        const uint8_t *lc = data + off;
        uint32_t cmd = get32(lc), size = get32(lc + 4);
        if (size < 8 || size > limit - off) return -1;
        if (cmd == SEGMENT_64) {
            if (size < 72 || get32(lc + 64) > (size - 72) / 80) return -1;
            for (unsigned j = 0; j < get32(lc + 64); ++j)
                if (section(im, lc + 72 + j * 80)) return -1;
        } else if (!im->index && cmd == 0x1b && size >= 24) {
            memcpy(l->uuid, lc + 8, 16);
        } else if (!im->index && cmd == 0x32 && size >= 24) {
            l->platform = get32(lc + 8);
        } else if (cmd == RPATH || cmd == ID_DYLIB || is_dependency(cmd)) {
            unsigned min = cmd == RPATH ? 12 : 24;
            if (size < min) return -1;
            uint32_t pos = get32(lc + 8);
            if (pos < min || pos >= size || !lc[pos] ||
                !memchr(lc + pos, 0, size - pos < PATH_MAX ? size - pos : PATH_MAX)) return -1;
            if (cmd == RPATH) {
                if (im->npaths == BX_RPATHS ||
                    !(im->rpaths[im->npaths++] = strdup((const char *)lc + pos))) return -1;
            } else if (cmd == ID_DYLIB && (im->id || !(im->id = strdup((const char *)lc + pos))))
                return -1;
        } else if (cmd == EXPORTS_TRIE || cmd == DYLD_INFO || cmd == DYLD_INFO_ONLY) {
            unsigned offset = cmd == EXPORTS_TRIE ? 8 : 40;
            if (size < offset + 8) return -1;
            uint32_t start = get32(lc + offset), n = get32(lc + offset + 4);
            if (n && trie) return -1;
            if (im->cached && n) {
                if (!im->link_addr || start < im->link_offset || start - im->link_offset > im->link_size ||
                    n > im->link_size - (start - im->link_offset)) return -1;
                trie = p->ram + im->link_addr + (start - im->link_offset);
                bytes = n;
            } else if (n) {
                if (start > limit || n > limit - start) return -1;
                trie = data + start;
                bytes = n;
            }
        } else if (cmd == SYMTAB) {
            if (size < 24 || symtab) return -1;
            symtab = lc;
        } else if (cmd == ENCRYPTION_INFO || cmd == ENCRYPTION_INFO_64) {
            if (size < 20 || get32(lc + 16)) return -1;
        }
        off += size;
    }
    if (bx_read_exports(im, trie, bytes, im->cached ? NULL : symtab)) return -1;
    if (!(im->guest_path = bx_loader_string(p, im->path))) return -1;
    im->tlv_offset = l->tlv_used;
    l->tlv_used += round_up(im->tlv_size);
    if (l->tlv_used > BX_TLV_SPACE) return -1;
    if (l->trace) fprintf(stderr, "blood dyld: image %u 0x%llx %s (%u exports)\n",
                          im->index, (unsigned long long)im->base, im->path, im->nexports);
    // Gather rpaths before descending. Registering each image first makes
    // cycles refer to the same mapped object independent of path spelling.
    off = 32;
    unsigned dep = 0;
    for (uint32_t i = 0; i < commands; ++i) {
        const uint8_t *lc = data + off;
        uint32_t cmd = get32(lc);
        off += get32(lc + 4);
        if (!is_dependency(cmd)) continue;
        if (dep >= im->info.dependencies) return -1;
        const char *name = (const char *)lc + get32(lc + 8);
        unsigned before = l->count;
        struct bx_image *lib = bx_load_dylib(p, im, name, false, im->local);
        if (!lib && (cmd != LOAD_WEAK || l->count != before)) {
            fprintf(stderr, "blood dyld: cannot load %s required by %s\n", name, im->path);
            return -1;
        }
        im->deps[dep++] = (struct bx_dependency){lib, cmd == REEXPORT};
    }
    return dep == im->info.dependencies ? 0 : -1;
}

struct bx_image *bx_load_dylib(struct bx_process *p, struct bx_image *from, const char *name,
                               bool no_load, bool local) {
    struct bx_loader *l = p->loader;
    if (system_library(name)) return &l->system;
    if (!strcmp(name, "/usr/lib/libcompression.dylib")) {
        if (no_load && !l->has_compression) return NULL;
        l->has_compression = true;
        return &l->compression;
    }
    if (!strcmp(name, "/usr/lib/libz.1.dylib") || !strcmp(name, "/usr/lib/libz.dylib"))
        return bx_zlib_open(p, no_load);
    for (unsigned i = 0; i < l->count; ++i) {
        struct bx_image *im = l->images + i;
        if (!strcmp(im->path, name) || (im->id && !strcmp(im->id, name))) return im;
    }
    uint64_t cached = bx_cache_find(&l->cache, name);
    if (cached) {
        for (unsigned i = 0; i < l->count; ++i)
            if (l->images[i].base == cached) return l->images + i;
        if (no_load || l->count == BX_IMAGES) return NULL;
        struct bx_image *lib = l->images + l->count;
        *lib = (struct bx_image){.index = l->count, .parent = from, .path = strdup(name),
                                 .cached = true, .local = local, .base = cached};
        ++l->count;
        if (!lib->path || bx_cache_image(p, lib) || scan(p, lib)) return NULL;
        return lib;
    }
    char *path = resolve_path(p, from, name);
    if (!path) return NULL;
    int fd = open_dependency(p, path);
    struct stat st;
    struct bx_image *im = NULL;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 32 ||
        st.st_size > BX_DYLIB_SPACE) goto done;
    uint64_t pending = st.st_size;
    for (unsigned i = 0; i < l->count; ++i) {
        struct bx_image *prior = l->images + i;
        if (same_file(&prior->identity, &st)) { im = prior; goto done; }
        if (i && !prior->cached && prior->raw) pending += prior->identity.st_size;
    }
    if (no_load || l->count == BX_IMAGES || pending > BX_DYLIB_SPACE) goto done;
    im = l->images + l->count;
    *im = (struct bx_image){.index = l->count, .parent = from, .path = path,
                             .base = l->next, .local = local};
    ++l->count;
    path = NULL;
    im->raw = bx_read_image(fd, &im->identity);
    if (!im->raw || bloodx86_dylib_info(im->raw, im->identity.st_size, &im->info) != 1 ||
        im->info.span > bx_library_end(p) - l->next || round_up(im->info.span) > bx_library_end(p) - l->next)
        im = NULL;
    else {
        l->next += round_up(im->info.span);
        if (scan(p, im)) im = NULL;
    }
done:
    free(path);
    if (fd >= 0) close(fd);
    return im;
}

static void free_image(struct bx_image *im) {
    if (im->index && !im->cached) free((void *)im->raw);
    free(im->path);
    free(im->id);
    for (unsigned i = 0; i < im->npaths; ++i) free(im->rpaths[i]);
    for (unsigned i = 0; i < im->nexports; ++i) {
        free(im->exports[i].name);
        free(im->exports[i].alias);
    }
    free(im->deps);
    free(im->exports);
    free(im->sections);
    *im = (struct bx_image){0};
}

void bx_link_rollback(struct bx_process *p, unsigned first) {
    struct bx_loader *l = p->loader;
    if (first >= l->count) return;
    struct bx_image *head = l->images + first;
    for (unsigned i = first; i < l->count; ++i) {
        struct bx_image *im = l->images + i;
        if (im->cached) continue;
        size_t size = l->next - im->base;
        memset(p->pages + im->base / BX_PAGE, 0, size / BX_PAGE);
        madvise(p->ram + im->base, size, MADV_DONTNEED);
        l->next = im->base;
        break;
    }
    l->tlv_used = first ? l->images[first - 1].tlv_offset + round_up(l->images[first - 1].tlv_size) : 0;
    if (head->guest_path) l->pool = head->guest_path;
    while (l->count > first) free_image(l->images + --l->count);
}

int bx_link_group(struct bx_process *p, unsigned first) {
    struct bx_loader *l = p->loader;
    for (unsigned i = first; i < l->count; ++i) {
        struct bx_image *im = l->images + i;
        if (im->cached) continue;
        if (bx_bind_image(p, im)) return -1;
        if (i) free((void *)im->raw);
        im->raw = NULL;
    }
    // Do not call a single constructor if any library failed to link.
    for (unsigned i = first; i < l->count; ++i) {
        struct bx_image *im = l->images + i;
        for (unsigned j = 0; j < im->nsections; ++j) {
            struct bx_section s = im->sections[j];
            if (!bx_access(p, s.addr, s.size, BX_R)) return -1;
            if (s.kind == 17 || s.kind == 18 || s.kind == 19) continue;
            for (uint64_t k = 0; k < s.size; k += s.kind == 22 ? 4 : 8) {
                const uint8_t *item = p->ram + s.addr + k;
                uint64_t addr = s.kind == 22 ? im->base + get32(item) : get64(item);
                if ((addr & 3) || !bx_access(p, addr, 4, BX_X)) return -1;
            }
        }
    }
    return 0;
}

// Resolve only explicitly requested guest dylibs. Use the same allowed
// roots, cache identities and fixup validation as an LC_LOAD_DYLIB.
static int preload(struct bx_process *p, const char *list) {
    struct bx_loader *l = p->loader;
    while (list) {
        size_t n = strcspn(list, ":");
        char name[PATH_MAX];
        if (!n || n >= sizeof name || l->npreload == BX_IMAGES) return -1;
        memcpy(name, list, n);
        name[n] = 0;
        struct bx_image *im = bx_load_dylib(p, l->images, name, false, false);
        if (!im || im == l->images) {
            fprintf(stderr, "blood dyld: cannot load guest dylib %s\n", name);
            return -1;
        }
        // libSystem reexports these optional SDK-free libraries. Never
        // resolve them from anywhere except the explicit guest preloads.
        if (im->id && (!strcmp(im->id, "/usr/lib/system/libsystem_blocks.dylib") ||
                       !strcmp(im->id, "/usr/lib/system/libunwind.dylib") ||
                       !strcmp(im->id, "/usr/lib/system/libxpc.dylib"))) {
            struct bx_image *sys = &l->system;
            unsigned n = sys->info.dependencies;
            bool found = false;
            for (unsigned i = 0; i < n; ++i) {
                struct bx_image *old = sys->deps[i].target;
                if (strcmp(old->id, im->id)) continue;
                if (old != im) return -1;
                found = true;
            }
            if (!found) {
                struct bx_dependency *deps = reallocarray(sys->deps, n + 1, sizeof *deps);
                if (!deps) return -1;
                sys->deps = deps;
                sys->deps[n] = (struct bx_dependency){im, true};
                sys->info.dependencies = n + 1;
            }
        }
        l->preload[l->npreload++] = im;
        list = list[n] ? list + n + 1 : NULL;
    }
    return 0;
}

int bx_link(struct bx_process *p, const uint8_t *raw, const struct stat *st,
            const x64_jit_MachOInfo *info, const char *path, char **env) {
    struct bx_loader *l = p->loader = calloc(1, sizeof *l);
    if (!l) return -1;
    const char *roots = bx_env(env, "BLOODX86SIM_LIBRARY_PATH");
    if (roots && !(l->roots = strdup(roots))) return -1;
    l->tmpdir = bx_env(env, "TMPDIR");
    l->model = bx_env(env, "SIMULATOR_MODEL_IDENTIFIER");
    l->build = bx_env(env, "SIMULATOR_RUNTIME_BUILD_VERSION");
    l->trace = bx_env(env, "BLOODX86SIM_DYLD_TRACE") != NULL;
    l->pool = p->gateway + BX_DYLD_DATA;
    l->next = l->pool + BX_IMAGE_POOL;
    memset(p->pages + l->pool / BX_PAGE, BX_R, BX_IMAGE_POOL / BX_PAGE);
    const char *cache = bx_env(env, "BLOODX86SIM_DYLD_CACHE");
    const char *runtime = bx_env(env, "BLOODX86SIM_RUNTIME_ROOT");
    char cache_path[PATH_MAX];
    if (runtime) {
        if (cache || !*runtime || !(l->runtime = canonical(p, runtime)) ||
            l->runtime[0] != '/' || !strcmp(l->runtime, "/")) {
            fputs("blood dyld: expected a RuntimeRoot without --dyld-cache\n", stderr);
            return -1;
        }
        int n = snprintf(cache_path, sizeof cache_path,
                         "%s/System/Library/Caches/com.apple.dyld/dyld_sim_shared_cache_arm64",
                         l->runtime);
        if (n < 0 || (size_t)n >= sizeof cache_path) return -1;
        cache = cache_path;
    }
    if (bx_system_image(p) || bx_cache_open(p, cache)) return -1;
    l->count = 1;
    struct bx_image *exe = l->images;
    *exe = (struct bx_image){.info = *info, .base = info->text, .raw = raw, .identity = *st,
                              .path = canonical(p, path)};
    if (!exe->path) exe->path = strdup(path);
    if (!exe->path || scan(p, exe) ||
        (!p->launch_proxy && preload(p, bx_env(env, "BLOODX86SIM_LOAD_DYLIB"))) ||
        bx_link_group(p, 0)) return -2;
    return 1;
}

void bx_loader_close(struct bx_process *p) {
    struct bx_loader *l = p->loader;
    if (!l) return;
    while (l->count) free_image(l->images + --l->count);
    free_image(&l->system);
    free_image(&l->compression);
    free_image(&l->zlib);
    bx_zlib_close(l);
    bx_cache_close(&l->cache);
    free(l->roots);
    free(l->runtime);
    bx_free_exits(&l->exits);
    free(l);
    p->loader = NULL;
}

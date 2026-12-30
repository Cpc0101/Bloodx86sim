#ifndef BX_LOADER_H
#define BX_LOADER_H
#include "internal.h"
#include <sys/stat.h>

// Host metadata is never guest addressable. The sparse arena after the
// gateway is split into a read-only string pool and append-only images.
enum { BX_IMAGE_SLOTS = BX_IMAGES + 3, BX_CACHE_PARTS = 128, BX_DEPENDENCIES = 256, BX_RPATHS = 64,
       BX_IMAGE_POOL = 1 << 20, BX_DYLIB_SPACE = 1 << 30,
       BX_DYLD_DATA = 2 * BX_DARWIN_PAGE, BX_EXIT_LIMIT = 4096,
       BX_SYMBOLS = 65536, BX_INDEX_LIMIT = 16 << 20,
       BX_REEXPORT = 8, BX_WEAK = 4, BX_TLV = 1 };

#define BX_CACHE_TOP (UINT64_C(32) << 30)
static inline uint64_t bx_library_end(const struct bx_process *p) {
    return p->gateway + BX_DYLD_DATA + BX_IMAGE_POOL + BX_DYLIB_SPACE;
}

struct bx_cache {
    uint64_t start, end, path;
    struct stat identity, parts[BX_CACHE_PARTS];
    unsigned nparts;
    uint8_t uuid[16];
    unsigned count;
    struct bx_cache_entry { uint64_t addr; char *path; } *entries;
};

struct bx_export {
    char *name, *alias;
    uint64_t address, guest_name;
    uint32_t flags;
};

struct bx_section {
    uint64_t addr, size;
    unsigned kind;
};

struct bx_dependency {
    struct bx_image *target;
    bool reexport;
};

struct bx_image {
    x64_jit_MachOInfo info;
    uint64_t base, guest_path, tlv_start, tlv_size, tlv_offset;
    struct stat identity;
    const uint8_t *raw;
    char *path, *id;
    char *rpaths[BX_RPATHS];
    struct bx_image *parent;
    struct bx_dependency *deps;
    struct bx_export *exports;
    struct bx_section *sections;
    unsigned name_bytes, npaths, nexports, nsections, index, handles, state;
    uint64_t text_size, link_addr, link_offset, link_size;
    bool local, cached;
};

struct bx_destructor {
    struct bx_destructor *next;
    uint64_t fn, arg, image;
};

// Trusted launch inputs live for the duration of a64_host_main. Guest exec
// can reuse these bytes but cannot provide loader options or native paths.
struct bx_origin {
    const uint8_t *raw;
    const struct stat *identity;
    const x64_jit_MachOInfo *info;
    char **env;
    const char *path;
};

struct bx_loader {
    struct bx_image system, zlib, compression, images[BX_IMAGES];
    bool has_compression;
    struct bx_zlib *z;
    struct bx_cache cache;
    unsigned count, nexits;
    struct bx_image *preload[BX_IMAGES];
    unsigned npreload;
    uint64_t next, pool, tlv_used, args[4], add_callback[32];
    unsigned ncallbacks;
    struct bx_destructor *exits;
    char *roots, *runtime;
    const char *model, *build, *tmpdir;
    uint8_t uuid[16];
    uint32_t platform;
    bool trace;
};

struct bx_image *bx_image_for_pc(struct bx_loader *, uint64_t);
int bx_open_canonical(const char *, int);
int bx_bundle_begin(struct bx_process *, char **, const char *);
int bx_cache_open(struct bx_process *, const char *);
int bx_open_cache_file(struct bx_process *, const char *);
void bx_cache_close(struct bx_cache *);
uint64_t bx_cache_find(struct bx_cache *, const char *);
int bx_cache_image(struct bx_process *, struct bx_image *);
int bx_cache_call(struct bx_process *, enum call, uint64_t *);
struct bx_image *bx_zlib_open(struct bx_process *, bool);
void bx_zlib_close(struct bx_loader *);
int bx_codec_call(struct bx_process *, enum call, uint64_t *);
int bx_zlib_call(struct bx_process *, enum call, uint64_t *);
int bx_add_export(struct bx_image *, const char *, uint64_t, unsigned, const char *);
int bx_read_exports(struct bx_image *, const uint8_t *, size_t, const uint8_t *);
void bx_sort_exports(struct bx_image *);
uint64_t bx_lookup(struct bx_loader *, struct bx_image *, const char *, bool);
int bx_bind_image(struct bx_process *, struct bx_image *);
int bx_system_image(struct bx_process *);
uint64_t bx_loader_string(struct bx_process *, const char *);
struct bx_image *bx_load_dylib(struct bx_process *, struct bx_image *, const char *, bool, bool);
int bx_link_group(struct bx_process *, unsigned);
void bx_link_rollback(struct bx_process *, unsigned);
int bx_init_group(struct bx_process *, unsigned);
void bx_free_exits(struct bx_destructor **);

#endif

#define _GNU_SOURCE
#include "loader.h"
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static uint64_t round_page(uint64_t n) {
    return (n + BX_DARWIN_PAGE - 1) & ~(uint64_t)(BX_DARWIN_PAGE - 1);
}

bool bx_access(const struct bx_process *p, uint64_t addr, uint64_t len, unsigned prot) {
    if (!len) return true;
    if (addr >= p->size || len > p->size - addr) return false;
    for (uint64_t i = addr / BX_PAGE; i <= (addr + len - 1) / BX_PAGE; ++i)
        if ((p->pages[i] & prot) != prot) return false;
    return true;
}

static void map_pages(struct bx_process *p, uint64_t start, uint64_t size, int flags) {
    memset(p->pages + start / BX_PAGE, flags, size / BX_PAGE);
}

int bx_map_image(struct bx_process *p, const uint8_t *raw, const struct stat *st,
                 const x64_jit_MachOInfo *info, const char *path, char **env) {
    // Keep link-time addresses. The low 4 GiB of a typical MH_EXECUTE
    // cost no data pages and carry no guest access permissions.
    if (info->text < BX_DARWIN_PAGE || info->text > (UINT64_C(16) << 30) ||
        info->span > (UINT64_C(1) << 30) || (info->text & (BX_PAGE - 1)))
        return -1;
    p->gateway = round_page(info->text + info->span) + BX_DARWIN_PAGE;
    // Reserve the same sparse window with or without a dyld cache. An
    // explicit guest address is always an offset here, never a Linux VA.
    p->heap = BX_CACHE_TOP;
    p->heap_end = p->heap + BX_HEAP;
    // An unmapped guard separates each lazy guest TLS and stack region.
    p->stack = p->heap_end + (uint64_t)BX_THREADS * BX_THREAD_STRIDE + BX_DARWIN_PAGE;
    p->stack_size = BX_STACK;
    p->size = p->stack + BX_STACK;
    uint8_t *ram = mmap(NULL, p->size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (ram == MAP_FAILED) return -1;
    p->ram = ram;
    p->pages = calloc(p->size / BX_PAGE, 1);
    if (!p->pages) return -1;
    int rc = bx_link(p, raw, st, info, path, env);
    if (rc == -2) return rc;
    if (rc != 1 || !bx_access(p, info->entry, 4, BX_X)) return -1;
    p->cpu.pc = info->entry;
    map_pages(p, p->stack, BX_STACK, BX_R | BX_W | BX_PRESENT);
    return 0;
}

void bx_unmap(struct bx_process *p) {
    bx_loader_close(p);
    if (p->ram) munmap(p->ram, p->size);
    free(p->pages);
    p->ram = p->pages = NULL;
}

// First-fit allocations and aliases belong to the heap. Fixed anonymous
// allocations can also occupy free space above the dynamic loader. Keep
// them out of every cache mapping, hole, stack and pending dylib slot.
int bx_vm_trap(struct bx_process *p, uint64_t nr, const uint64_t *args, uint64_t *ret) {
    uint64_t addr = bx_strip(args[0]);
    if (args[1] == 0 || args[1] > BX_HEAP) return 22;
    uint64_t size = round_page(args[1]);
    uint32_t prot = (uint32_t)args[2];
    if (nr == 74 || nr == 197) {
        if ((prot & ~7u) || (prot & (BX_W | BX_X)) == (BX_W | BX_X)) return 13;
    }
    if (nr == 197) { // mmap, MAP_ANON
        uint32_t flags = args[3];
        if (!(flags & 0x1000)) return bx_file_mapping(p, args, ret);
        if (flags & 1) return 45; // ENOTSUP
        if (!(flags & 0x10)) { // first fit, reuse a released extent
            uint64_t free_len = 0;
            addr = p->heap;
            for (uint64_t pos = p->heap; pos < p->heap_end; pos += BX_DARWIN_PAGE) {
                bool used = false;
                for (size_t i = 0; i < BX_DARWIN_PAGE; i += BX_PAGE)
                    used |= p->pages[(pos + i) / BX_PAGE] != 0;
                if (used) {
                    addr = pos + BX_DARWIN_PAGE;
                    free_len = 0;
                } else if ((free_len += BX_DARWIN_PAGE) == size) break;
            }
            if (free_len < size) return 12;
        }
    }
    if ((addr & (BX_DARWIN_PAGE - 1)) || addr >= p->heap_end || size > p->heap_end - addr)
        return 22;
    bool fixed = addr < p->heap;
    if (fixed) {
        const struct bx_cache *cache = &p->loader->cache;
        if (addr < bx_library_end(p) || size > p->heap - addr ||
            (addr < cache->end && addr + size > cache->start)) return 22;
    }
    uint64_t replaced = 0;
    bool executable = false, alias = false;
    for (uint64_t i = addr / BX_PAGE; i < (addr + size) / BX_PAGE; ++i) {
        if (p->pages[i] & BX_MANAGED) return 13;
        if (fixed && p->pages[i]) replaced += BX_PAGE;
        if (p->pages[i] & BX_X) executable = true;
        if (p->pages[i] & BX_ALIAS) alias = true;
        if (nr == 74 && (p->pages[i] & BX_NOWRITE) && (prot & BX_W)) return 13;
    }
    if (fixed && nr == 197 && size - replaced > BX_HEAP - p->task->fixed_bytes) return 12;
    // Invalidate translated code before any previously executable location
    // can be modified, discarded, or reused at the same guest address.
    if (nr == 75) {
        if (!bx_access(p, addr, size, BX_PRESENT)) return 12;
        if (prot == 4 || prot == 5) {
            if (alias || executable || !bx_access(p, addr, size, BX_W)) return 13;
            return madvise(p->ram + addr, size, MADV_DONTNEED) ? 12 : 0;
        }
        return prot <= 3 ? 0 : 22;
    }
    if (executable && bloodx86_engine_invalidate(p->engine) != 1) return 12;
    if (nr == 74) {
        if (alias && (prot & BX_X)) return 13;
        if (!bx_access(p, addr, size, BX_PRESENT)) return 12;
        for (uint64_t i = addr / BX_PAGE; i < (addr + size) / BX_PAGE; ++i)
            p->pages[i] = (p->pages[i] & ~7u) | prot;
    } else {
        if (alias ? bx_share_reset(p, addr, size) : madvise(p->ram + addr, size, MADV_DONTNEED))
            return 12;
        map_pages(p, addr, size, nr == 73 ? 0 : (BX_PRESENT | prot));
        if (fixed) p->task->fixed_bytes = p->task->fixed_bytes - replaced + (nr == 73 ? 0 : size);
    }
    *ret = nr == 197 ? addr : 0;
    return 0;
}

const char *bx_env(char **env, const char *key) {
    size_t n = strlen(key);
    for (char **e = env; e && *e; ++e)
        if (!strncmp(*e, key, n) && (*e)[n] == '=') return *e + n + 1;
    return NULL;
}

static const char *guest_env(char **env, const char *str) {
    static const char prefix[] = "X86SIM_A64_GENV_";
    if (!strncmp(str, prefix, sizeof(prefix) - 1)) return str + sizeof(prefix) - 1;
    if (!strncmp(str, "X86SIM_A64_DYLD_", 16)) str += 11;
    else if (!strncmp(str, "X86SIM_A64_", 11) || !strncmp(str, "BLOODX86SIM_", 12))
        return NULL;
    const char *separator = strchr(str, '=');
    if (!separator) return NULL;
    size_t n = (size_t)(separator - str) + 1;
    for (char **e = env; e && *e; ++e)
        if (!strncmp(*e, prefix, sizeof(prefix) - 1) &&
            !strncmp(*e + sizeof(prefix) - 1, str, n)) return NULL;
    return str;
}

static int push_string(struct bx_process *p, const char *s, uint64_t *slot) {
    size_t n = strlen(s) + 1;
    if (n > p->cpu.sp - p->stack - BX_DARWIN_PAGE) return -1;
    p->cpu.sp -= n;
    memcpy(p->ram + p->cpu.sp, s, n);
    *slot = p->cpu.sp;
    return 0;
}

int bx_stack(struct bx_process *p, int argc, char **argv, char **env, const char *path, bool host_env) {
    size_t envc = 0;
    for (char **e = env; e && *e; ++e) {
        if (envc == 65536) return -1;
        ++envc;
    }
    if (argc < 1 || argc > 65536) return -1;
    size_t slots = (size_t)argc + envc + 4; // argv/envp sentinels + two apple entries
    p->cpu.sp = (p->size - slots * sizeof(uint64_t)) & ~UINT64_C(15);
    uint64_t vector = p->cpu.sp;
    uint64_t *table = (uint64_t *)(p->ram + vector);
    p->cpu.x[0] = argc;
    p->cpu.x[1] = vector;
    for (int i = 0; i < argc; ++i)
        if (!argv[i] || push_string(p, argv[i], table++)) return -1;
    *table++ = 0;
    p->cpu.x[2] = (uint8_t *)table - p->ram;
    for (char **e = env; e && *e; ++e) {
        const char *s = host_env ? guest_env(env, *e) : *e;
        if (s && push_string(p, s, table++)) return -1;
    }
    *table++ = 0;
    p->cpu.x[3] = (uint8_t *)table - p->ram;
    // Never copy the host's elf_calls pointer into a guest vector.
    static const char key[] = "executable_path=";
    size_t size = sizeof(key) + strlen(path);
    if (size > p->cpu.sp - p->stack - BX_DARWIN_PAGE) return -1;
    p->cpu.sp -= size;
    memcpy(p->ram + p->cpu.sp, key, sizeof(key) - 1);
    memcpy(p->ram + p->cpu.sp + sizeof(key) - 1, path, strlen(path) + 1);
    *table++ = p->cpu.sp;
    *table = 0;
    p->cpu.sp &= ~UINT64_C(15);
    return 0;
}

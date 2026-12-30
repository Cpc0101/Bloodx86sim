#define _GNU_SOURCE
#include "loader.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ERROR_OFFSET = 8192, ERROR_LENGTH = 1024, VARIABLES = 56 };

struct bx_image *bx_image_for_pc(struct bx_loader *l, uint64_t pc) {
    for (unsigned i = 0; i < l->count; ++i) {
        struct bx_image *im = l->images + i;
        uint64_t span = im->cached ? im->text_size : im->info.span;
        if (pc >= im->base && pc - im->base < span) return im;
    }
    if (pc >= l->compression.base && pc - l->compression.base < 8 * l->compression.nexports)
        return l->has_compression ? &l->compression : NULL;
    if (pc >= l->zlib.base && pc < l->zlib.base + 8 * l->zlib.nexports) return l->z ? &l->zlib : NULL;
    if (pc >= l->system.base && pc - l->system.base < BX_DYLD_DATA) return &l->system;
    return NULL;
}

static int register_exit(struct bx_process *p, bool tls, uint64_t fn, uint64_t arg, uint64_t image) {
    unsigned *count = tls ? &p->ntlv_exits : &p->loader->nexits;
    if (*count >= BX_EXIT_LIMIT || (fn & 3) || !bx_access(p, fn, 4, BX_X)) return -1;
    struct bx_destructor **list = tls ? &p->tlv_exits : &p->loader->exits;
    struct bx_destructor *d = malloc(sizeof *d);
    if (!d) return -1;
    *d = (struct bx_destructor){*list, fn, arg, image};
    *list = d;
    ++*count;
    return 0;
}

void bx_free_exits(struct bx_destructor **head) {
    while (*head) {
        struct bx_destructor *d = *head;
        *head = d->next;
        free(d);
    }
}

static int finalize(struct bx_process *p, bool tls, uint64_t image) {
    unsigned *count = tls ? &p->ntlv_exits : &p->loader->nexits;
    struct bx_destructor **head = tls ? &p->tlv_exits : &p->loader->exits;
    for (unsigned n = 0; n < BX_EXIT_LIMIT; ++n) {
        struct bx_destructor **slot = head;
        while (*slot && image && (*slot)->image != image) slot = &(*slot)->next;
        if (!*slot) return -1;
        struct bx_destructor *d = *slot;
        *slot = d->next;
        --*count;
        uint64_t result;
        int code = bx_callback(p, d->fn, d->arg, 0, &result);
        free(d);
        if (code >= 0) return code;
    }
    return *head ? 134 : -1;
}

int bx_tls_end(struct bx_process *p) { return finalize(p, true, 0); }

int bx_finish(struct bx_process *p, int status) {
    if (p->task->stopping || p->thread_exit ||
        (p->cpu.exit_reason != BX_HALT && !p->task->normal_exit)) return status;
    p->task->normal_exit = false;
    int code = bx_tls_end(p);
    if (code < 0) code = finalize(p, false, 0);
    return code < 0 ? status : code;
}

static int call_initializers(struct bx_process *p, struct bx_image *im, bool tls) {
    struct bx_loader *l = p->loader;
    for (unsigned i = 0; i < im->nsections; ++i) {
        struct bx_section s = im->sections[i];
        if (tls ? s.kind != 21 : (s.kind != 9 && s.kind != 10 && s.kind != 22)) continue;
        for (uint64_t k = 0; k < s.size; k += s.kind == 22 ? 4 : 8) {
            uint64_t fn = 0;
            memcpy(&fn, p->ram + s.addr + k, s.kind == 22 ? 4 : 8);
            if (s.kind == 22) fn += im->base;
            if (s.kind == 10) {
                if (register_exit(p, false, fn, 0, im->base)) return 126;
                continue;
            }
            uint64_t saved[3], result;
            memcpy(saved, p->cpu.x + 2, sizeof saved);
            p->cpu.x[2] = l->args[2];
            p->cpu.x[3] = l->args[3];
            p->cpu.x[4] = p->gateway + BX_DARWIN_PAGE + VARIABLES;
            int code = bx_callback(p, fn, l->args[0], l->args[1], &result);
            if (code >= 0) return code;
            memcpy(p->cpu.x + 2, saved, sizeof saved);
        }
    }
    return -1;
}

static int init_image(struct bx_process *p, struct bx_image *im) {
    if (!im || im->state) return -1;
    im->state = 1;
    for (unsigned i = 0; i < im->info.dependencies; ++i) {
        int code = init_image(p, im->deps[i].target);
        if (code >= 0) return code;
    }
    int code = call_initializers(p, im, false);
    im->state = 2;
    return code;
}

int bx_init_group(struct bx_process *p, unsigned first) {
    struct bx_loader *l = p->loader;
    unsigned count = l->count;
    if (!first) {
        uint64_t data = p->gateway + BX_DARWIN_PAGE, argv = p->cpu.x[1];
        memcpy(l->args, p->cpu.x, sizeof l->args);
        uint64_t argv0;
        memcpy(&argv0, p->ram + argv, 8);
        const char *name = bx_string(p, argv0, SIZE_MAX);
        if (!name) return 126;
        const char *slash = strrchr(name, '/');
        uint64_t vars[] = {
            l->images->base, data + 96, data + 104, data + 112, data + 120,
            l->args[0], argv, l->args[2], argv0 + (slash ? slash + 1 - name : 0)
        };
        memcpy(p->ram + data + VARIABLES, vars, sizeof vars);
    }
    unsigned callbacks = l->ncallbacks;
    for (unsigned i = first; i < count; ++i) {
        struct bx_image *im = l->images + i;
        for (unsigned j = 0; j < callbacks; ++j) {
            uint64_t result;
            int code = bx_callback(p, l->add_callback[j], im->base, im->base - im->info.text, &result);
            if (code >= 0) return code;
        }
    }
    if (!first) {
        for (unsigned i = 0; i < l->npreload; ++i) {
            int code = init_image(p, l->preload[i]);
            if (code >= 0) return code;
        }
    }
    for (unsigned i = first; i < count; ++i) {
        int code = init_image(p, l->images + i);
        if (code >= 0) return code;
    }
    return -1;
}

// Mach-O TLV descriptors are three words: thunk, key, offset. Keep the key
// in host metadata and derive the owning image from the descriptor itself.
// Copies are per-thread, outside malloc's arena, and protected by a guard.
static int bootstrap(struct bx_process *p, uint64_t desc, uint64_t *out) {
    struct bx_image *im = bx_image_for_pc(p->loader, desc);
    if (!im || !im->tlv_size) return 139;
    for (unsigned i = 0; i < im->nsections; ++i) {
        struct bx_section s = im->sections[i];
        if (s.kind != 19 || desc < s.addr || desc - s.addr >= s.size || (desc - s.addr) % 24)
            continue;
        uint64_t offset;
        memcpy(&offset, p->ram + desc + 16, 8);
        if (offset >= im->tlv_size) return 139;
        uint64_t base = p->tls + BX_DARWIN_PAGE + im->tlv_offset;
        if (!p->tlv_ready[im->index]) {
            size_t bytes = (im->tlv_size + BX_DARWIN_PAGE - 1) & -(uint64_t)BX_DARWIN_PAGE;
            memset(p->pages + base / BX_PAGE, BX_R | BX_W | BX_PRESENT, bytes / BX_PAGE);
            // Copy only initialized sections. Preserve zero-fill and padding.
            for (unsigned j = 0; j < im->nsections; ++j) {
                struct bx_section t = im->sections[j];
                if (t.kind == 17)
                    memcpy(p->ram + base + (t.addr - im->tlv_start), p->ram + t.addr, t.size);
            }
            p->tlv_ready[im->index] = true;
            int code = call_initializers(p, im, true);
            if (code >= 0) return code;
        }
        *out = base + offset;
        return -1;
    }
    return 139;
}

static void error(struct bx_process *p, const char *msg, const char *name) {
    snprintf((char *)p->ram + p->tls + ERROR_OFFSET, ERROR_LENGTH, "%s %s", msg, name);
    p->dl_error = true;
}

static struct bx_image *handle_image(struct bx_loader *l, uint64_t addr) {
    struct bx_image *im = bx_image_for_pc(l, addr);
    return im && im->base == addr && im->handles ? im : NULL;
}

static int dl_open(struct bx_process *p, uint64_t path, unsigned flags, uint64_t *out) {
    struct bx_loader *l = p->loader;
    if (!path) { *out = flags & 0x100 ? -5ull : -2ull; return -1; }
    const char *name = bx_string(p, path, PATH_MAX);
    if (!name) return 139;
    unsigned first = l->count;
    struct bx_image *from = bx_image_for_pc(l, p->cpu.x[30]);
    if (!from || from == &l->system) from = l->images;
    struct bx_image *im = bx_load_dylib(p, from, name, flags & 0x10, flags & 4);
    if (!im || im->handles == UINT_MAX || bx_link_group(p, first)) {
        bx_link_rollback(p, first);
        error(p, "dlopen failed for", name);
        return -1;
    }
    if (flags & 8) im->local = false;
    ++im->handles;
    *out = im->base;
    return bx_init_group(p, first);
}

static int dl_symbol(struct bx_process *p, uint64_t handle, uint64_t sym, uint64_t *out) {
    struct bx_loader *l = p->loader;
    const char *name = bx_string(p, sym, 4095);
    if (!name) return 139;
    char buf[4096] = "_";
    memcpy(buf + 1, name, strlen(name) + 1);
    if (handle == -2ull) *out = bx_lookup(l, NULL, buf, false);
    else if (handle == -5ull) *out = bx_lookup(l, l->images, buf, false);
    else if (handle == -1ull || handle == -3ull) {
        struct bx_image *caller = bx_image_for_pc(l, p->cpu.x[30]);
        if (caller && handle == -3ull) *out = bx_lookup(l, caller, buf, true);
        else if (caller) {
            for (unsigned i = caller->index + 1; !*out && i < l->count; ++i)
                *out = bx_lookup(l, l->images + i, buf, false);
            if (!*out) *out = bx_lookup(l, &l->system, buf, false);
        }
    } else {
        struct bx_image *im = handle_image(l, handle);
        if (im) *out = bx_lookup(l, im, buf, true);
    }
    if (!*out) error(p, "dlsym failed for", name);
    return -1;
}

static int dl_address(struct bx_process *p, uint64_t pc, uint64_t ptr, uint64_t *out) {
    struct bx_image *im = bx_image_for_pc(p->loader, pc);
    if (!im || !bx_access(p, pc, 1, BX_R)) return -1;
    if (!bx_access(p, ptr, 32, BX_W)) return 139;
    struct bx_export *best = NULL;
    for (unsigned i = 0; i < im->nexports; ++i) {
        struct bx_export *e = im->exports + i;
        if (e->address > pc || e->address < im->base || (e->flags & BX_REEXPORT)) continue;
        if (!best || best->address < e->address) best = e;
    }
    if (best && !best->guest_name)
        best->guest_name = bx_loader_string(p, best->name + (best->name[0] == '_'));
    uint64_t info[] = {im->guest_path, im->base, best ? best->guest_name : 0, best ? best->address : 0};
    memcpy(p->ram + ptr, info, sizeof info);
    *out = 1;
    return -1;
}

int bx_dyld_call(struct bx_process *p, enum call nr, uint64_t *out) {
    struct bx_loader *l = p->loader;
    uint64_t *x = p->cpu.x, a = bx_strip(x[0]), b = bx_strip(x[1]);
    uint64_t data = p->gateway + BX_DARWIN_PAGE;
    struct bx_image *im = a < l->count ? l->images + a : NULL;
    switch (nr) {
    case BX__dyld_image_count: *out = l->count; break;
    case BX__dyld_get_image_header: *out = im ? im->base : 0; break;
    case BX__dyld_get_image_name: *out = im ? im->guest_path : 0; break;
    case BX__dyld_get_image_vmaddr_slide: *out = im ? im->base - im->info.text : 0; break;
    case BX__dyld_register_func_for_add_image: {
        if (l->ncallbacks >= 32 || (a & 3) || !bx_access(p, a, 4, BX_X)) return 139;
        l->add_callback[l->ncallbacks++] = a;
        unsigned count = l->count;
        for (unsigned i = 0; i < count; ++i) {
            im = l->images + i;
            uint64_t result;
            int code = bx_callback(p, a, im->base, im->base - im->info.text, &result);
            if (code >= 0) return code;
        }
        break;
    }
    case BX__NSGetExecutablePath: {
        const char *name = bx_string(p, l->images->guest_path, 4096);
        if (!name) return 139;
        uint32_t have, need = strlen(name) + 1;
        if (!bx_access(p, b, 4, BX_R | BX_W)) return 139;
        memcpy(&have, p->ram + b, 4);
        if (have < need) { memcpy(p->ram + b, &need, 4); *out = UINT32_MAX; }
        else {
            if (!bx_access(p, a, need, BX_W)) return 139;
            memmove(p->ram + a, name, need);
        }
        break;
    }
    case BX__NSGetArgc: *out = data + 96; break;
    case BX__NSGetArgv: *out = data + 104; break;
    case BX__NSGetEnviron: *out = data + 112; break;
    case BX__NSGetProgname: *out = data + 120; break;
    case BX_getprogname: memcpy(out, p->ram + data + 120, 8); break;
    case BX_dlopen: return dl_open(p, a, b, out);
    case BX_dlsym: return dl_symbol(p, x[0], b, out);
    case BX_dladdr: return dl_address(p, a, b, out);
    case BX_dlclose:
        if (x[0] == -2ull || x[0] == -5ull) break;
        im = handle_image(l, a);
        if (im) --im->handles; // Retain guest mappings until process exit.
        else { *out = UINT32_MAX; error(p, "invalid dlclose handle", ""); }
        break;
    case BX_dlerror:
        if (p->dl_error) *out = p->tls + ERROR_OFFSET;
        p->dl_error = false;
        break;
    case BX__tlv_bootstrap: return bootstrap(p, a, out);
    case BX__tlv_atexit:
        if (register_exit(p, true, a, x[1], 0)) return 134;
        break;
    case BX_atexit: case BX___cxa_atexit:
        if (register_exit(p, false, a, nr == BX_atexit ? 0 : x[1], nr == BX_atexit ? 0 : x[2]))
            *out = UINT32_MAX;
        break;
    case BX___cxa_finalize: return finalize(p, false, a);
    case BX__exit: return x[0] & 255;
    default: return 132;
    }
    return -1;
}

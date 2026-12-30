// The Darwin attr and file-actions handles are opaque pointers stored in
// guest memory. Never accept a guest pointer as a host object. Recheck all
// opcodes, sizes, descriptor indices and flags at the point of use.
#define _GNU_SOURCE
#include "spawn.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
enum { ATTR = 0x42584154, ACTIONS = 0x42584143, PATH_BYTES = 64 << 10,
       SUPPORTED = BX_SPAWN_DEF | BX_SPAWN_MASK | BX_SPAWN_EXEC | BX_SPAWN_CLOEXEC };

static int load(struct bx_process *p, uint64_t ref, uint32_t type, size_t size, uint64_t *addr) {
    if (!ref || !bx_access(p, ref, 8, BX_R)) return 14;
    uint64_t ptr;
    memcpy(&ptr, p->ram + ref, 8);
    ptr = bx_strip(ptr);
    if (!ptr) return 22;
    if (!bx_access(p, ptr, size, BX_R)) return 14;
    uint32_t actual;
    memcpy(&actual, p->ram + ptr, 4);
    if (actual != type) return 22;
    *addr = ptr;
    return 0;
}

int bx_spawn_read(struct bx_process *p, struct bx_spawn *spec) {
    uint64_t ref = bx_strip(p->cpu.x[3]), addr;
    if (ref) {
        int err = load(p, ref, ATTR, sizeof spec->attr, &addr);
        if (err) return err;
        memcpy(&spec->attr, p->ram + addr, sizeof spec->attr);
        if (spec->attr.flags & ~SUPPORTED) return 45;
    }
    ref = bx_strip(p->cpu.x[2]);
    if (ref) {
        int err = load(p, ref, ACTIONS, sizeof spec->list, &addr);
        if (err) return err;
        memcpy(&spec->list, p->ram + addr, sizeof spec->list);
        if (spec->list.count > BX_FDS || spec->list.bytes > PATH_BYTES) return 22;
        if (spec->list.bytes) {
            if (!bx_access(p, addr + sizeof spec->list, spec->list.bytes, BX_R)) return 14;
            spec->paths = malloc(spec->list.bytes);
            if (!spec->paths) return 12;
            memcpy(spec->paths, p->ram + addr + sizeof spec->list, spec->list.bytes);
        }
        for (unsigned i = 0; i < spec->list.count; ++i) {
            const struct bx_file_action *a = &spec->list.actions[i];
            if (a->kind != BX_SPAWN_OPEN) continue;
            if (a->to >= spec->list.bytes) return 22;
            size_t left = spec->list.bytes - a->to;
            if (!memchr(spec->paths + a->to, 0, left < PATH_MAX ? left : PATH_MAX)) return 63;
        }
    }
    return 0;
}

// The caller can reuse the pathname buffer immediately after addopen.
// Keep a single guest allocation so destroy cannot free an arbitrary
// list of guest pointers. Lists without open actions pay no path storage.
static int append_path(struct bx_process *p, uint64_t ref, uint64_t *ptr,
                       struct bx_file_action *action) {
    const char *path = bx_string(p, p->cpu.x[2], PATH_MAX);
    if (!path || !bx_access(p, ref, 8, BX_W)) return 14;
    const size_t size = sizeof(struct bx_file_actions);
    size_t n = strnlen(path, PATH_MAX) + 1;
    if (n > PATH_MAX) return 63;
    uint32_t bytes;
    memcpy(&bytes, p->ram + *ptr + offsetof(struct bx_file_actions, bytes), 4);
    if (bytes > PATH_BYTES - n) return 7;
    if (!bx_access(p, *ptr, size + bytes, BX_R)) return 14;
    uint64_t next = bx_alloc(p, size + bytes + n, 8);
    if (!next) return 12;
    memmove(p->ram + next, p->ram + *ptr, size + bytes);
    memmove(p->ram + next + size + bytes, path, n);
    action->to = bytes;
    bytes += n;
    memcpy(p->ram + next + offsetof(struct bx_file_actions, bytes), &bytes, 4);
    if (bx_release(p, *ptr)) { bx_release(p, next); return 22; }
    *ptr = next;
    memcpy(p->ram + ref, &next, 8);
    return 0;
}

int bx_spawn_option(struct bx_process *p, enum call nr) {
    const uint64_t *x = p->cpu.x;
    uint64_t ref = bx_strip(x[0]), arg = bx_strip(x[1]), ptr;
    bool attr = nr < BX_posix_spawn_file_actions_init;
    size_t size = attr ? sizeof(struct bx_spawn_attr) : sizeof(struct bx_file_actions);
    uint32_t type = attr ? ATTR : ACTIONS;
    if (nr == BX_posix_spawnattr_init || nr == BX_posix_spawn_file_actions_init) {
        if (!ref || !bx_access(p, ref, 8, BX_W)) return 14;
        ptr = bx_alloc(p, size, 8);
        if (!ptr) return 12;
        memset(p->ram + ptr, 0, size);
        memcpy(p->ram + ptr, &type, 4);
        memcpy(p->ram + ref, &ptr, 8);
        return 0;
    }
    int err = load(p, ref, type, size, &ptr);
    if (err) return err;
    if (nr == BX_posix_spawnattr_destroy || nr == BX_posix_spawn_file_actions_destroy) {
        if (!bx_access(p, ref, 8, BX_W)) return 14;
        if (bx_release(p, ptr)) return 22;
        memset(p->ram + ref, 0, 8);
        return 0;
    }
    if (attr) {
        struct bx_spawn_attr a;
        memcpy(&a, p->ram + ptr, sizeof a);
        switch (nr) {
        case BX_posix_spawnattr_getflags:
            if (!bx_access(p, arg, 2, BX_W)) return 14;
            memcpy(p->ram + arg, &a.flags, 2);
            return 0;
        case BX_posix_spawnattr_getsigdefault: case BX_posix_spawnattr_getsigmask:
            if (!bx_access(p, arg, 4, BX_W)) return 14;
            memcpy(p->ram + arg, nr == BX_posix_spawnattr_getsigmask ? &a.mask : &a.defaults, 4);
            return 0;
        case BX_posix_spawnattr_setflags:
            if ((uint16_t)x[1] & ~SUPPORTED) return 45;
            a.flags = x[1];
            break;
        case BX_posix_spawnattr_setsigdefault: case BX_posix_spawnattr_setsigmask:
            if (!bx_access(p, arg, 4, BX_R)) return 14;
            memcpy(nr == BX_posix_spawnattr_setsigmask ? &a.mask : &a.defaults, p->ram + arg, 4);
            break;
        default: return 45;
        }
        if (!bx_access(p, ptr, sizeof a, BX_W)) return 14;
        memcpy(p->ram + ptr, &a, sizeof a);
    } else {
        struct bx_file_action action = {.from = (uint32_t)x[1]};
        switch (nr) {
        case BX_posix_spawn_file_actions_addclose: action.kind = BX_SPAWN_CLOSE; break;
        case BX_posix_spawn_file_actions_adddup2:
            action.kind = BX_SPAWN_DUP;
            action.to = x[2];
            break;
        case BX_posix_spawn_file_actions_addinherit_np: action.kind = BX_SPAWN_INHERIT; break;
        case BX_posix_spawn_file_actions_addopen:
            action.kind = BX_SPAWN_OPEN;
            action.flags = x[3];
            action.mode = x[4];
            break;
        default: return 45;
        }
        if (action.from >= BX_FDS || action.to >= BX_FDS) return 9;
        if (!bx_access(p, ptr, size, BX_W)) return 14;
        uint32_t count;
        memcpy(&count, p->ram + ptr + 4, 4);
        if (count >= BX_FDS) return 7;
        if (action.kind == BX_SPAWN_OPEN) {
            err = append_path(p, ref, &ptr, &action);
            if (err) return err;
        }
        memcpy(p->ram + ptr + offsetof(struct bx_file_actions, actions) + count*sizeof action, &action, sizeof action);
        ++count;
        memcpy(p->ram + ptr + 4, &count, 4);
    }
    return 0;
}

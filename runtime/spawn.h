#ifndef BX_SPAWN_H
#define BX_SPAWN_H
#include "storage.h"

enum { BX_SPAWN_DEF = 4, BX_SPAWN_MASK = 8, BX_SPAWN_EXEC = 0x40, BX_SPAWN_CLOEXEC = 0x4000 };
enum { BX_SPAWN_CLOSE = 1, BX_SPAWN_DUP, BX_SPAWN_INHERIT, BX_SPAWN_OPEN };
struct bx_spawn_attr { uint32_t type, defaults, mask; uint16_t flags, reserved; };
// For OPEN, from is the target fd and to is a byte offset into the
// path data stored immediately after the array in the guest allocation.
struct bx_file_action { uint32_t kind, from, to, flags, mode; };
struct bx_file_actions { uint32_t type, count, bytes; struct bx_file_action actions[BX_FDS]; };
struct bx_spawn {
    struct bx_spawn_attr attr;
    struct bx_file_actions list;
    char *paths;
};
// Pointers into the current virtual descriptor table, never into guest
// memory. Build this plan before replacing the address space.
struct bx_fd_plan {
    struct bx_file *files[BX_FDS], *opened[BX_FDS];
    bool created[BX_FDS];
    unsigned count;
};
int bx_spawn_option(struct bx_process *, enum call);
int bx_spawn_read(struct bx_process *, struct bx_spawn *);
int bx_storage_plan(struct bx_process *, const struct bx_spawn *, struct bx_fd_plan *);
int bx_storage_prepare(const struct bx_fd_plan *);
void bx_storage_discard(struct bx_task *, const struct bx_fd_plan *);
void bx_storage_exec(struct bx_task *, struct bx_task *, const struct bx_fd_plan *);
int bx_verify_copy(struct bx_process *, const char *);
#endif

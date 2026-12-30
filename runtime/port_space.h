#ifndef BX_PORT_SPACE_H
#define BX_PORT_SPACE_H
#include "internal.h"
#include <stdatomic.h>

// This mapping is created before a guest fork. Nothing in it is a host or
// guest pointer. A right carries a generation as well as a table index.
enum {
    BX_PARTICIPANTS = 33, BX_OBJECTS = 4096, BX_PACKETS = 128,
    BX_INLINE = 16384, BX_RIGHTS = 33
};
struct bx_object {
    uint64_t id, senders;
    uint32_t owner, name, backup, limit, makes, kind;
    bool returning;
};
struct bx_packet {
    uint64_t seq, destination, rights[BX_RIGHTS];
    uint32_t size, count;
    bool claimed;
};
struct bx_bus {
    pthread_mutex_t gate;
    uint32_t pid[BX_PARTICIPANTS];
    unsigned used;
    uint64_t id, serial;
    struct bx_object objects[BX_OBJECTS];
    struct bx_packet packets[BX_PACKETS];
    // Only a send can move multiple receive rights between tasks. Undo an
    // uncommitted transfer if the producer dies while holding the mutex.
    struct {
        _Atomic unsigned n;
        unsigned packet;
        struct bx_object old[BX_RIGHTS + 1];
    } journal;
    unsigned char bytes[BX_PACKETS][BX_INLINE];
};
static inline struct bx_object *bx_object(struct bx_bus *b, uint64_t id) {
    struct bx_object *r = b->objects + id % BX_OBJECTS;
    return id && r->id == id ? r : NULL;
}
static inline void bx_senders(struct bx_object *r, unsigned member, bool has_send) {
    uint64_t bit = UINT64_C(1) << member;
    if (has_send) r->senders |= bit;
    else r->senders &= ~bit;
}
static inline void bx_bus_unlock(struct bx_bus *b) { pthread_mutex_unlock(&b->gate); }
bool bx_bus_lock(struct bx_bus *);
struct bx_object *bx_bus_allocate(struct bx_bus *, unsigned, uint32_t, unsigned);
void bx_bus_discard(struct bx_bus *, unsigned);
void bx_bus_destroy(struct bx_bus *, struct bx_object *);
bool bx_bus_senders(const struct bx_bus *, const struct bx_object *);
#endif

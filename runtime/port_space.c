// A bounded IPC namespace for this launcher's simulated tasks only.
#define _GNU_SOURCE
#include "port_space.h"
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>

bool bx_bus_lock(struct bx_bus *b) {
    int rc = pthread_mutex_lock(&b->gate);
    if (rc != EOWNERDEAD) return rc == 0;
    unsigned n = atomic_load(&b->journal.n);
    if (n) {
        b->packets[b->journal.packet].seq = 0;
        while (n) {
            struct bx_object old = b->journal.old[--n];
            b->objects[old.id % BX_OBJECTS] = old;
        }
        atomic_store(&b->journal.n, 0);
    }
    if (!pthread_mutex_consistent(&b->gate)) return true;
    bx_bus_unlock(b);
    return false;
}

struct bx_object *bx_bus_allocate(struct bx_bus *b, unsigned member, uint32_t name, unsigned kind) {
    unsigned i = 0;
    while (i < b->used && b->objects[i].id) ++i;
    if (i == BX_OBJECTS || b->id >= UINT64_MAX / BX_OBJECTS) return NULL;
    if (i == b->used) ++b->used;
    struct bx_object *r = b->objects + i;
    *r = (struct bx_object){.owner = member, .name = name, .kind = kind, .limit = 5};
    r->id = ++b->id * BX_OBJECTS + i;
    return r;
}

// Orphaned messages release their inline send rights. A moved receive
// right in an undelivered message is destroyed (or returned to its backup).
static void abandon(struct bx_bus *b, struct bx_object *r) {
    if (r->backup && b->pid[r->backup - 1]) {
        r->owner = r->backup - 1;
        r->name = r->backup = r->makes = 0;
        r->returning = true;
    } else r->id = 0;
}

static void collect(struct bx_bus *b) {
    bool again;
    do {
        again = false;
        for (unsigned i = 0; i < BX_PACKETS; ++i) {
            struct bx_packet *m = b->packets + i;
            if (!m->seq || bx_object(b, m->destination)) continue;
            for (unsigned j = 1; j <= m->count; ++j) {
                if (b->bytes[i][28 + 12 * (j - 1) + 10] != 16) continue;
                struct bx_object *r = bx_object(b, m->rights[j]);
                if (r) { abandon(b, r); again = true; }
            }
            m->seq = 0;
        }
    } while (again);
}

void bx_bus_discard(struct bx_bus *b, unsigned i) {
    b->packets[i].destination = 0;
    collect(b);
}

void bx_bus_destroy(struct bx_bus *b, struct bx_object *r) {
    abandon(b, r);
    collect(b);
}

bool bx_bus_senders(const struct bx_bus *b, const struct bx_object *r) {
    if (r->senders) return true;
    for (unsigned i = 0; i < BX_PACKETS; ++i) {
        const struct bx_packet *m = b->packets + i;
        if (!m->seq) continue;
        if (m->rights[0] == r->id && b->bytes[i][0] == 17) return true;
        for (unsigned j = 1; j <= m->count; ++j)
            if (m->rights[j] == r->id && b->bytes[i][28 + 12 * (j - 1) + 10] == 17) return true;
    }
    return false;
}

bool bx_bus_join(struct bx_task *t, unsigned member, uint32_t pid) {
    struct bx_bus *b = t->bus;
    if (!b || member >= BX_PARTICIPANTS || !pid || !bx_bus_lock(b)) return false;
    bool ok = false;
    if (!b->pid[member]) {
        struct bx_object *task = bx_bus_allocate(b, member, 0, 1);
        if (task && bx_bus_allocate(b, member, 0, 2)) {
            b->pid[member] = pid;
            ok = true;
        } else if (task) task->id = 0;
    }
    bx_bus_unlock(b);
    return ok;
}

int bx_bus_begin(struct bx_task *t) {
    struct bx_bus *b = mmap(NULL, sizeof *b, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED) return -1;
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr)) goto fail;
    int rc = pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) ||
             pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST) ||
             pthread_mutex_init(&b->gate, &attr);
    pthread_mutexattr_destroy(&attr);
    if (!rc) {
        t->bus = b;
        if (bx_bus_join(t, 0, getpid())) return 0;
        t->bus = NULL;
        pthread_mutex_destroy(&b->gate);
    }
fail:
    munmap(b, sizeof *b);
    return -1;
}

// Pid is only a guard against stale observations of a recycled family
// slot, never a target for a host operation. An exec keeps both task ports.
void bx_bus_leave(struct bx_task *t, unsigned member, uint32_t pid, bool exec) {
    struct bx_bus *b = t->bus;
    if (!b || member >= BX_PARTICIPANTS || !bx_bus_lock(b)) return;
    if (b->pid[member] == pid && pid) {
        for (unsigned i = 0; i < b->used; ++i) {
            struct bx_object *r = b->objects + i;
            if (!r->id) continue;
            bx_senders(r, member, false);
            if (r->backup == member + 1) r->backup = 0;
            if (r->owner == member && (!exec || !r->kind)) abandon(b, r);
        }
        collect(b);
        if (!exec) b->pid[member] = 0;
    }
    bx_bus_unlock(b);
}

void bx_bus_end(struct bx_task *t) {
    if (!t->bus) return;
    pthread_mutex_destroy(&t->bus->gate);
    munmap(t->bus, sizeof *t->bus);
    t->bus = NULL;
}

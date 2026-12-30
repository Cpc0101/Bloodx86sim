// Inline Mach messages and port rights between simulated tasks. All
// remote lookup, validation and transfer happens in one guest-family bus.
// No host file descriptor, PID lookup or host address is exposed here.
#define _GNU_SOURCE
#include "mach_private.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static struct port *by_object(struct bx_task *t, uint64_t id) {
    if (id && t->ipc) for (unsigned i = 0; i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        if (q->name && q->object == id) return q;
    }
    return NULL;
}

// Only local rights are charged to the sender set. An unreceived message
// also counts as a sender, independently of the transmitting task's life.
bool bx_ipc_publish(struct bx_task *t, struct port *q, bool make) {
    if (!q->object || !t->bus || !bx_bus_lock(t->bus)) return false;
    struct bx_object *r = bx_object(t->bus, q->object);
    bool outstanding = false;
    if (r) {
        bx_senders(r, t->member, q->refs || q->inflight);
        if (q->receive && r->owner == t->member) {
            if (make) ++r->makes;
            q->makes = r->makes;
            r->limit = q->limit;
            if (q->nosenders) outstanding = bx_bus_senders(t->bus, r);
        }
    }
    bx_bus_unlock(t->bus);
    return outstanding;
}

// Local descriptor transfers work without --children. Allocate the table
// lazily and register any preexisting receive rights only on first use.
static bool ensure(struct bx_task *t) {
    if (t->bus) return true;
    if (bx_bus_begin(t)) return false;
    for (unsigned i = 0; t->ipc && i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        if (!q->name || (!q->receive && !q->held)) continue;
        struct bx_object *r = bx_bus_allocate(t->bus, t->member, q->name, 0);
        if (!r) { bx_bus_end(t); return false; }
        q->object = r->id;
        r->limit = q->limit;
        r->makes = q->makes;
        bx_senders(r, t->member, q->refs || q->inflight);
    }
    return true;
}

static int acquire(struct bx_task *t, struct bx_object *r, uint32_t *name) {
    struct port *q = by_object(t, r->id);
    if (!q) {
        q = bx_ipc_reserve(t);
        if (!q) return 6;
        q->object = r->id;
        q->receive = false;
        q->remote = true;
    }
    if (q->refs >= 65535) return 19;
    ++q->refs;
    bx_senders(r, t->member, true);
    *name = q->name;
    return 0;
}

int bx_ipc_identity(struct bx_process *p, enum call nr, const uint64_t *x) {
    struct bx_task *t = p->task;
    uint32_t task = x[0], arg = x[1], result = 0, type = MOVE_SEND;
    bool extract = nr == BX_mach_port_extract_right;
    uint64_t out = bx_strip(x[extract ? 3 : nr == BX_pid_for_task ? 1 : 2]);
    uint64_t kind = extract ? bx_strip(x[4]) : 0;
    if (!bx_access(p, out, 4, BX_W) || (extract && !bx_access(p, kind, 4, BX_W))) return 4;
    if (!extract && nr != BX_pid_for_task) {
        if (task != BX_TASK_PORT || !arg) return 4;
        if (arg == bx_pid(p)) {
            result = BX_TASK_PORT;
            memcpy(p->ram + out, &result, 4);
            return 0;
        }
    }
    if (nr == BX_pid_for_task && task == BX_TASK_PORT) {
        result = bx_pid(p);
        memcpy(p->ram + out, &result, 4);
        return 0;
    }
    if (extract && x[2] != MAKE_SEND && x[2] != COPY_SEND) return 17;
    if (!t->bus && (!extract || task != BX_TASK_PORT || !ensure(t))) return 5;
    struct bx_bus *b = t->bus;
    if (!bx_bus_lock(b)) return 5;
    int rc = 5;
    if (nr == BX_pid_for_task || extract) {
        unsigned member = t->member;
        if (task != BX_TASK_PORT) {
            struct port *q = bx_ipc_find(t, task);
            struct bx_object *r = q && q->refs ? bx_object(b, q->object) : NULL;
            if (!r || !r->kind || (extract && r->kind != 1)) goto done;
            member = r->owner;
        }
        if (!extract) {
            result = b->pid[member];
            rc = 0;
            goto done;
        }
        rc = 15;
        for (unsigned i = 0; i < b->used; ++i) {
            struct bx_object *r = b->objects + i;
            if (!r->id || r->kind || r->owner != member || !arg || r->name != arg) continue;
            if (x[2] == COPY_SEND && !(r->senders & (UINT64_C(1) << member))) rc = 17;
            else if (!(rc = acquire(t, r, &result)) && x[2] == MAKE_SEND) ++r->makes;
            break;
        }
    } else {
        unsigned want = nr == BX_task_for_pid ? 1 : 2;
        for (unsigned i = 0; i < b->used; ++i) {
            struct bx_object *r = b->objects + i;
            if (r->id && r->kind == want && b->pid[r->owner] == arg) {
                rc = acquire(t, r, &result);
                break;
            }
        }
    }
done:
    bx_bus_unlock(b);
    if (!rc) {
        memcpy(p->ram + out, &result, 4);
        if (extract) memcpy(p->ram + kind, &type, 4);
    }
    return rc;
}

struct right {
    struct port *q;
    struct bx_object *object;
    unsigned disposition;
};

static unsigned received(unsigned d) {
    return d == MOVE_RECEIVE ? MOVE_RECEIVE :
           d == MAKE_SEND_ONCE || d == MOVE_SEND_ONCE ? MOVE_SEND_ONCE : MOVE_SEND;
}

static bool validate(struct bx_task *t, struct port *dest, struct right *rights, unsigned index,
                     uint32_t name, unsigned disposition) {
    struct port *q = bx_ipc_find(t, name);
    struct bx_object *r = q ? bx_object(t->bus, q->object) : NULL;
    if (!r || r->kind || disposition < MOVE_RECEIVE || disposition > MAKE_SEND_ONCE) return false;
    if (disposition == MOVE_RECEIVE && (!index || q == dest || q->immovable || q->guarded ||
        q->queued || q->nosenders || q->inflight)) return false;
    if ((disposition == MOVE_RECEIVE || disposition >= MAKE_SEND) && !q->receive) return false;
    if (disposition == COPY_SEND && !q->refs) return false;
    unsigned moves = 1;
    for (unsigned i = 0; i < index; ++i)
        if (rights[i].q == q && rights[i].disposition == disposition) ++moves;
    if ((disposition == MOVE_RECEIVE && moves > 1) || (disposition == MOVE_SEND && moves > q->refs) ||
        (disposition == MOVE_SEND_ONCE && moves > q->once)) return false;
    rights[index] = (struct right){q, r, disposition};
    return true;
}

static void transfer(struct bx_task *t, struct right a, unsigned owner) {
    struct bx_object *r = a.object;
    struct port *q = a.q;
    switch (a.disposition) {
    case MOVE_RECEIVE:
        r->owner = owner;
        r->name = r->makes = 0;
        r->backup = q->backup ? t->member + 1 : 0;
        q->remote = true;
        q->receive = false;
        break;
    case MAKE_SEND: ++r->makes; break;
    case MOVE_SEND: --q->refs; break;
    case MOVE_SEND_ONCE: --q->once; break;
    }
    bx_senders(r, t->member, q->refs || q->inflight);
}

static int post(struct bx_task *t, const uint8_t *src, struct header h) {
    struct bx_bus *b = t->bus;
    struct port *q = bx_ipc_find(t, h.remote);
    struct bx_object *dest = q ? bx_object(b, q->object) : NULL;
    if (!dest || dest->kind) return SEND_INVALID_DEST;
    uint32_t remote = h.bits & 255, local = (h.bits >> 8) & 255;
    if (remote == MOVE_SEND_ONCE ? !q->once :
        (remote == MOVE_SEND || remote == COPY_SEND) ? !q->refs :
        !q->receive || (remote != MAKE_SEND && remote != MAKE_SEND_ONCE)) return SEND_INVALID_RIGHT;
    if (h.voucher || (h.bits & 0xff0000)) return 0x10000005;
    unsigned slot = BX_PACKETS, pending = q->queued;
    for (unsigned i = 0; i < BX_PACKETS; ++i) {
        struct bx_packet *m = b->packets + i;
        if (!m->seq) { if (slot == BX_PACKETS) slot = i; }
        else if (m->destination == dest->id && (!m->claimed || q->remote)) ++pending;
    }
    if (slot == BX_PACKETS || (pending >= dest->limit && remote != MOVE_SEND_ONCE)) return SEND_TIMED_OUT;
    struct right v[BX_RIGHTS + 1] = {0};
    if ((local || h.local) && (!local || !validate(t, q, v, 0, h.local, local))) return SEND_INVALID_REPLY;
    uint32_t count = 0;
    if (h.bits & COMPLEX) {
        if (h.size < sizeof h + 4) return SEND_INVALID_DATA;
        memcpy(&count, src + sizeof h, 4);
        if (count >= BX_RIGHTS || count > (h.size - sizeof h - 4) / sizeof(struct port_descriptor))
            return SEND_INVALID_DATA;
        for (unsigned i = 0; i < count; ++i) {
            struct port_descriptor d;
            memcpy(&d, src + sizeof h + 4 + i * sizeof d, sizeof d);
            if (d.type) return SEND_INVALID_DATA;
            if (!validate(t, q, v, i + 1, d.name, d.disposition)) return SEND_INVALID_RIGHT;
        }
    }
    if ((remote == MOVE_SEND || remote == MOVE_SEND_ONCE) &&
        !validate(t, q, v, count + 1, h.remote, remote)) return SEND_INVALID_RIGHT;

    struct bx_packet *m = b->packets + slot;
    uint8_t *bytes = b->bytes[slot];
    m->claimed = false;
    m->size = h.size;
    m->destination = dest->id;
    m->count = count;
    h.local = h.remote = 0;
    h.bits = (h.bits & COMPLEX) | (received(remote) << 8) | (local ? received(local) : 0);
    memcpy(bytes, &h, sizeof h);
    memcpy(bytes + sizeof h, src + sizeof h, h.size - sizeof h);
    b->journal.packet = slot;
    unsigned n = 0;
    for (unsigned i = 0; i <= count + 1; ++i) {
        if (i <= count) m->rights[i] = v[i].object ? v[i].object->id : 0;
        if (!v[i].object) continue;
        if (i && i <= count) {
            struct port_descriptor d = {.disposition = received(v[i].disposition)};
            memcpy(bytes + sizeof h + 4 + (i - 1) * sizeof d, &d, sizeof d);
        }
        b->journal.old[n++] = *v[i].object;
    }
    atomic_store(&b->journal.n, n);
    for (unsigned i = 0; i <= count + 1; ++i)
        if (v[i].object) transfer(t, v[i], dest->owner);
    m->seq = ++b->serial;
    atomic_store(&b->journal.n, 0);
    return 0;
}

int bx_ipc_transfer(struct bx_process *p, uint64_t ptr, struct header h, uint32_t opts, uint32_t ms) {
    if (h.size > BX_INLINE) return SEND_TOO_LARGE;
    struct bx_task *t = p->task;
    if (!ensure(t)) return SEND_TOO_LARGE;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (ms % 1000) * 1000000;
    if (until.tv_nsec >= 1000000000) { ++until.tv_sec; until.tv_nsec -= 1000000000; }
    for (;;) {
        if (!bx_access(p, ptr, h.size, BX_R) || memcmp(p->ram + ptr, &h, sizeof h)) return SEND_INVALID_DATA;
        if (!bx_bus_lock(t->bus)) return SEND_INVALID_DEST;
        int rc = post(t, p->ram + ptr, h);
        bx_bus_unlock(t->bus);
        if (rc != SEND_TIMED_OUT) {
            if (!rc) pthread_cond_broadcast(&t->change);
            return rc;
        }
        struct port *q = bx_ipc_find(t, h.remote);
        if (q && q->possible && (opts & 0x20)) q->armed = true;
        if (t->stopping || ((opts & SEND_TIMEOUT) && !ms)) return rc;
        if (p->pending & ~p->sigmask) return SEND_INTERRUPTED;
        if (bx_wait(p, opts & SEND_TIMEOUT ? &until : NULL) == ETIMEDOUT) return rc;
        bx_family_scan(t);
    }
}

// Reserve all names before changing a reference count. An exhausted
// receiver can free a name and retry without losing the head message.
static int import_packet(struct bx_task *t, struct bx_message *msg, struct bx_packet *m) {
    struct bx_bus *b = t->bus;
    struct right v[BX_RIGHTS] = {0};
    struct port *fresh[BX_RIGHTS];
    unsigned allocated = 0;
    for (unsigned i = 0; i <= m->count; ++i) {
        if (!m->rights[i]) continue;
        struct bx_object *r = bx_object(b, m->rights[i]);
        uint32_t name = UINT32_MAX; // the receiver died while the right was in flight
        unsigned d = i ? msg->bytes[4 + (i - 1) * 12 + 10] : msg->header.bits & 255;
        if (r) {
            struct port *local = by_object(t, r->id);
            if (!local) {
                local = bx_ipc_reserve(t);
                if (!local) goto fail;
                fresh[allocated++] = local;
                local->object = r->id;
                local->receive = false;
                local->remote = true;
            }
            unsigned total = d == MOVE_SEND_ONCE ? local->once : local->refs;
            for (unsigned j = 0; j < i; ++j)
                if (v[j].q == local && v[j].disposition == d) ++total;
            if (d == MOVE_RECEIVE ? r->owner != t->member || r->name : total >= 65535) goto fail;
            v[i] = (struct right){local, r, d};
            name = local->name;
        }
        if (i) memcpy(msg->bytes + 4 + (i - 1) * 12, &name, sizeof name);
        else msg->header.remote = name;
    }
    for (unsigned i = 0; i <= m->count; ++i) {
        struct port *local = v[i].q;
        if (!local) continue;
        struct bx_object *r = v[i].object;
        if (v[i].disposition == MOVE_RECEIVE) {
            r->name = local->name;
            local->receive = true;
            local->remote = false;
            local->limit = r->limit;
            local->makes = r->makes;
        } else if (v[i].disposition == MOVE_SEND_ONCE) ++local->once;
        else {
            ++local->refs;
            bx_senders(r, t->member, true);
        }
    }
    m->seq = msg->seq = 0;
    return 0;
fail:
    while (allocated) fresh[--allocated]->name = 0;
    return RECEIVE_INVALID_DATA;
}

int bx_ipc_import(struct bx_task *t, struct bx_message *msg, bool discard) {
    struct bx_bus *b = t->bus;
    if (!b || !bx_bus_lock(b)) return RECEIVE_INVALID_NAME;
    struct bx_packet *m = b->packets + msg->packet;
    int rc = RECEIVE_INVALID_DATA;
    if (m->seq == msg->seq && m->claimed) {
        if (discard) { bx_bus_discard(b, msg->packet); rc = 0; }
        else rc = import_packet(t, msg, m);
    }
    bx_bus_unlock(b);
    return rc;
}

// Readiness and MACH_RCV_LARGE only reserve the packet. No name becomes
// usable until the entire message fits a validated writable output buffer.
static int stage(struct bx_task *t, struct port *q, unsigned index) {
    struct bx_bus *b = t->bus;
    struct bx_packet *m = b->packets + index;
    size_t cost = sizeof(struct bx_message) + m->size - sizeof(struct header);
    if (cost > TASK_LIMIT - t->ipc->memory) return RECEIVE_INVALID_DATA;
    struct bx_message *msg = calloc(1, cost);
    if (!msg) return RECEIVE_INVALID_DATA;
    msg->cost = cost;
    msg->seq = m->seq;
    msg->packet = index;
    memcpy(&msg->header, b->bytes[index], sizeof msg->header);
    msg->header.local = q->name;
    memcpy(msg->bytes, b->bytes[index] + sizeof msg->header, m->size - sizeof msg->header);
    m->claimed = true;
    bx_ipc_append(t, q, msg);
    return 0;
}

int bx_ipc_pull(struct bx_task *t, struct port *q) {
    struct bx_bus *b = t->bus;
    if (!b || !q->object || q->head) return 0;
    if (!bx_bus_lock(b)) return RECEIVE_INVALID_NAME;
    unsigned first = BX_PACKETS;
    for (unsigned i = 0; i < BX_PACKETS; ++i) {
        struct bx_packet *m = b->packets + i;
        if (m->seq && !m->claimed && m->destination == q->object &&
            (first == BX_PACKETS || m->seq < b->packets[first].seq)) first = i;
    }
    int rc = first == BX_PACKETS ? 0 : stage(t, q, first);
    bx_bus_unlock(b);
    return rc;
}

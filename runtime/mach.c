#define _GNU_SOURCE
#include "loader.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mach_private.h"

struct port *bx_ipc_find(struct bx_task *t, uint32_t name) {
    if (!name || !t->ipc) return NULL;
    for (unsigned i = 0; i < PORTS; ++i)
        if (t->ipc->ports[i].name == name) return t->ipc->ports + i;
    return NULL;
}

struct port *bx_ipc_reserve(struct bx_task *t) {
    if (!t->ipc) t->ipc = calloc(1, sizeof *t->ipc);
    if (!t->ipc || t->serial == UINT32_MAX) return NULL;
    for (unsigned i = 0; i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        if (q->name) continue;
        *q = (struct port){.name = ++t->serial, .receive = true, .limit = 5};
        return q;
    }
    return NULL;
}

static struct port *allocate(struct bx_task *t) {
    struct port *q = bx_ipc_reserve(t);
    if (!q || !t->bus) return q;
    if (bx_bus_lock(t->bus)) {
        struct bx_object *r = bx_bus_allocate(t->bus, t->member, q->name, 0);
        if (r) q->object = r->id;
        bx_bus_unlock(t->bus);
    }
    if (q->object) return q;
    q->name = 0;
    return NULL;
}

void bx_ipc_append(struct bx_task *t, struct port *q, struct bx_message *msg) {
    msg->member = t->member;
    if (q->tail) q->tail->next = msg;
    else q->head = msg;
    q->tail = msg;
    ++q->queued;
    t->ipc->memory += msg->cost;
    pthread_cond_broadcast(&t->change);
}

// Kernel notifications carry a send-once right. Like other send-once
// messages, they may exceed the normal queue limit but not the task budget.
static bool notify(struct bx_task *t, uint32_t to, uint32_t id, uint32_t value) {
    struct port *target = bx_ipc_find(t, to);
    if (!target || !target->receive) return false;
    unsigned bytes = id == PORT_DESTROYED ? 16 : id == SEND_ONCE ? 0 : 12;
    size_t cost = sizeof(struct bx_message) + bytes;
    if (cost > TASK_LIMIT - t->ipc->memory) return false;
    struct bx_message *m = calloc(1, cost);
    if (!m) return false;
    m->cost = cost;
    m->header = (struct header){MOVE_SEND_ONCE << 8, sizeof(struct header) + bytes, 0, to, 0, id};
    if (id == PORT_DESTROYED) {
        uint32_t count = 1;
        struct port_descriptor d = {.name = value, .disposition = MOVE_RECEIVE};
        m->header.bits |= COMPLEX;
        m->restore = value;
        memcpy(m->bytes, &count, 4);
        memcpy(m->bytes + 4, &d, sizeof d);
    } else if (bytes) {
        m->bytes[4] = 1; // NDR_INT_LITTLE_ENDIAN
        memcpy(m->bytes + 8, &value, 4);
    }
    bx_ipc_append(t, target, m);
    return true;
}

static void watch_event(struct bx_task *t, struct port *q, unsigned id) {
    uint32_t to = q->watch;
    q->watch = 0;
    q->possible = q->armed = false;
    if (notify(t, to, id, q->name) && id == DEAD_NAME && q->refs < 65535) ++q->refs;
}

static void senders_changed(struct bx_task *t, struct port *q) {
    bool other = bx_ipc_publish(t, q, false);
    if (q->refs || q->inflight) return;
    if (!other && q->receive && q->nosenders && q->makes >= q->sync) {
        notify(t, q->nosenders, NO_SENDERS, q->makes);
        q->nosenders = 0;
    }
    if (!q->receive && !q->held && !q->once && !q->backup) {
        if (q->watch) watch_event(t, q, PORT_DELETED);
        q->name = 0;
    }
}

static void remove_receive(struct bx_task *, struct port *);

static void consume(struct bx_task *t, struct port *q) {
    struct bx_message *msg = q->head;
    q->head = msg->next;
    if (!q->head) q->tail = NULL;
    --q->queued;
    if (q->armed && q->queued < q->limit) watch_event(t, q, SEND_POSSIBLE);
    if (msg->seq) bx_ipc_import(t, msg, true);
    if (msg->restore) {
        struct port *r = bx_ipc_find(t, msg->restore);
        if (r && r->held) {
            r->held = false;
            remove_receive(t, r);
        }
    }
    if (msg->header.voucher) {
        struct port *v = bx_ipc_find(t, msg->header.voucher);
        if (v && v->voucher && v->inflight && !--v->inflight && !v->refs) v->name = 0;
    }
    t->ipc->memory -= msg->cost;
    free(msg);
}

static void remove_receive(struct bx_task *t, struct port *q) {
    uint32_t backup = q->backup;
    q->backup = 0;
    if (!q->remote && backup && backup != q->name && notify(t, backup, PORT_DESTROYED, q->name)) {
        q->receive = false;
        q->held = true;
        q->makes = 0;
        pthread_cond_broadcast(&t->change);
        return;
    }
    if (q->object && t->bus && bx_bus_lock(t->bus)) {
        struct bx_object *r = bx_object(t->bus, q->object);
        if (r) {
            bx_senders(r, t->member, false);
            if (q->remote) {
                if (r->backup == t->member + 1) r->backup = 0;
            } else if (r->owner == t->member) bx_bus_destroy(t->bus, r);
        }
        bx_bus_unlock(t->bus);
    }
    q->receive = q->remote = false;
    q->armed = false;
    while (q->head) consume(t, q);
    if (q->watch) watch_event(t, q, q->refs || q->once ? DEAD_NAME : PORT_DELETED);
    if (q->nosenders) notify(t, q->nosenders, SEND_ONCE, 0);
    q->nosenders = 0;
    q->refs += q->once < 65535 - q->refs ? q->once : 65535 - q->refs;
    q->once = 0;
    if (!q->refs && !q->inflight) q->name = 0;
    pthread_cond_broadcast(&t->change);
}

// Pull lifecycle changes into this task's private names. The family
// mutex is released before any operation which can acquire it in turn.
static void refresh(struct bx_task *t) {
    struct bx_bus *b = t->bus;
    if (!b) return;
    bx_family_scan(t);
    if (!t->ipc || !bx_bus_lock(b)) return;
    for (unsigned i = 0; i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        if (!q->name || !q->object || (!q->remote && !q->nosenders && !q->armed)) continue;
        struct bx_object *r = bx_object(b, q->object);
        if (q->remote && (!r || (r->returning && r->owner == t->member))) {
            if (r) {
                r->returning = false;
                r->name = q->name;
            } else q->backup = 0;
            q->remote = false;
            bx_bus_unlock(b);
            remove_receive(t, q);
            if (!bx_bus_lock(b)) return;
            continue;
        }
        if (q->remote && !q->refs && !q->once && !q->backup && !q->inflight) {
            if (q->watch) watch_event(t, q, PORT_DELETED);
            q->name = 0;
            continue;
        }
        if (!r) continue;
        if (q->nosenders && q->receive && r->makes >= q->sync && !bx_bus_senders(b, r)) {
            q->makes = r->makes;
            notify(t, q->nosenders, NO_SENDERS, q->makes);
            q->nosenders = 0;
        }
        if (q->armed) {
            unsigned queued = q->queued;
            for (unsigned j = 0; j < BX_PACKETS; ++j)
                if (b->packets[j].seq && !b->packets[j].claimed && b->packets[j].destination == q->object) ++queued;
            if (queued < r->limit) watch_event(t, q, SEND_POSSIBLE);
        }
    }
    bx_bus_unlock(b);
}

int bx_port_ready(struct bx_task *t, uint32_t name, bool death) {
    refresh(t);
    struct port *q = bx_ipc_find(t, name);
    if (!q) return -1;
    if (death) return !live(q);
    if (!q->receive || bx_ipc_pull(t, q)) return -1;
    return q->head != NULL;
}

void bx_ipc_close(struct bx_task *t) {
    if (!t->ipc) return;
    for (unsigned i = 0; i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        while (q->head) {
            struct bx_message *m = q->head;
            q->head = m->next;
            free(m);
        }
    }
    free(t->ipc);
    t->ipc = NULL;
}

int bx_port_deallocate(struct bx_process *p, uint32_t task, uint32_t name) {
    if (task != BX_TASK_PORT) return 4;
    if (bx_share_port_drop(p, name)) return 0;
    refresh(p->task);
    if (name == task || name == HOST_PORT || bx_find_thread(p, name, true)) return 0;
    struct port *q = bx_ipc_find(p->task, name);
    if (!q) return 15;
    if (q->refs) --q->refs;
    else if (q->once) {
        --q->once;
        notify(p->task, q->name, SEND_ONCE, 0);
    }
    else return 17;
    senders_changed(p->task, q);
    return 0;
}

static int request_notification(struct bx_process *p, struct port *q, const uint64_t *x) {
    struct bx_task *t = p->task;
    uint32_t id = x[2], sync = x[3], dest = x[4], disposition = x[5];
    uint64_t previous = bx_strip(x[6]);
    if (!bx_access(p, previous, 4, BX_W)) return 4;
    struct port *target = bx_ipc_find(t, dest);
    if (dest && (!target || (disposition == MAKE_SEND_ONCE ? !target->receive :
        disposition == MOVE_SEND_ONCE ? !target->once : true))) return 17;
    if (q->voucher) return 17;
    uint32_t *slot;
    if (id == PORT_DESTROYED || id == NO_SENDERS) {
        if (!q->receive || (id == PORT_DESTROYED && (sync || q->immovable || dest == q->name))) return 4;
        slot = id == PORT_DESTROYED ? &q->backup : &q->nosenders;
    } else if (id == SEND_POSSIBLE || id == DEAD_NAME) {
        slot = &q->watch;
        if (!live(q) && (!sync || !dest || !q->refs)) return 4;
    } else return 4;
    struct port *old = bx_ipc_find(t, *slot);
    if (old && old->once >= 65535) return 19;
    if (dest && disposition == MOVE_SEND_ONCE) --target->once;
    uint32_t returned = 0;
    if (old && old->receive) { ++old->once; returned = old->name; }
    else if (*slot) returned = UINT32_MAX;
    memcpy(p->ram + previous, &returned, 4);
    *slot = dest;
    if (id == NO_SENDERS) {
        q->sync = sync;
        senders_changed(t, q);
    } else if (slot == &q->watch) {
        q->possible = dest && id == SEND_POSSIBLE;
        q->armed = q->possible && sync;
        if (!live(q)) watch_event(t, q, DEAD_NAME);
        else if (q->armed && q->queued < q->limit) watch_event(t, q, SEND_POSSIBLE);
    }
    return 0;
}

static uint32_t reply_port(struct bx_process *p, bool reuse) {
    if (reuse && p->reply_port) {
        struct port *cached = bx_ipc_find(p->task, p->reply_port);
        if (cached && cached->receive) return cached->name;
    }
    struct port *q = allocate(p->task);
    if (!q) return 0;
    if (reuse) {
        p->reply_port = q->name;
        memcpy(p->ram + p->tls + 16, &q->name, 4);
    }
    return q->name;
}

static int port_call(struct bx_process *p, enum call nr, const uint64_t *x) {
    struct bx_task *t = p->task;
    refresh(t);
    if (nr == BX_mach_port_extract_right || nr == BX_task_for_pid || nr == BX_task_name_for_pid ||
        nr == BX_pid_for_task) return bx_ipc_identity(p, nr, x);
    if ((uint32_t)x[0] != BX_TASK_PORT) return 4;
    uint32_t name = x[1];
    uint64_t c = bx_strip(x[2]), d = bx_strip(x[3]);
    if (nr == BX_task_get_special_port || nr == BX_task_set_special_port) {
        if (name != 4) return 4; // TASK_BOOTSTRAP_PORT
        struct port *old = bx_ipc_find(t, t->bootstrap);
        if (nr == BX_task_get_special_port) {
            if (!bx_access(p, c, 4, BX_W)) return 4;
            if (old && old->refs >= 65535) return 19;
            if (old) ++old->refs;
            uint32_t result = old ? old->name : 0;
            memcpy(p->ram + c, &result, 4);
            return 0;
        }
        struct port *next = bx_ipc_find(t, (uint32_t)c);
        if (c && (!next || !next->receive || !next->refs)) return 17;
        // Immovability governs the receive right only. Keep a separate
        // kernel-held reference so the caller can drop its send right.
        if (next) ++next->inflight;
        if (old) { --old->inflight; senders_changed(t, old); }
        t->bootstrap = c;
        return 0;
    }
    if (nr == BX_mach_port_construct) {
        uint64_t opts = bx_strip(x[1]);
        if (!bx_access(p, opts, 8, BX_R) || !bx_access(p, d, 4, BX_W)) return 4;
        uint32_t flags, limit;
        memcpy(&flags, p->ram + opts, 4);
        memcpy(&limit, p->ram + opts + 4, 4);
        if ((flags & ~0x93u) || ((flags & 2) && (!limit || limit > QUEUE_LIMIT))) return 4;
        struct port *q = allocate(t);
        if (!q) return 6;
        q->guarded = flags & 1;
        q->guard = x[2];
        q->immovable = flags & 0x80;
        if (flags & 2) q->limit = limit;
        if (flags & 0x10) q->refs = q->makes = 1;
        bx_ipc_publish(t, q, flags & 0x10);
        memcpy(p->ram + d, &q->name, 4);
        return 0;
    }
    if (nr == BX_mach_port_allocate) {
        if (name != 1 || !bx_access(p, c, 4, BX_W)) return 4;
        struct port *q = allocate(t);
        if (!q) return 6;
        memcpy(p->ram + c, &q->name, 4);
        return 0;
    }
    struct port *q = bx_ipc_find(t, name);
    if (nr == BX_mach_port_type) {
        uint32_t type = 0;
        if (q) {
            if (q->receive) type |= 1u << 17;
            if (q->refs) type |= 1u << (live(q) ? 16 : 20);
            if (q->once) type |= 1u << 18;
            if (q->watch) type |= 1u << 31;
        } else if (name == BX_TASK_PORT || name == HOST_PORT || bx_find_thread(p, name, true))
            type = 1u << 16;
        else return 15;
        if (!bx_access(p, c, 4, BX_W)) return 4;
        memcpy(p->ram + c, &type, 4);
        return 0;
    }
    if (!q) return 15;
    switch (nr) {
    case BX_mach_port_request_notification: return request_notification(p, q, x);
    case BX_mach_port_mod_refs: {
        int delta = (int)x[3];
        if (c == 1 && delta == -1 && q->guarded) return 4;
        if (c == 1 && delta == -1 && q->receive) remove_receive(t, q);
        else if (q->refs && ((c == 0 && live(q)) || (c == 4 && !live(q)))) {
            int64_t total = (int64_t)q->refs + delta;
            if (total < 0 || total + q->inflight > 65535) return 19;
            q->refs = total;
            senders_changed(t, q);
        } else return 17;
        break;
    }
    case BX_mach_port_get_refs: {
        if (!bx_access(p, d, 4, BX_W)) return 4;
        uint32_t n = c == 0 && live(q) ? q->refs : c == 1 ? q->receive :
                     c == 2 ? q->once : c == 4 && !live(q) ? q->refs : 0;
        memcpy(p->ram + d, &n, 4);
        break;
    }
    case BX_mach_port_destruct: {
        int delta = (int)x[2];
        if (!q->receive || (q->guarded && x[3] != q->guard)) return 4;
        if (delta > 0 || (int64_t)q->refs + delta < 0) return 19;
        q->refs += delta;
        remove_receive(t, q);
        break;
    }
    case BX_mach_port_destroy:
        if (q->guarded) return 4;
        q->refs = 0;
        remove_receive(t, q);
        break;
    case BX_mach_port_insert_right:
        if (c != name || !q->receive || (d != MAKE_SEND && d != COPY_SEND) ||
            (d == COPY_SEND && !q->refs) || q->refs >= 65535) return 17;
        ++q->refs;
        if (d == MAKE_SEND) ++q->makes;
        bx_ipc_publish(t, q, d == MAKE_SEND);
        break;
    case BX_mach_port_set_attributes: {
        if (c != 1 || !q->receive || !x[4] || !bx_access(p, d, 4, BX_R)) return 4;
        uint32_t n;
        memcpy(&n, p->ram + d, 4);
        if (!n || n > QUEUE_LIMIT) return 4;
        q->limit = n;
        bx_ipc_publish(t, q, false);
        if (q->armed && q->queued < q->limit) watch_event(t, q, SEND_POSSIBLE);
        pthread_cond_broadcast(&t->change);
        break;
    }
    default: return 4;
    }
    return 0;
}

static struct timespec deadline(unsigned ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000;
    if (ts.tv_nsec >= 1000000000) { ++ts.tv_sec; ts.tv_nsec -= 1000000000; }
    return ts;
}

static bool may_deallocate(struct bx_process *p, uint64_t addr, uint64_t bytes) {
    if (addr < p->heap || addr >= p->heap_end || (addr & (BX_DARWIN_PAGE - 1)) ||
        bytes > p->heap_end - addr) return false;
    for (uint64_t off = 0; off < bytes; off += BX_PAGE) {
        unsigned flags = p->pages[(addr + off) / BX_PAGE];
        if ((flags & (BX_MANAGED | BX_X)) || !(flags & BX_PRESENT)) return false;
    }
    return true;
}

static int enqueue(struct bx_process *p, uint64_t ptr, uint32_t options,
                   uint32_t size, uint32_t timeout) {
    struct bx_task *t = p->task;
    struct header h;
    if (size > MESSAGE_LIMIT) return SEND_TOO_LARGE;
    if (size < sizeof h || !bx_access(p, ptr, size, BX_R)) return SEND_INVALID_DATA;
    memcpy(&h, p->ram + ptr, sizeof h);
    if (h.size != size) return SEND_INVALID_DATA;
    refresh(t);
    struct port *q = bx_ipc_find(t, h.remote);
    if (!q || (!q->receive && !q->remote)) return SEND_INVALID_DEST;
    struct port *reply_right = bx_ipc_find(t, h.local);
    bool ports = (h.bits & COMPLEX) && size >= sizeof h + 16 && !p->ram[ptr + sizeof h + 15];
    if (q->remote || (reply_right && reply_right->remote) || ports) {
        int rc = bx_ipc_transfer(p, ptr, h, options, timeout);
        if (!rc) refresh(t);
        return rc;
    }
    struct timespec until = deadline(timeout);
    while (q->queued >= q->limit && (h.bits & 255) != MOVE_SEND_ONCE) {
        if ((options & 0x20) && q->possible) q->armed = true;
        if (t->stopping || ((options & SEND_TIMEOUT) && !timeout)) return SEND_TIMED_OUT;
        if (p->pending & ~p->sigmask) return SEND_INTERRUPTED;
        int rc = bx_wait(p, options & SEND_TIMEOUT ? &until : NULL);
        if (q->name != h.remote || !q->receive) return SEND_INVALID_DEST;
        if (rc == ETIMEDOUT && q->queued >= q->limit) return SEND_TIMED_OUT;
    }
    // The gate may have been released while waiting for space.
    if (!bx_access(p, ptr, size, BX_R) || memcmp(&h, p->ram + ptr, sizeof h)) return SEND_INVALID_DATA;
    struct port *v = bx_ipc_find(t, h.voucher);
    unsigned disposition = (h.bits >> 16) & 255;
    if ((h.voucher || disposition) && (!v || !v->voucher || !v->refs ||
        v->refs + v->inflight >= 65535 || (disposition != MOVE_SEND && disposition != COPY_SEND)))
        return 0x10000005; // MACH_SEND_INVALID_VOUCHER
    uint32_t remote = h.bits & 255, local = (h.bits >> 8) & 255;
    if (remote == MOVE_SEND_ONCE ? !q->once :
        (remote == COPY_SEND || remote == MOVE_SEND) ? !q->refs :
        (remote != MAKE_SEND && remote != MAKE_SEND_ONCE)) return SEND_INVALID_RIGHT;
    struct port *reply = bx_ipc_find(t, h.local);
    if ((local && (!reply || !reply->receive)) || (!local && h.local)) return SEND_INVALID_REPLY;
    if (local && local != MAKE_SEND_ONCE && local != MAKE_SEND && local != COPY_SEND &&
        local != MOVE_SEND && local != MOVE_SEND_ONCE) return SEND_INVALID_RIGHT;
    if (local && (reply->refs >= 65535 || reply->once >= 65535 ||
         ((local == COPY_SEND || local == MOVE_SEND) && !reply->refs) ||
         (local == MOVE_SEND_ONCE && !reply->once))) return SEND_INVALID_REPLY;
    uint32_t count = 0;
    struct ool desc[OOL_LIMIT];
    size_t cost = sizeof(struct bx_message) + size - sizeof h;
    if (h.bits & COMPLEX) {
        if (size < sizeof h + 4) return SEND_INVALID_DATA;
        memcpy(&count, p->ram + ptr + sizeof h, 4);
        if (count > OOL_LIMIT || count > (size - sizeof h - 4) / sizeof(*desc)) return SEND_INVALID_DATA;
        memcpy(desc, p->ram + ptr + sizeof h + 4, count * sizeof(*desc));
        for (unsigned i = 0; i < count; ++i) {
            struct ool *d = desc + i;
            if (d->type != 1 || d->copy > 1 || d->deallocate > 1) return SEND_INVALID_DATA;
            d->addr = bx_strip(d->addr);
            if (d->bytes > TASK_LIMIT - cost || !bx_access(p, d->addr, d->bytes, BX_R) ||
                (d->deallocate && d->bytes && !may_deallocate(p, d->addr, d->bytes)))
                return SEND_INVALID_MEMORY;
            cost += d->bytes;
        }
    }
    if (cost > TASK_LIMIT - t->ipc->memory) return SEND_TOO_LARGE;
    struct bx_message *msg = malloc(cost);
    if (!msg) return SEND_TOO_LARGE;
    msg->cost = cost;
    msg->count = count;
    msg->seq = 0;
    msg->restore = 0;
    msg->next = NULL;
    msg->header = h;
    msg->header.local = h.remote;
    msg->header.remote = h.local;
    msg->header.bits = (h.bits & COMPLEX) | (MOVE_SEND << 8);
    if (local == MAKE_SEND_ONCE || local == MOVE_SEND_ONCE) {
        if (local == MAKE_SEND_ONCE) ++reply->once;
        msg->header.bits |= MOVE_SEND_ONCE;
    } else if (local) {
        if (local != MOVE_SEND) ++reply->refs;
        if (local == MAKE_SEND) ++reply->makes;
        bx_ipc_publish(t, reply, local == MAKE_SEND);
        msg->header.bits |= MOVE_SEND;
    }
    if (v) {
        ++v->inflight;
        if (disposition == MOVE_SEND) --v->refs;
        msg->header.bits |= MOVE_SEND << 16;
    }
    if (remote == MOVE_SEND_ONCE) --q->once;
    else if (remote == MOVE_SEND) --q->refs;
    memcpy(msg->bytes, p->ram + ptr + sizeof h, size - sizeof h);
    uint8_t *dest = msg->bytes + (size - sizeof h);
    for (unsigned i = 0; i < count; ++i) {
        if (desc[i].bytes) memcpy(dest, p->ram + desc[i].addr, desc[i].bytes);
        dest += desc[i].bytes;
    }
    // Ownership changes only after all descriptors, data, rights and queue
    // capacity have been validated and copied. Unsent buffers stay valid.
    for (unsigned i = 0; i < count; ++i)
        if (desc[i].deallocate && desc[i].bytes) bx_vm_free(p, desc[i].addr, desc[i].bytes);
    bx_ipc_append(t, q, msg);
    if (remote == MOVE_SEND) senders_changed(t, q);
    return 0;
}

static int deliver_message(struct bx_process *p, struct port *q, uint64_t ptr,
                           uint32_t options, uint32_t size) {
    struct bx_task *t = p->task;
    if (!bx_access(p, ptr, size, BX_W)) return RECEIVE_INVALID_DATA;
    struct bx_message *msg = q->head;
    uint32_t n = msg->header.size, aligned = (n + 3) & ~3u;
    if (size < aligned + 8) {
        if ((options & 4) && size >= sizeof(struct header)) memcpy(p->ram + ptr + 4, &n, 4);
        return RECEIVE_TOO_LARGE;
    }
    if (msg->seq) {
        int rc = bx_ipc_import(t, msg, false);
        if (rc) return rc;
    }
    struct ool desc[OOL_LIMIT];
    if (msg->count) {
        memcpy(desc, msg->bytes + 4, msg->count * sizeof(*desc));
        const uint8_t *src = msg->bytes + (n - sizeof msg->header);
        for (unsigned i = 0; i < msg->count; ++i) {
            struct ool *d = desc + i;
            d->addr = 0;
            if (d->bytes && bx_vm_allocate(p, &d->addr, d->bytes, true)) {
                for (unsigned j = 0; j < i; ++j) bx_vm_free(p, desc[j].addr, desc[j].bytes);
                return RECEIVE_INVALID_DATA;
            }
            if (d->bytes) memcpy(p->ram + d->addr, src, d->bytes);
            d->deallocate = 1;
            src += d->bytes;
        }
        memcpy(msg->bytes + 4, desc, msg->count * sizeof(*desc));
    }
    if (msg->restore) {
        struct port *r = bx_ipc_find(t, msg->restore);
        if (!r || !r->held) return RECEIVE_INVALID_DATA;
        r->held = false;
        r->receive = true;
        msg->restore = 0;
    }
    struct header delivered = msg->header;
    if (delivered.voucher) {
        struct port *v = bx_ipc_find(t, delivered.voucher);
        if ((options & 0x800) && v && v->voucher) ++v->refs;
        else {
            delivered.voucher = 0;
            delivered.bits &= ~0x00ff0000u;
        }
    }
    memcpy(p->ram + ptr, &delivered, sizeof delivered);
    memcpy(p->ram + ptr + sizeof msg->header, msg->bytes, n - sizeof msg->header);
    uint32_t trailer[] = {0, 8};
    memcpy(p->ram + ptr + aligned, trailer, sizeof trailer);
    consume(t, q);
    pthread_cond_broadcast(&t->change);
    return 0;
}

static int receive(struct bx_process *p, uint64_t ptr, uint32_t options, uint32_t size,
                   uint32_t name, uint32_t timeout) {
    struct bx_task *t = p->task;
    struct port *q = bx_ipc_find(t, name);
    if (!q || !q->receive) return RECEIVE_INVALID_NAME;
    if (!bx_access(p, ptr, size, BX_W)) return RECEIVE_INVALID_DATA;
    struct timespec until = deadline(timeout);
    for (;;) {
        refresh(t);
        if (!q->receive || q->name != name) return RECEIVE_PORT_DIED;
        int error = bx_ipc_pull(t, q);
        if (error) return error;
        if (q->head) break;
        if (t->stopping || ((options & RECEIVE_TIMEOUT) && !timeout)) return RECEIVE_TIMED_OUT;
        if (p->pending & ~p->sigmask) return RECEIVE_INTERRUPTED;
        int rc = bx_wait(p, options & RECEIVE_TIMEOUT ? &until : NULL);
        if (q->name != name || !q->receive) return RECEIVE_PORT_DIED;
        if (rc == ETIMEDOUT) timeout = 0;
    }
    return deliver_message(p, q, ptr, options, size);
}

// A dispatch2 delete can race a message ready for its final event. Remove
// the message from the port now, retaining the queue's memory charge and
// voucher until the receiver actually copies it out (or closes the queue).
struct bx_message *bx_take_event(struct bx_task *t, uint32_t name) {
    struct port *q = bx_ipc_find(t, name);
    if (!q || !q->receive || bx_ipc_pull(t, q) || !q->head) return NULL;
    struct bx_message *m = q->head;
    q->head = m->next;
    if (!q->head) q->tail = NULL;
    --q->queued;
    m->next = NULL;
    pthread_cond_broadcast(&t->change);
    return m;
}

void bx_drop_event(struct bx_task *t, struct bx_message *held) {
    if (!held) return;
    if (!t->ipc || held->member != t->member || held->cost > t->ipc->memory) { free(held); return; }
    struct port q = {.head = held, .queued = 1};
    consume(t, &q);
}

int bx_port_event(struct bx_process *p, uint32_t name, uint32_t *notes, uint64_t *ext,
                  struct bx_message *held, unsigned *used) {
    refresh(p->task);
    struct port staged = {.head = held, .queued = 1, .receive = true};
    struct port *q = held ? &staged : bx_ipc_find(p->task, name);
    if (held && held->member != p->task->member) { free(held); return -1; }
    if (!q || !q->receive || (!held && bx_ipc_pull(p->task, q))) return -1;
    if (!q->head) return 0;
    if (*notes & RECEIVE) {
        uint32_t n = q->head->header.size;
        if (used && !ext[1]) {
            // Per-receiver scratch survives deletion and rearming, and is
            // not shared by concurrent kevent64 calls on other threads.
            unsigned bytes = (n + 8 + 15) & ~15u;
            if (bytes > BX_EVENT_SPACE - *used) return 0;
            uint64_t base = p->tls + BX_DARWIN_PAGE + BX_TLV_SPACE;
            ext[0] = base + *used;
            ext[1] = bytes;
            *used += bytes;
            memset(p->pages + ext[0] / BX_PAGE, BX_R | BX_W | BX_PRESENT,
                   (*used + BX_PAGE - 1) / BX_PAGE - (ext[0] - base) / BX_PAGE);
        }
        if (!ext[0] || !ext[1]) *notes = RECEIVE_TOO_LARGE;
        else *notes = deliver_message(p, q, bx_strip(ext[0]), *notes, ext[1]);
        if (!*notes || *notes == RECEIVE_TOO_LARGE) ext[1] = n;
    }
    if (held && staged.head) bx_drop_event(p->task, held);
    return 1;
}

// Only user-data vouchers are supported. A voucher is a task-private
// immutable byte string with send references. No host privilege is carried.
static int voucher_call(struct bx_process *p, enum call nr, uint64_t *x) {
    uint64_t buf = bx_strip(x[1]), bytes = x[2], out = bx_strip(x[3]);
    if (!bx_access(p, out, 4, BX_W)) return 4;
    if (nr == BX_mach_voucher_extract_attr_content) {
        struct port *v = bx_ipc_find(p->task, x[0]);
        uint32_t n;
        if (!v || !v->voucher || !v->refs || x[1] != 7 || !bx_access(p, out, 4, BX_R)) return 4;
        memcpy(&n, p->ram + out, 4);
        if (n < v->length || !bx_access(p, bx_strip(x[2]), v->length, BX_W)) return 4;
        memcpy(p->ram + bx_strip(x[2]), v->data, v->length);
        memcpy(p->ram + out, &v->length, 4);
        return 0;
    }
    uint32_t recipe[4];
    if (x[0] != HOST_PORT || bytes < sizeof recipe || bytes > sizeof recipe + VOUCHER_LIMIT ||
        !bx_access(p, buf, bytes, BX_R)) return 4;
    memcpy(recipe, p->ram + buf, sizeof recipe);
    if (recipe[0] != 7 || recipe[1] != 211 || recipe[2] || recipe[3] != bytes - sizeof recipe) return 4;
    struct port *v = bx_ipc_reserve(p->task);
    if (!v) return 6;
    v->receive = false;
    v->voucher = true;
    v->refs = 1;
    v->length = recipe[3];
    memcpy(v->data, p->ram + buf + sizeof recipe, v->length);
    memcpy(p->ram + out, &v->name, 4);
    return 0;
}

static int get_state_message(struct bx_process *p, struct bx_process *q, struct header h,
                             uint64_t ptr, uint32_t limit, uint32_t name) {
    struct port *reply = bx_ipc_find(p->task, name);
    if (h.id != 3603 || h.local != name || !reply || !reply->receive || h.size != 40 ||
        !bx_access(p, ptr, 40, BX_R)) return SEND_INVALID_DEST;
    uint32_t flavor, n;
    memcpy(&flavor, p->ram + ptr + 32, 4);
    memcpy(&n, p->ram + ptr + 36, 4);
    uint32_t capacity = flavor == 6 ? 68 : flavor == 1 ? 70 : flavor == 17 ? 132 : 0;
    if (limit < 48 + 4 * capacity) return RECEIVE_TOO_LARGE;
    if (!bx_access(p, ptr, 48 + 4 * capacity, BX_W)) return RECEIVE_INVALID_DATA;
    uint32_t kr = bx_thread_state(p, q, false, flavor, ptr + 40, ptr + 36);
    if (kr) n = 0;
    else memcpy(&n, p->ram + ptr + 36, 4);
    struct header result = {(MOVE_SEND_ONCE << 8), 40 + 4 * n, 0, name, 0, h.id + 100};
    memcpy(p->ram + ptr, &result, sizeof result);
    memcpy(p->ram + ptr + 32, &kr, 4);
    memcpy(p->ram + ptr + 36, &n, 4);
    uint32_t trailer[] = {0, 8};
    memcpy(p->ram + ptr + result.size, trailer, 8);
    return 0;
}

static int mach_msg(struct bx_process *p, uint64_t ptr, uint32_t options, uint32_t send,
                    uint32_t recv, uint32_t name, uint32_t timeout) {
    if (options & SEND) {
        if (send == 40 && (options & RECEIVE) && bx_access(p, ptr, 40, BX_R)) {
            struct header h;
            memcpy(&h, p->ram + ptr, sizeof h);
            struct bx_process *q = bx_find_thread(p, h.remote, true);
            if (q) return get_state_message(p, q, h, ptr, recv, name);
        }
        int rc = enqueue(p, ptr, options, send, timeout);
        if (rc) return rc;
    }
    if (options & RECEIVE) return receive(p, ptr, options, recv, name, timeout);
    return 0;
}

uint64_t bx_mach_trap(struct bx_process *p, int32_t nr, const uint64_t *x) {
    switch (nr) {
    case -3: {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    }
    case -16: return port_call(p, BX_mach_port_allocate, x);
    case -18: return bx_port_deallocate(p, x[0], x[1]);
    case -19: return port_call(p, BX_mach_port_mod_refs, x);
    case -21: return port_call(p, BX_mach_port_insert_right, x);
    case -24: return port_call(p, BX_mach_port_construct, x);
    case -25: return port_call(p, BX_mach_port_destruct, x);
    case -44: return port_call(p, BX_task_name_for_pid, x);
    case -45: return port_call(p, BX_task_for_pid, x);
    case -46: return port_call(p, BX_pid_for_task, x);
    case -76: return port_call(p, BX_mach_port_type, x);
    case -77: return port_call(p, BX_mach_port_request_notification, x);
    case -26: return reply_port(p, false);
    case -27: return p->port;
    case -28: return BX_TASK_PORT;
    case -29: return HOST_PORT;
    case -31: return mach_msg(p, bx_strip(x[0]), x[1], x[2], x[3], x[4], x[5]);
    case -47: {
        uint64_t ptr = bx_strip(x[0]);
        if ((x[1] & SEND) && bx_access(p, ptr, sizeof(struct header), BX_R | BX_W)) {
            struct header h = {x[2], x[2] >> 32, x[3], x[3] >> 32, x[4], x[4] >> 32};
            memcpy(p->ram + ptr, &h, sizeof h);
        }
        return mach_msg(p, ptr, x[1], x[2] >> 32, x[6], x[5] >> 32, x[7]);
    }
    default: return 4;
    }
}

int bx_mach_call(struct bx_process *p, enum call nr, uint64_t *out) {
    uint64_t *x = p->cpu.x;
    switch (nr) {
    case BX_host_create_mach_voucher: case BX_mach_voucher_extract_attr_content:
        *out = voucher_call(p, nr, x); break;
    case BX_mach_msg:
        *out = bx_mach_trap(p, -31, x);
        if (*out == SEND_INTERRUPTED && !(x[1] & 0x40)) bx_restart(p, true, out);
        if (*out == RECEIVE_INTERRUPTED && !(x[1] & 0x400) && bx_restart(p, true, out)) {
            // A combined send/receive has already enqueued the request.
            p->cpu.x[1] &= ~(uint64_t)SEND;
            p->cpu.x[2] = 0;
        }
        break;
    case BX_mach_reply_port: case BX_mig_get_reply_port:
        *out = reply_port(p, nr == BX_mig_get_reply_port); break;
    case BX_mig_dealloc_reply_port: {
        struct port *q = bx_ipc_find(p->task, x[0]);
        if (q && q->name == p->reply_port) remove_receive(p->task, q);
        p->reply_port = 0;
        memset(p->ram + p->tls + 16, 0, 4);
        break;
    }
    case BX_mach_host_self: *out = HOST_PORT; break;
    case BX_mach_error_string: {
        const char *s = x[0] == 0 ? "success" : x[0] == 1 ? "invalid address" :
                        x[0] == 4 ? "invalid argument" : x[0] == 15 ? "invalid name" :
                        x[0] == SEND_TIMED_OUT ? "send timed out" :
                        x[0] == RECEIVE_TIMED_OUT ? "receive timed out" : "Mach IPC error";
        *out = p->tls + 9472;
        memcpy(p->ram + *out, s, strlen(s) + 1);
        break;
    }
    default: *out = port_call(p, nr, x); break;
    }
    return -1;
}

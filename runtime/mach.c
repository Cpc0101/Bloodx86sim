#define _GNU_SOURCE
#include "loader.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A finite, task-local Mach IPC space. Port names are monotonically
// allocated and never used as host FDs, kernel ports or host addresses.
enum {
    PORTS = 512, QUEUE_LIMIT = 1024, VOUCHER_LIMIT = 256, MESSAGE_LIMIT = 1 << 20, TASK_LIMIT = 64 << 20,
    OOL_LIMIT = 32, HOST_PORT = 0x100,
    SEND = 1, RECEIVE = 2, SEND_TIMEOUT = 0x10, RECEIVE_TIMEOUT = 0x100,
    SEND_INVALID_DATA = 0x10000002, SEND_INVALID_DEST = 0x10000003,
    SEND_TIMED_OUT = 0x10000004, SEND_INVALID_REPLY = 0x10000009,
    SEND_INVALID_RIGHT = 0x1000000a, SEND_INVALID_MEMORY = 0x1000000c,
    SEND_TOO_LARGE = 0x1000000e, RECEIVE_INVALID_NAME = 0x10004002,
    RECEIVE_TIMED_OUT = 0x10004003, RECEIVE_TOO_LARGE = 0x10004004,
    RECEIVE_PORT_DIED = 0x10004009, RECEIVE_INVALID_DATA = 0x10004008,
    MOVE_SEND = 17, MOVE_SEND_ONCE = 18, COPY_SEND = 19, MAKE_SEND = 20, MAKE_SEND_ONCE = 21
};
#define COMPLEX UINT32_C(0x80000000)

struct header {
    uint32_t bits, size, remote, local, voucher, id;
};
struct ool {
    uint64_t addr;
    uint8_t deallocate, copy, pad, type;
    uint32_t bytes;
};
_Static_assert(sizeof(struct header) == 24 && sizeof(struct ool) == 16, "Darwin Mach message ABI");

struct message {
    struct message *next;
    size_t cost;
    uint32_t count;
    struct header header;
    uint8_t bytes[];
};
struct port {
    uint32_t name, refs, once, limit, queued;
    bool receive, voucher;
    uint32_t length, inflight;
    uint8_t data[VOUCHER_LIMIT];
    struct message *head, *tail;
};
struct bx_ipc {
    struct port ports[PORTS];
    size_t memory;
};

static struct port *find(struct bx_task *t, uint32_t name) {
    if (!name || !t->ipc) return NULL;
    for (unsigned i = 0; i < PORTS; ++i)
        if (t->ipc->ports[i].name == name) return t->ipc->ports + i;
    return NULL;
}

static struct port *allocate(struct bx_task *t) {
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

static void consume(struct bx_task *t, struct port *q) {
    struct message *msg = q->head;
    q->head = msg->next;
    if (!q->head) q->tail = NULL;
    --q->queued;
    if (msg->header.voucher) {
        struct port *v = find(t, msg->header.voucher);
        if (v && v->voucher && v->inflight && !--v->inflight && !v->refs) v->name = 0;
    }
    t->ipc->memory -= msg->cost;
    free(msg);
}

static void remove_receive(struct bx_task *t, struct port *q) {
    while (q->head) consume(t, q);
    q->receive = false;
    q->once = 0;
    if (!q->refs && !q->inflight) q->name = 0;
    pthread_cond_broadcast(&t->change);
}

void bx_ipc_close(struct bx_task *t) {
    if (!t->ipc) return;
    for (unsigned i = 0; i < PORTS; ++i) {
        struct port *q = t->ipc->ports + i;
        while (q->head) consume(t, q);
    }
    free(t->ipc);
}

int bx_port_deallocate(struct bx_process *p, uint32_t task, uint32_t name) {
    if (task != BX_TASK_PORT) return 4;
    if (bx_share_port_drop(p, name)) return 0;
    if (name == task || name == HOST_PORT || bx_find_thread(p, name, true)) return 0;
    struct port *q = find(p->task, name);
    if (!q) return 15;
    if (q->refs) --q->refs;
    else if (q->once) --q->once;
    else return 17;
    if (!q->refs && !q->inflight && !q->receive) q->name = 0;
    return 0;
}

static uint32_t reply_port(struct bx_process *p, bool reuse) {
    if (reuse && p->reply_port) {
        struct port *cached = find(p->task, p->reply_port);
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
    if ((uint32_t)x[0] != BX_TASK_PORT) return 4;
    uint32_t name = x[1];
    uint64_t c = bx_strip(x[2]), d = bx_strip(x[3]);
    if (nr == BX_mach_port_allocate) {
        if (name != 1 || !bx_access(p, c, 4, BX_W)) return 4;
        struct port *q = allocate(t);
        if (!q) return 6;
        memcpy(p->ram + c, &q->name, 4);
        return 0;
    }
    struct port *q = find(t, name);
    if (nr == BX_mach_port_type) {
        uint32_t type = 0;
        if (q) {
            if (q->receive) type |= 1u << 17;
            if (q->refs) type |= 1u << (q->receive || q->voucher ? 16 : 20);
            if (q->once) type |= 1u << 18;
        } else if (name == BX_TASK_PORT || name == HOST_PORT || bx_find_thread(p, name, true))
            type = 1u << 16;
        else return 15;
        if (!bx_access(p, c, 4, BX_W)) return 4;
        memcpy(p->ram + c, &type, 4);
        return 0;
    }
    if (!q) return 15;
    switch (nr) {
    case BX_mach_port_mod_refs: {
        int delta = (int)x[3];
        if (c == 1 && delta == -1 && q->receive) remove_receive(t, q);
        else if ((c == 0 && (q->receive || q->voucher)) || (c == 4 && !q->receive && !q->voucher)) {
            int64_t total = (int64_t)q->refs + delta;
            if (total < 0 || total + q->inflight > 65535) return 19;
            q->refs = total;
            if (!q->refs && !q->inflight && !q->receive) q->name = 0;
        } else return 17;
        break;
    }
    case BX_mach_port_get_refs: {
        if (!bx_access(p, d, 4, BX_W)) return 4;
        uint32_t n = c == 0 && (q->receive || q->voucher) ? q->refs : c == 1 ? q->receive :
                     c == 2 ? q->once : c == 4 && !q->receive && !q->voucher ? q->refs : 0;
        memcpy(p->ram + d, &n, 4);
        break;
    }
    case BX_mach_port_destroy:
        q->refs = 0;
        remove_receive(t, q);
        break;
    case BX_mach_port_insert_right:
        if (c != name || !q->receive || (d != MAKE_SEND && d != COPY_SEND) ||
            (d == COPY_SEND && !q->refs) || q->refs >= 65535) return 17;
        ++q->refs;
        break;
    case BX_mach_port_set_attributes: {
        if (c != 1 || !q->receive || !x[4] || !bx_access(p, d, 4, BX_R)) return 4;
        uint32_t n;
        memcpy(&n, p->ram + d, 4);
        if (!n || n > QUEUE_LIMIT) return 4;
        q->limit = n;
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
    struct port *q = find(t, h.remote);
    if (!q || !q->receive) return SEND_INVALID_DEST;
    struct timespec until = deadline(timeout);
    while (q->queued >= q->limit) {
        if (t->stopping || ((options & SEND_TIMEOUT) && !timeout)) return SEND_TIMED_OUT;
        int rc = bx_wait(p, options & SEND_TIMEOUT ? &until : NULL);
        if (q->name != h.remote || !q->receive) return SEND_INVALID_DEST;
        if (rc == ETIMEDOUT && q->queued >= q->limit) return SEND_TIMED_OUT;
    }
    // The gate may have been released while waiting for space.
    if (!bx_access(p, ptr, size, BX_R) || memcmp(&h, p->ram + ptr, sizeof h)) return SEND_INVALID_DATA;
    struct port *v = find(t, h.voucher);
    unsigned disposition = (h.bits >> 16) & 255;
    if ((h.voucher || disposition) && (!v || !v->voucher || !v->refs ||
        v->refs + v->inflight >= 65535 || (disposition != MOVE_SEND && disposition != COPY_SEND)))
        return 0x10000005; // MACH_SEND_INVALID_VOUCHER
    uint32_t remote = h.bits & 255, local = (h.bits >> 8) & 255;
    if (remote == MOVE_SEND_ONCE ? !q->once :
        (remote == COPY_SEND || remote == MOVE_SEND) ? !q->refs :
        (remote != MAKE_SEND && remote != MAKE_SEND_ONCE)) return SEND_INVALID_RIGHT;
    struct port *reply = find(t, h.local);
    if ((local && (!reply || !reply->receive)) || (!local && h.local)) return SEND_INVALID_REPLY;
    if (local && local != MAKE_SEND_ONCE && local != MAKE_SEND && local != COPY_SEND &&
        local != MOVE_SEND && local != MOVE_SEND_ONCE) return SEND_INVALID_RIGHT;
    if (local && (reply->refs >= 65535 || reply->once >= 65535 ||
         ((local == COPY_SEND || local == MOVE_SEND) && !reply->refs) ||
         (local == MOVE_SEND_ONCE && !reply->once))) return SEND_INVALID_REPLY;
    uint32_t count = 0;
    struct ool desc[OOL_LIMIT];
    size_t cost = sizeof(struct message) + size - sizeof h;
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
    struct message *msg = malloc(cost);
    if (!msg) return SEND_TOO_LARGE;
    msg->cost = cost;
    msg->count = count;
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
    if (q->tail) q->tail->next = msg;
    else q->head = msg;
    q->tail = msg;
    ++q->queued;
    t->ipc->memory += cost;
    pthread_cond_broadcast(&t->change);
    return 0;
}

static int receive(struct bx_process *p, uint64_t ptr, uint32_t options, uint32_t size,
                   uint32_t name, uint32_t timeout) {
    struct bx_task *t = p->task;
    struct port *q = find(t, name);
    if (!q || !q->receive) return RECEIVE_INVALID_NAME;
    if (!bx_access(p, ptr, size, BX_W)) return RECEIVE_INVALID_DATA;
    struct timespec until = deadline(timeout);
    while (!q->head) {
        if (t->stopping || ((options & RECEIVE_TIMEOUT) && !timeout)) return RECEIVE_TIMED_OUT;
        int rc = bx_wait(p, options & RECEIVE_TIMEOUT ? &until : NULL);
        if (q->name != name || !q->receive) return RECEIVE_PORT_DIED;
        if (rc == ETIMEDOUT && !q->head) return RECEIVE_TIMED_OUT;
    }
    if (!bx_access(p, ptr, size, BX_W)) return RECEIVE_INVALID_DATA;
    struct message *msg = q->head;
    uint32_t n = msg->header.size, aligned = (n + 3) & ~3u;
    if (size < aligned + 8) {
        if ((options & 4) && size >= sizeof(struct header)) memcpy(p->ram + ptr + 4, &n, 4);
        return RECEIVE_TOO_LARGE;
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
    struct header delivered = msg->header;
    if (delivered.voucher) {
        struct port *v = find(t, delivered.voucher);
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

// Nonblocking EVFILT_MACHPORT delivery. A missing receive buffer leaves
// the message (including any voucher reference) on the port for mach_msg.
int bx_port_event(struct bx_process *p, uint32_t name, uint32_t *notes, uint64_t *ext) {
    struct port *q = find(p->task, name);
    if (!q || !q->receive) return -1;
    if (!q->head) return 0;
    if (*notes & RECEIVE) {
        uint32_t n = q->head->header.size;
        if (!ext[0] || !ext[1]) *notes = RECEIVE_TOO_LARGE;
        else *notes = receive(p, bx_strip(ext[0]), *notes | RECEIVE_TIMEOUT, ext[1], name, 0);
        if (!*notes || *notes == RECEIVE_TOO_LARGE) ext[1] = n;
    }
    return 1;
}

// Only user-data vouchers are supported. A voucher is a task-private
// immutable byte string with send references. No host privilege is carried.
static int voucher_call(struct bx_process *p, enum call nr, uint64_t *x) {
    uint64_t buf = bx_strip(x[1]), bytes = x[2], out = bx_strip(x[3]);
    if (!bx_access(p, out, 4, BX_W)) return 4;
    if (nr == BX_mach_voucher_extract_attr_content) {
        struct port *v = find(p->task, x[0]);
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
    struct port *v = allocate(p->task);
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
    struct port *reply = find(p->task, name);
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
    case BX_mach_msg: *out = bx_mach_trap(p, -31, x); break;
    case BX_mach_reply_port: case BX_mig_get_reply_port:
        *out = reply_port(p, nr == BX_mig_get_reply_port); break;
    case BX_mig_dealloc_reply_port: {
        struct port *q = find(p->task, x[0]);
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

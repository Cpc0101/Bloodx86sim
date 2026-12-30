// Task-local Darwin sockets. All endpoints, queues and port reservations
// belong to one bx_storage. No guest address reaches the Linux network.
#include "storage.h"
#include <stdlib.h>
#include <string.h>

enum { LOCAL = 1, INET = 2, INET6 = 30, STREAM = 1, DGRAM = 2,
       MAX_QUEUED = 128, MAX_BYTES = 65536, MAX_DGRAM = 65507,
       PEEK = 2, DONTWAIT = 0x80, NOSIGNAL = 0x80000 };
struct endpoint {
    unsigned family, port;
    union { uint8_t ip[16]; char path[105]; };
};
struct packet {
    struct packet *next;
    struct endpoint source;
    size_t pos, len;
    uint8_t data[];
};
struct bx_socket {
    struct endpoint local, remote;
    unsigned type, queued, used, backlog, pending;
    bool bound, listening, connected, read_end, write_end, closed;
    bool unlinked, v6only, reuse, reuseport, nosigpipe, nodelay;
    struct bx_socket *next, *peer, *head, *tail, *next_child;
    struct packet *first, *last;
};

static void drop_packet(struct bx_socket *s) {
    struct packet *pkt = s->first;
    s->used -= pkt->len - pkt->pos;
    --s->queued;
    s->first = pkt->next;
    if (!s->first) s->last = NULL;
    free(pkt);
}

void bx_socket_cancel(struct bx_task *task, struct bx_socket *s) {
    if (s->closed) return;
    s->closed = true;
    if (s->bound) {
        struct bx_socket **link = &task->fs->bound;
        while (*link != s) link = &(*link)->next;
        *link = s->next;
    }
    if (s->peer) s->peer->peer = NULL;
    while (s->head) {
        struct bx_socket *child = s->head;
        s->head = child->next_child;
        bx_socket_close(task, child);
    }
    while (s->first) drop_packet(s);
    pthread_cond_broadcast(&task->change);
}

void bx_socket_close(struct bx_task *task, struct bx_socket *s) {
    bx_socket_cancel(task, s);
    --task->fs->sockets;
    free(s);
}

static struct bx_socket *create(struct bx_storage *fs, unsigned family, unsigned type) {
    // Include connections queued for accept in the per-task limit.
    if (fs->sockets >= 2 * BX_FDS) return NULL;
    struct bx_socket *s = calloc(1, sizeof *s);
    if (s) {
        ++fs->sockets;
        s->local.family = family;
        s->type = type;
    }
    return s;
}

static void pair(struct bx_socket *a, struct bx_socket *b) {
    a->peer = b;
    b->peer = a;
    a->connected = b->connected = true;
}

static int socket_open(struct bx_process *p, bool local, const uint64_t *x, uint64_t *out) {
    unsigned family = x[0], type = x[1], protocol = x[2];
    uint64_t dest = local ? bx_strip(x[3]) : 0;
    if (local ? family != LOCAL : family != INET && family != INET6 && family != LOCAL) return 47;
    if (!local && family == LOCAL && type != STREAM) return 44;
    if (type != STREAM && type != DGRAM) return 44;
    if (protocol && (family == LOCAL || protocol != (type == STREAM ? 6u : 17u))) return 43;
    if (local && !bx_access(p, dest, 8, BX_W)) return 14;
    struct bx_socket *s = create(p->task->fs, family, type);
    if (!s) return 12;
    int fd = bx_socket_fd(p, s);
    if (fd < 0) { bx_socket_close(p->task, s); return 24; }
    if (!local) {
        *out = fd;
        return 0;
    }
    struct bx_socket *other = create(p->task->fs, family, type);
    int second = other ? bx_socket_fd(p, other) : -1;
    if (second < 0) {
        uint64_t handle = fd;
        bx_files(p, 6, &handle, out);
        int error = other ? 24 : 12;
        if (other) bx_socket_close(p->task, other);
        return error;
    }
    pair(s, other);
    s->remote.family = other->remote.family = LOCAL;
    uint32_t fds[] = {fd, second};
    memcpy(p->ram + dest, fds, 8);
    return 0;
}

static bool wildcard(const struct endpoint *a) {
    return a->family != LOCAL && !memcmp(a->ip, (uint8_t[16]){0}, 16);
}

static bool loopback(const struct endpoint *a) {
    if (a->family == INET) return a->ip[0] == 127;
    return !memcmp(a->ip, (uint8_t[16]){[15] = 1}, 16);
}

static void make_loopback(struct endpoint *a) {
    if (a->family == INET) {
        a->ip[0] = 127;
        a->ip[3] = 1;
    } else a->ip[15] = 1;
}

static struct endpoint mapped(struct endpoint a) {
    memcpy(a.ip + 12, a.ip, 4);
    memset(a.ip, 0, 10);
    a.ip[10] = a.ip[11] = 255;
    a.family = INET6;
    return a;
}

static int address_in(struct bx_process *p, unsigned family, uint64_t mem, uint32_t size,
                      struct endpoint *a) {
    uint64_t addr = bx_strip(mem);
    unsigned need = family == LOCAL ? size : family == INET ? 16 : 28;
    if (size < need || size > 255 || (family == LOCAL && (size < 3 || size > 106))) return 22;
    if (!bx_access(p, addr, need, BX_R)) return 14;
    const uint8_t *src = p->ram + addr;
    if (src[1] != family) return 47;
    if (family == LOCAL) {
        if (!src[2]) return 22;
        *a = (struct endpoint){.family = LOCAL};
        memcpy(a->path, src + 2, size - 2);
        return 0;
    }
    *a = (struct endpoint){.family = family, .port = (src[2] << 8) | src[3]};
    memcpy(a->ip, src + (family == INET ? 4 : 8), family == INET ? 4 : 16);
    return 0;
}

static int address_out(struct bx_process *p, const struct endpoint *a, uint64_t mem, uint64_t len) {
    uint64_t addr = bx_strip(mem), size = bx_strip(len);
    if (!addr) return 0;
    if (!bx_access(p, size, 4, BX_R | BX_W)) return 14;
    uint32_t cap, n = a->family == INET ? 16 : a->family == INET6 ? 28 : 2 + strlen(a->path);
    memcpy(&cap, p->ram + size, 4);
    if (cap > n) cap = n;
    if (!bx_access(p, addr, cap, BX_W)) return 14;
    uint8_t buf[106] = {n, a->family, a->port >> 8, a->port};
    if (a->family == LOCAL) memcpy(buf + 2, a->path, n - 2);
    else memcpy(buf + (n == 16 ? 4 : 8), a->ip, n == 16 ? 4 : 16);
    if (cap) memcpy(p->ram + addr, buf, cap);
    memcpy(p->ram + size, &n, 4);
    return 0;
}

static struct bx_socket *by_path(struct bx_storage *fs, const char *path) {
    for (struct bx_socket *s = fs->bound; s; s = s->next)
        if (s->local.family == LOCAL && !s->unlinked && !strcmp(s->local.path, path)) return s;
    return NULL;
}

int bx_socket_unlink(struct bx_storage *fs, const char *path) {
    struct bx_socket *s = by_path(fs, path);
    if (!s) return 2;
    s->unlinked = true;
    return 0;
}

static bool conflict(struct bx_storage *fs, struct bx_socket *s, const struct endpoint *addr) {
    for (struct bx_socket *b = fs->bound; b; b = b->next) {
        if (b->type != s->type || b->local.port != addr->port) continue;
        if (b->local.family != addr->family) {
            // A dual-stack listener bound first already owns the IPv4
            // wildcard. An existing IPv4 listener keeps priority when
            // a second application binds the IPv6 wildcard afterwards.
            if (addr->family == INET && !b->v6only && wildcard(&b->local)) return true;
            continue;
        }
        if (s->reuseport && b->reuseport) continue;
        if (!memcmp(addr->ip, b->local.ip, 16)) return true;
        if ((wildcard(addr) || wildcard(&b->local)) && !(s->reuse && b->reuse)) return true;
    }
    return false;
}

static int reserve(struct bx_storage *fs, struct bx_socket *s, struct endpoint address) {
    if (s->bound || s->connected) return 22;
    if (address.family == LOCAL) {
        if (!address.path[0]) return 22;
        if (by_path(fs, address.path)) return 48;
    } else if (!wildcard(&address) && !loopback(&address)) return 49;
    else if (address.port) {
        if (conflict(fs, s, &address)) return 48;
    } else {
        for (unsigned n = 0; n < BX_FDS + 1; ++n) {
            address.port = 49152 + (fs->next_port++ & 16383);
            if (!conflict(fs, s, &address)) break;
            if (n == BX_FDS) return 48;
        }
    }
    s->local = address;
    s->bound = true;
    s->next = fs->bound;
    fs->bound = s;
    return 0;
}

static struct bx_socket *route(struct bx_storage *fs, const struct endpoint *addr, unsigned type) {
    if (addr->family == LOCAL) {
        struct bx_socket *s = by_path(fs, addr->path);
        return s && s->listening && s->type == type ? s : NULL;
    }
    struct bx_socket *any = NULL, *dual = NULL;
    for (struct bx_socket *s = fs->bound; s; s = s->next) {
        if (s->local.port != addr->port || type != s->type || (type == STREAM && !s->listening))
            continue;
        if (s->local.family == addr->family) {
            if (!memcmp(s->local.ip, addr->ip, 16)) return s;
            if (wildcard(&s->local)) any = s;
        } else if (addr->family == INET && !s->v6only && wildcard(&s->local)) dual = s;
    }
    return any ? any : dual;
}

static int connect_local(struct bx_process *p, struct bx_socket *s, struct endpoint addr) {
    if (s->listening) return 22;
    if (s->connected && s->type == STREAM) return 56;
    if (wildcard(&addr)) make_loopback(&addr);
    if (addr.family != LOCAL && !loopback(&addr)) return 51;
    if (!s->bound && addr.family != LOCAL) {
        struct endpoint local = s->local;
        make_loopback(&local);
        int err = reserve(p->task->fs, s, local);
        if (err) return err;
    }
    if (s->type == DGRAM) {
        s->connected = true;
        s->remote = addr;
        return 0;
    }
    struct bx_socket *listener = route(p->task->fs, &addr, STREAM);
    if (!listener || listener->pending >= listener->backlog) return 61;
    struct bx_socket *child = create(p->task->fs, listener->local.family, STREAM);
    if (!child) return 12;
    struct endpoint local = s->local;
    if (wildcard(&local)) make_loopback(&local);
    bool dual = addr.family != child->local.family;
    child->remote = dual ? mapped(local) : local;
    child->local = dual ? mapped(addr) : addr;
    s->remote = addr;
    pair(s, child);
    if (listener->tail) listener->tail->next_child = child;
    else listener->head = child;
    listener->tail = child;
    ++listener->pending;
    pthread_cond_broadcast(&p->task->change);
    return 0;
}

static int wait_for_io(struct bx_process *p, bool nonblock) {
    if (nonblock) return 35;
    if (p->task->stopping || (p->pending & ~p->sigmask)) return 4;
    bx_wait(p, NULL);
    return 0;
}

static int accept_local(struct bx_process *p, struct bx_socket *s, bool nonblock,
                        const uint64_t *x, uint64_t *out) {
    if (!s->listening) return 22;
    while (!s->head) {
        if (s->closed) return 9;
        int err = wait_for_io(p, nonblock);
        if (err) return err;
    }
    struct bx_socket *child = s->head;
    int err = address_out(p, &child->remote, x[1], x[2]);
    if (err) return err;
    int fd = bx_socket_fd(p, child);
    if (fd < 0) return 24;
    s->head = child->next_child;
    child->next_child = NULL;
    if (!s->head) s->tail = NULL;
    --s->pending;
    *out = fd;
    return 0;
}

static bool room(const struct bx_socket *s) {
    return s->queued < MAX_QUEUED && s->used < MAX_BYTES;
}

int bx_socket_poll(struct bx_socket *s, unsigned events, uint64_t *amount) {
    if (s->listening) {
        *amount = s->pending;
        return s->pending ? events & 1 : 0;
    }
    if (!s->connected && s->type == STREAM) return 0;
    bool end = s->read_end || (s->type == STREAM && (!s->peer || s->peer->write_end));
    bool writable = !s->write_end && (s->type == DGRAM ||
                    (s->peer && !s->peer->read_end && room(s->peer)));
    *amount = (events & 1) ? s->used : writable ? (s->peer ? MAX_BYTES - s->peer->used : MAX_BYTES) : 0;
    return ((s->first || end) ? events & 1 : 0) | (writable ? events & 4 : 0) |
           ((s->type == STREAM && !s->peer) ? 16 : 0);
}

static int send_local(struct bx_process *p, struct bx_socket *s, bool nonblock, bool nosigpipe,
                      const uint64_t *x, uint64_t *out) {
    size_t n = x[2];
    uint64_t addr = bx_strip(x[1]);
    unsigned flags = x[3];
    if (flags & ~(DONTWAIT | NOSIGNAL)) return 45;
    if (n > INT32_MAX || (s->type == DGRAM && n > MAX_DGRAM)) return 40;
    if (s->type == STREAM && !s->connected) return 57;
    if (s->type == STREAM && !n) return 0;
    struct endpoint target = s->remote, source = s->local;
    bool udp = s->type == DGRAM && s->local.family != LOCAL;
    if (udp) {
        if (x[4]) {
            int err = address_in(p, s->local.family, x[4], x[5], &target);
            if (err) return err;
        } else if (!s->connected) return 39;
        if (wildcard(&target)) make_loopback(&target);
        if (!loopback(&target)) return 51;
        if (!s->bound) {
            int err = reserve(p->task->fs, s, source);
            if (err) return err;
            source = s->local;
        }
        if (wildcard(&source)) make_loopback(&source);
    } else if (x[4]) return 56;
    for (;;) {
        if (s->closed) return 9;
        struct bx_socket *dest = udp ? route(p->task->fs, &target, DGRAM) : s->peer;
        if (!bx_access(p, addr, n, BX_R)) return 14;
        if (s->write_end || (!udp && (!dest || dest->read_end))) {
            if (!nosigpipe && !s->nosigpipe && !(flags & NOSIGNAL)) bx_signal_queue(p, 13);
            return 32;
        }
        if (udp && (!dest || dest->read_end)) { *out = n; return 0; }
        struct endpoint from = dest->local.family == source.family ? source : mapped(source);
        if (udp && dest->connected && (dest->remote.port != from.port ||
            memcmp(dest->remote.ip, from.ip, 16))) { *out = n; return 0; }
        if (room(dest) && (s->type == STREAM || MAX_BYTES - dest->used >= n)) {
            if (n > MAX_BYTES - dest->used) n = MAX_BYTES - dest->used;
            struct packet *pkt = malloc(sizeof *pkt + n);
            if (!pkt) return 55;
            *pkt = (struct packet){.source = from, .len = n};
            if (n) memcpy(pkt->data, p->ram + addr, n);
            if (dest->last) dest->last->next = pkt;
            else dest->first = pkt;
            dest->last = pkt;
            dest->used += n;
            ++dest->queued;
            *out = n;
            pthread_cond_broadcast(&p->task->change);
            return 0;
        }
        int err = wait_for_io(p, nonblock || (flags & DONTWAIT));
        if (err) return err;
    }
}

static int receive(struct bx_process *p, struct bx_socket *s, bool nonblock,
                   const uint64_t *x, uint64_t *out) {
    uint64_t addr = bx_strip(x[1]);
    size_t n = x[2];
    unsigned flags = x[3];
    if (flags & ~(PEEK | DONTWAIT)) return 45;
    if (n > INT32_MAX) return 22;
    if (s->type == STREAM && !s->connected) return 57;
    if (s->type == STREAM && !n) return 0;
    while (!s->first) {
        if (s->closed) return 9;
        if (s->read_end || ((s->type == STREAM || s->local.family == LOCAL) &&
            (!s->peer || s->peer->write_end))) return 0;
        int err = wait_for_io(p, nonblock || (flags & DONTWAIT));
        if (err) return err;
    }
    size_t ready = s->type == DGRAM ? s->first->len : s->used;
    if (n > ready) n = ready;
    if (!bx_access(p, addr, n, BX_W)) return 14;
    int err = address_out(p, &s->first->source, x[4], x[5]);
    if (err) return err;
    size_t done = 0;
    struct packet *pkt = s->first;
    do {
        size_t take = pkt->len - pkt->pos;
        if (take > n - done) take = n - done;
        if (take) memcpy(p->ram + addr + done, pkt->data + pkt->pos, take);
        done += take;
        if (flags & PEEK) pkt = pkt->next;
        else {
            pkt->pos += take;
            s->used -= take;
            if (pkt->pos == pkt->len || s->type == DGRAM) drop_packet(s);
            pkt = s->first;
        }
    } while (pkt && done < n && s->type == STREAM);
    *out = done;
    if (!(flags & PEEK)) pthread_cond_broadcast(&p->task->change);
    return 0;
}

static int option(struct bx_process *p, struct bx_socket *s, const uint64_t *x, bool write) {
    int level = x[1], opt = x[2];
    uint64_t data = bx_strip(x[3]), len = bx_strip(x[4]);
    bool *bit = NULL;
    uint32_t value = 0;
    if (level == 0xffff) {
        switch (opt) {
        case 2: value = s->listening; break;
        case 4: bit = &s->reuse; break;
        case 0x200: bit = &s->reuseport; break;
        case 0x1001: case 0x1002: value = MAX_BYTES; break;
        case 0x1007: value = 0; break;
        case 0x1008: value = s->type; break;
        case 0x1022: bit = &s->nosigpipe; break;
        default: return 42;
        }
    } else if (level == 41 && opt == 27 && s->local.family == INET6) {
        if (write && (s->bound || s->connected)) return 22;
        bit = &s->v6only;
    } else if (level == 6 && opt == 1 && s->type == STREAM) bit = &s->nodelay;
    else return 42;
    if (write) {
        if (!bit) return 42;
        if ((uint32_t)len < 4) return 22;
        if (!bx_access(p, data, 4, BX_R)) return 14;
        memcpy(&value, p->ram + data, 4);
        *bit = value != 0;
    } else {
        if (bit) value = *bit;
        if (!bx_access(p, len, 4, BX_R | BX_W)) return 14;
        uint32_t n;
        memcpy(&n, p->ram + len, 4);
        if (n > 4) n = 4;
        if (!bx_access(p, data, n, BX_W)) return 14;
        if (n) memcpy(p->ram + data, &value, n);
        memcpy(p->ram + len, &n, 4);
    }
    return 0;
}

int bx_socket_trap(struct bx_process *p, struct bx_socket *s, bool nonblock, bool nosigpipe,
                   int nr, const uint64_t *x, uint64_t *out) {
    if (nr == 97 || nr == 135) return socket_open(p, nr == 135, x, out);
    if (!s) return 38;
    switch (nr) {
    case 29: return receive(p, s, nonblock, x, out);
    case 30: return accept_local(p, s, nonblock, x, out);
    case 31: case 32:
        if (!x[1]) return 14;
        if (nr == 31 && !s->connected) return 57;
        return address_out(p, nr == 31 ? &s->remote : &s->local, x[1], x[2]);
    case 98: case 104: {
        struct endpoint addr;
        int err = address_in(p, s->local.family, x[1], x[2], &addr);
        if (err) return err;
        return nr == 98 ? connect_local(p, s, addr) : reserve(p->task->fs, s, addr);
    }
    case 105: case 118: return option(p, s, x, nr == 105);
    case 106:
        if (s->type != STREAM) return 45;
        if (s->connected) return 22;
        if (!s->bound) {
            int err = reserve(p->task->fs, s, s->local);
            if (err) return err;
        }
        s->listening = true;
        s->backlog = (int32_t)x[1] < 1 ? 1 : (uint32_t)x[1] > BX_FDS ? BX_FDS : (uint32_t)x[1];
        return 0;
    case 133: return send_local(p, s, nonblock, nosigpipe, x, out);
    case 134:
        if (!s->connected) return 57;
        if (x[1] > 2) return 22;
        if (x[1] != 1) {
            s->read_end = true;
            while (s->first) drop_packet(s);
        }
        if (x[1] != 0) s->write_end = true;
        pthread_cond_broadcast(&p->task->change);
        return 0;
    default: return 78;
    }
}

// Small, SDK-free anonymous XPC subset. Both endpoints execute this
// ARM64 library. The wire format is private to this runtime, not Apple XPC.
#include "guest.h"
#include <xpc/xpc.h>
extern void *_Block_copy(const void *);
extern void _Block_release(const void *);
typedef uint32_t port;
extern port mach_task_self_;
extern int mach_port_allocate(port, int, port *), mach_port_destroy(port, port);
extern int mach_port_insert_right(port, port, port, int), mach_port_mod_refs(port, port, int, int);
extern int mach_port_deallocate(port, port), mach_port_type(port, port, unsigned *);
extern int mach_msg(void *, int, unsigned, unsigned, port, unsigned, port);
#define SELF mach_task_self_
enum { MAX_ENTRIES = 64, MAX_BODY = 12288, LISTENER = 1, CLIENT, PEER };
struct bx_xpc_type { const char *name; uint32_t code; };
#define TYPE(t, n) const struct bx_xpc_type _xpc_type_##t = {#t, n}
TYPE(connection, 0); TYPE(endpoint, 0); TYPE(error, 0); TYPE(dictionary, 0);
TYPE(int64, 1); TYPE(uint64, 2); TYPE(bool, 3); TYPE(string, 4); TYPE(data, 5);
struct item {
    struct item *next;
    xpc_object_t value;
    char key[];
};
struct connection {
    atomic_bool stopped, running, gate;
    unsigned role;
    port local, remote;
    dispatch_queue_t queue;
    dispatch_source_t receive, death;
    xpc_handler_t handler;
    xpc_object_t first, next;
};
struct bx_xpc {
    xpc_type_t type;
    atomic_uint refs, pins;
    union {
        struct { uint8_t *bytes; size_t length; };
        struct { struct item *items; unsigned count; port reply, destination; };
        struct connection c;
        uint64_t number;
        port endpoint;
    };
};
struct bx_xpc _xpc_error_connection_invalid = {.type = XPC_TYPE_ERROR};
struct bx_xpc _xpc_error_connection_interrupted = {.type = XPC_TYPE_ERROR};

xpc_type_t xpc_get_type(xpc_object_t o) { return o ? o->type : NULL; }
const char *xpc_type_get_name(xpc_type_t t) { return t ? t->name : NULL; }
static xpc_object_t create(xpc_type_t type) {
    xpc_object_t o = calloc(1, sizeof *o);
    if (o) { o->type = type; o->refs = 1; o->pins = 1; }
    return o;
}
xpc_object_t xpc_retain(xpc_object_t o) {
    if (o && o->type != XPC_TYPE_ERROR) ++o->refs;
    return o;
}
static void unpin(xpc_object_t o) {
    if (--o->pins) return;
    if (o->type == XPC_TYPE_DICTIONARY) {
        while (o->items) {
            struct item *n = o->items;
            o->items = n->next;
            xpc_release(n->value);
            free(n);
        }
        if (o->reply) mach_port_deallocate(SELF, o->reply);
        if (o->destination) mach_port_deallocate(SELF, o->destination);
    } else if (o->type == XPC_TYPE_DATA || o->type == XPC_TYPE_STRING) free(o->bytes);
    else if (o->type == XPC_TYPE_ENDPOINT) mach_port_deallocate(SELF, o->endpoint);
    else if (o->type == XPC_TYPE_CONNECTION) {
        if (o->c.handler) _Block_release(o->c.handler);
        if (o->c.remote) mach_port_deallocate(SELF, o->c.remote);
        if (o->c.queue) dispatch_release(o->c.queue);
    }
    free(o);
}
void xpc_release(xpc_object_t o) {
    if (!o || o->type == XPC_TYPE_ERROR || --o->refs) return;
    if (o->type == XPC_TYPE_CONNECTION) xpc_connection_cancel(o);
    unpin(o);
}

#define SCALAR(name, ctype, tag) \
xpc_object_t xpc_##name##_create(ctype n) { \
    xpc_object_t o = create(tag); if (o) o->number = n; return o; \
} \
ctype xpc_##name##_get_value(xpc_object_t o) { return xpc_get_type(o) == tag ? (ctype)o->number : 0; } \
ctype xpc_dictionary_get_##name(xpc_object_t o, const char *key) { \
    return xpc_##name##_get_value(xpc_dictionary_get_value(o, key)); \
} \
void xpc_dictionary_set_##name(xpc_object_t o, const char *key, ctype n) { \
    xpc_object_t v = xpc_##name##_create(n); xpc_dictionary_set_value(o, key, v); xpc_release(v); \
}
SCALAR(int64, int64_t, XPC_TYPE_INT64)
SCALAR(uint64, uint64_t, XPC_TYPE_UINT64)
SCALAR(bool, bool, XPC_TYPE_BOOL)

static xpc_object_t blob(xpc_type_t type, const void *p, size_t n) {
    if ((!p && n) || n > MAX_BODY) return NULL;
    xpc_object_t o = create(type);
    if (!o) return NULL;
    o->bytes = malloc(n + 1);
    if (!o->bytes) { free(o); return NULL; }
    if (n) memcpy(o->bytes, p, n);
    o->bytes[n] = 0;
    o->length = n;
    return o;
}
xpc_object_t xpc_string_create(const char *s) { return s ? blob(XPC_TYPE_STRING, s, strlen(s)) : NULL; }
const char *xpc_string_get_string_ptr(xpc_object_t o) {
    return xpc_get_type(o) == XPC_TYPE_STRING ? (const char *)o->bytes : NULL;
}
size_t xpc_string_get_length(xpc_object_t o) { return xpc_get_type(o) == XPC_TYPE_STRING ? o->length : 0; }
xpc_object_t xpc_data_create(const void *p, size_t n) { return blob(XPC_TYPE_DATA, p, n); }
const void *xpc_data_get_bytes_ptr(xpc_object_t o) { return xpc_get_type(o) == XPC_TYPE_DATA ? o->bytes : NULL; }
size_t xpc_data_get_length(xpc_object_t o) { return xpc_get_type(o) == XPC_TYPE_DATA ? o->length : 0; }

static struct item **lookup(xpc_object_t o, const char *key) {
    if (xpc_get_type(o) != XPC_TYPE_DICTIONARY || !key) return NULL;
    struct item **i = &o->items;
    while (*i && strcmp((*i)->key, key)) i = &(*i)->next;
    return i;
}
static bool put(xpc_object_t o, const char *key, xpc_object_t v) {
    struct item **i = lookup(o, key);
    if (!i || (v && !v->type->code)) return false;
    if (*i) {
        struct item *entry = *i;
        xpc_object_t old = entry->value;
        if (v) entry->value = xpc_retain(v);
        else { *i = entry->next; free(entry); --o->count; }
        xpc_release(old);
    } else if (v) {
        size_t bytes = strlen(key) + 1;
        if (bytes > 256 || o->count >= MAX_ENTRIES) return false;
        *i = calloc(1, sizeof **i + bytes);
        if (!*i) return false;
        memcpy((*i)->key, key, bytes);
        (*i)->value = xpc_retain(v);
        ++o->count;
    }
    return true;
}
xpc_object_t xpc_dictionary_create(const char *const *keys, const xpc_object_t *values, size_t count) {
    if (count > MAX_ENTRIES || (count && (!keys || !values))) return NULL;
    xpc_object_t d = create(XPC_TYPE_DICTIONARY);
    for (size_t i = 0; i < count; ++i)
        if (!put(d, keys[i], values[i])) { xpc_release(d); return NULL; }
    return d;
}
xpc_object_t xpc_dictionary_create_empty(void) { return create(XPC_TYPE_DICTIONARY); }
xpc_object_t xpc_dictionary_create_reply(xpc_object_t d) {
    if (xpc_get_type(d) != XPC_TYPE_DICTIONARY || !d->reply) return NULL;
    xpc_object_t reply = xpc_dictionary_create_empty();
    if (reply) { reply->destination = d->reply; d->reply = 0; }
    return reply;
}
size_t xpc_dictionary_get_count(xpc_object_t o) { return xpc_get_type(o) == XPC_TYPE_DICTIONARY ? o->count : 0; }
bool xpc_dictionary_apply(xpc_object_t o, xpc_dictionary_applier_t fn) {
    if (xpc_get_type(o) != XPC_TYPE_DICTIONARY || !fn) return false;
    for (struct item *i = o->items; i; i = i->next) if (!fn(i->key, i->value)) return false;
    return true;
}
xpc_object_t xpc_dictionary_get_value(xpc_object_t o, const char *key) {
    struct item **i = lookup(o, key);
    return i && *i ? (*i)->value : NULL;
}
void xpc_dictionary_set_value(xpc_object_t o, const char *key, xpc_object_t value) { put(o, key, value); }
const char *xpc_dictionary_get_string(xpc_object_t o, const char *k) {
    return xpc_string_get_string_ptr(xpc_dictionary_get_value(o, k));
}
void xpc_dictionary_set_string(xpc_object_t o, const char *k, const char *s) {
    xpc_object_t v = xpc_string_create(s);
    put(o, k, v);
    xpc_release(v);
}
const void *xpc_dictionary_get_data(xpc_object_t o, const char *k, size_t *n) {
    xpc_object_t v = xpc_dictionary_get_value(o, k);
    if (n) *n = xpc_data_get_length(v);
    return xpc_data_get_bytes_ptr(v);
}
void xpc_dictionary_set_data(xpc_object_t o, const char *k, const void *p, size_t n) {
    xpc_object_t v = xpc_data_create(p, n);
    put(o, k, v);
    xpc_release(v);
}

// A request carries a stable sender port in the header and, when a
// response is expected, a distinct send-once right in the body.
enum { WIRE_ID = 0x42585001, COMPLEX = 0x80000000u, SEND = 17, ONCE = 18 };
struct packet {
    uint32_t bits, size;
    port remote, local, voucher;
    uint32_t id, descriptors;
    struct { port name; uint32_t pad; uint16_t reserved; uint8_t disposition, type; } reply;
    uint32_t entries, length;
    uint8_t data[MAX_BODY];
    uint32_t trailer[2];
};
struct field { uint8_t type, key; uint16_t length; };
_Static_assert(offsetof(struct packet, data) == 48, "inline XPC message layout");

static bool encode(struct packet *m, xpc_object_t d) {
    if (xpc_get_type(d) != XPC_TYPE_DICTIONARY) return false;
    m->length = 0;
    m->entries = d->count;
    for (struct item *it = d->items; it; it = it->next) {
        xpc_object_t v = it->value;
        bool bytes = v->type == XPC_TYPE_STRING || v->type == XPC_TYPE_DATA;
        struct field f = {v->type->code, strlen(it->key), bytes ? v->length : 8};
        unsigned n = sizeof f + f.key + f.length;
        if (n > MAX_BODY - m->length) return false;
        uint8_t *p = m->data + m->length;
        memcpy(p, &f, sizeof f);
        memcpy(p + sizeof f, it->key, f.key);
        memcpy(p + sizeof f + f.key, bytes ? (const void *)v->bytes : &v->number, f.length);
        m->length += n;
    }
    unsigned aligned = (m->length + 3) & ~3u;
    memset(m->data + m->length, 0, aligned - m->length);
    m->size = offsetof(struct packet, data) + aligned;
    return true;
}

static xpc_object_t decode(struct packet *m) {
    if (m->id != WIRE_ID || m->size < offsetof(struct packet, data) ||
        m->entries > MAX_ENTRIES || m->length > MAX_BODY ||
        m->size != offsetof(struct packet, data) + ((m->length + 3) & ~3u)) return NULL;
    xpc_object_t d = xpc_dictionary_create_empty();
    if (!d) return NULL;
    unsigned offset = 0;
    for (unsigned i = 0; i < m->entries; ++i) {
        struct field f;
        if (m->length - offset < sizeof f) goto fail;
        memcpy(&f, m->data + offset, sizeof f);
        offset += sizeof f;
        if ((unsigned)f.key + f.length > m->length - offset) goto fail;
        char key[256];
        memcpy(key, m->data + offset, f.key);
        key[f.key] = 0;
        if (strlen(key) != f.key || xpc_dictionary_get_value(d, key)) goto fail;
        offset += f.key;
        const uint8_t *p = m->data + offset;
        offset += f.length;
        xpc_object_t v = NULL;
        if (f.type == 4 && !memchr(p, 0, f.length)) v = blob(XPC_TYPE_STRING, p, f.length);
        else if (f.type == 5) v = xpc_data_create(p, f.length);
        else if (f.length == 8) {
            uint64_t n;
            memcpy(&n, p, 8);
            if (f.type == 1) v = xpc_int64_create((int64_t)n);
            else if (f.type == 2) v = xpc_uint64_create(n);
            else if (f.type == 3 && n <= 1) v = xpc_bool_create(n);
        }
        if (!v) goto fail;
        bool ok = put(d, key, v);
        xpc_release(v);
        if (!ok) goto fail;
    }
    if (offset == m->length) return d;
fail:
    xpc_release(d);
    return NULL;
}

static bool transmit(struct connection *c, xpc_object_t d, port reply) {
    struct packet m;
    if (!encode(&m, d) || c->stopped || !c->running) return false;
    m.voucher = 0;
    m.id = WIRE_ID;
    m.remote = d->destination ? d->destination : c->remote;
    m.local = d->destination ? 0 : c->local;
    m.bits = COMPLEX | (d->destination ? ONCE : 19) | (m.local ? 20u << 8 : 0);
    m.descriptors = reply ? 1 : 0;
    memset(&m.reply, 0, sizeof m.reply);
    if (reply) { m.reply.name = reply; m.reply.disposition = 21; }
    if (mach_msg(&m, 0x11, m.size, 0, 0, 1000, 0)) return false;
    d->destination = 0;
    return true;
}

static xpc_object_t connection(unsigned role, dispatch_queue_t q, port remote) {
    xpc_object_t o = create(XPC_TYPE_CONNECTION);
    if (!o) return NULL;
    struct connection *c = &o->c;
    if (role != PEER && mach_port_allocate(SELF, 1, &c->local)) { free(o); return NULL; }
    c->role = role;
    c->remote = remote;
    c->queue = q ? q : dispatch_get_global_queue(0, 0);
    dispatch_retain(c->queue);
    return o;
}
xpc_connection_t xpc_connection_create(const char *name, dispatch_queue_t q) {
    if (name) return NULL;
    xpc_object_t o = connection(LISTENER, q, 0);
    if (o && mach_port_insert_right(SELF, o->c.local, o->c.local, 20)) { xpc_release(o); return NULL; }
    return o;
}
xpc_endpoint_t xpc_endpoint_create_mach_port_4sim(port p) {
    if (!p || mach_port_mod_refs(SELF, p, 0, 1)) return NULL;
    xpc_object_t e = create(XPC_TYPE_ENDPOINT);
    if (e) e->endpoint = p;
    else mach_port_deallocate(SELF, p);
    return e;
}
xpc_endpoint_t xpc_endpoint_create(xpc_connection_t o) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION || o->c.role != LISTENER || o->c.stopped) return NULL;
    return xpc_endpoint_create_mach_port_4sim(o->c.local);
}
port xpc_endpoint_copy_listener_port_4sim(xpc_endpoint_t e) {
    if (xpc_get_type(e) != XPC_TYPE_ENDPOINT || mach_port_mod_refs(SELF, e->endpoint, 0, 1)) return 0;
    return e->endpoint;
}
xpc_connection_t xpc_connection_create_from_endpoint(xpc_endpoint_t e) {
    port remote = xpc_endpoint_copy_listener_port_4sim(e);
    if (!remote) return NULL;
    xpc_object_t o = connection(CLIENT, NULL, remote);
    if (!o) mach_port_deallocate(SELF, remote);
    return o;
}
void xpc_connection_set_target_queue(xpc_connection_t o, dispatch_queue_t q) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION || o->c.running) return;
    if (!q) q = dispatch_get_global_queue(0, 0);
    dispatch_retain(q);
    dispatch_release(o->c.queue);
    o->c.queue = q;
}
void xpc_connection_set_event_handler(xpc_connection_t o, xpc_handler_t fn) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION) return;
    xpc_handler_t copy = _Block_copy(fn);
    lock(&o->c.gate);
    xpc_handler_t old = o->c.handler;
    o->c.handler = copy;
    unlock(&o->c.gate);
    if (old) _Block_release(old);
}
static void emit(struct connection *c, xpc_object_t event) {
    lock(&c->gate);
    xpc_handler_t fn = c->stopped ? NULL : _Block_copy(c->handler);
    unlock(&c->gate);
    if (fn) { fn(event); _Block_release(fn); }
}

// A peer owns a send right to the client for its entire lifetime. A
// separate send-once port per request permits concurrent synchronous RPC.
static xpc_object_t peer_for(struct connection *c, port name) {
    if (!name || name == UINT32_MAX) return NULL;
    lock(&c->gate);
    xpc_object_t *slot = &c->first, peer = NULL;
    unsigned count = 0;
    while (*slot) {
        xpc_object_t it = *slot;
        if (it->c.stopped) {
            *slot = it->c.next;
            xpc_release(it);
            continue;
        }
        if (it->c.remote == name) { peer = xpc_retain(it); break; }
        slot = &it->c.next;
        ++count;
    }
    bool created = false;
    if (!peer && !c->stopped && count < MAX_ENTRIES) {
        peer = connection(PEER, c->queue, name);
        if (peer) { *slot = xpc_retain(peer); created = true; }
    }
    unlock(&c->gate);
    if (created) emit(c, peer);
    else mach_port_deallocate(SELF, name);
    return peer;
}

static void receive_one(xpc_object_t o) {
    struct connection *c = &o->c;
    struct packet m;
    if (c->stopped || mach_msg(&m, 0x102, 0, sizeof m, c->local, 0, 0)) return;
    port sender = (m.bits & 255) == SEND ? m.remote : 0;
    port reply = m.size >= 40 && (m.bits & COMPLEX) && m.descriptors == 1 &&
        !m.reply.type && m.reply.disposition == ONCE ? m.reply.name : 0;
    xpc_object_t d = m.size >= 48 && (m.bits & COMPLEX) && m.descriptors == (unsigned)!!reply ?
                     decode(&m) : NULL;
    if (!d) {
        if (reply) mach_port_deallocate(SELF, reply);
        if (sender) mach_port_deallocate(SELF, sender);
        return;
    }
    d->reply = reply;
    if (c->role == LISTENER) {
        xpc_object_t peer = peer_for(c, sender);
        if (peer && peer->c.running) emit(&peer->c, d);
        xpc_release(peer);
    } else {
        if (sender) mach_port_deallocate(SELF, sender);
        emit(c, d);
    }
    xpc_release(d);
}

static dispatch_source_t watch(xpc_object_t o, bool death) {
    struct connection *c = &o->c;
    dispatch_source_t source = dispatch_source_create(
        death ? DISPATCH_SOURCE_TYPE_MACH_SEND : DISPATCH_SOURCE_TYPE_MACH_RECV,
        death ? c->remote : c->local, death ? DISPATCH_MACH_SEND_DEAD : 0, c->queue);
    if (!source) return NULL;
    ++o->pins;
    dispatch_source_set_event_handler(source, ^{
        if (!death) receive_one(o);
        else {
            emit(c, c->role == PEER ? XPC_ERROR_CONNECTION_INVALID : XPC_ERROR_CONNECTION_INTERRUPTED);
            xpc_connection_cancel(o);
        }
    });
    dispatch_source_set_cancel_handler(source, ^{ unpin(o); });
    return source;
}
void xpc_connection_resume(xpc_connection_t o) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION) return;
    struct connection *c = &o->c;
    lock(&c->gate);
    if (c->running || c->stopped) { unlock(&c->gate); return; }
    if (c->local) c->receive = watch(o, false);
    if (c->remote) c->death = watch(o, true);
    bool ok = (!c->local || c->receive) && (!c->remote || c->death);
    c->running = true;
    if (c->receive) dispatch_resume(c->receive);
    if (c->death) dispatch_resume(c->death);
    unlock(&c->gate);
    if (!ok) xpc_connection_cancel(o);
}
void xpc_connection_activate(xpc_connection_t o) { xpc_connection_resume(o); }
void xpc_connection_cancel(xpc_connection_t o) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION) return;
    struct connection *c = &o->c;
    lock(&c->gate);
    if (atomic_exchange(&c->stopped, true)) { unlock(&c->gate); return; }
    xpc_object_t peer = c->first;
    c->first = NULL;
    unlock(&c->gate);
    if (c->receive) { dispatch_source_cancel(c->receive); dispatch_release(c->receive); }
    if (c->death) { dispatch_source_cancel(c->death); dispatch_release(c->death); }
    if (c->local) mach_port_mod_refs(SELF, c->local, 1, -1);
    while (peer) {
        xpc_object_t next = peer->c.next;
        xpc_connection_cancel(peer);
        xpc_release(peer);
        peer = next;
    }
}
void xpc_connection_send_message(xpc_connection_t o, xpc_object_t d) {
    if (xpc_get_type(o) == XPC_TYPE_CONNECTION) transmit(&o->c, d, 0);
}
xpc_object_t xpc_connection_send_message_with_reply_sync(xpc_connection_t o, xpc_object_t d) {
    if (xpc_get_type(o) != XPC_TYPE_CONNECTION || o->c.role != CLIENT || o->c.stopped)
        return XPC_ERROR_CONNECTION_INVALID;
    port reply;
    if (mach_port_allocate(SELF, 1, &reply)) return XPC_ERROR_CONNECTION_INVALID;
    xpc_object_t result = XPC_ERROR_CONNECTION_INTERRUPTED;
    if (transmit(&o->c, d, reply)) {
        for (unsigned i = 0; i < 50; ++i) {
            struct packet m;
            int rc = mach_msg(&m, 0x102, 0, sizeof m, reply, 100, 0);
            if (!rc) {
                if (m.size >= 48 && m.bits == (COMPLEX | (ONCE << 8)) && !m.descriptors) {
                    xpc_object_t value = decode(&m);
                    if (value) result = value;
                }
                break;
            }
            unsigned type;
            if (rc != 0x10004003 || o->c.stopped ||
                mach_port_type(SELF, o->c.remote, &type) || !(type & (1u << 16))) break;
        }
    }
    mach_port_destroy(SELF, reply);
    return result;
}
void xpc_connection_send_message_with_reply(xpc_connection_t o, xpc_object_t d, dispatch_queue_t q,
                                            xpc_handler_t fn) {
    if (!fn) return;
    if (!q) q = dispatch_get_global_queue(0, 0);
    dispatch_retain(q);
    xpc_retain(o);
    xpc_retain(d);
    dispatch_async(dispatch_get_global_queue(0, 0), ^{
        xpc_object_t r = xpc_connection_send_message_with_reply_sync(o, d);
        dispatch_async(q, ^{ fn(r); xpc_release(r); });
        dispatch_release(q);
        xpc_release(d);
        xpc_release(o);
    });
}

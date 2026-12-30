#ifndef BX_GUEST_BUFFER_H
#define BX_GUEST_BUFFER_H
#include "guest.h"
enum { BUFFER_MAX = 16 << 20 };
struct buffer { uint8_t *p; size_t size, capacity; };
static bool room(struct buffer *buf, size_t n) {
    if (n > BUFFER_MAX - buf->size) return false;
    size_t need = buf->size + n, capacity = buf->capacity;
    if (need <= capacity) return true;
    if (!capacity) capacity = 256;
    while (capacity < need) capacity *= 2;
    void *p = realloc(buf->p, capacity);
    if (!p) return false;
    buf->p = p;
    buf->capacity = capacity;
    return true;
}
static bool raw(struct buffer *buf, const void *p, size_t n) {
    if (!room(buf, n)) return false;
    if (n) memcpy(buf->p + buf->size, p, n);
    buf->size += n;
    return true;
}
#endif

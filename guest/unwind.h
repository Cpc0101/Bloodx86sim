#ifndef BX_GUEST_UNWIND_H
#define BX_GUEST_UNWIND_H
#include "guest.h"
// Darwin ARM64 compact unwind and Itanium two-phase exception ABI.
enum { SEARCH = 1, CLEANUP = 2, HANDLER = 4, FATAL = 3, END = 5,
       FOUND = 6, INSTALL = 7, CONTINUE = 8 };
struct exception {
    uint64_t tag;
    void (*cleanup)(int, struct exception *);
    uintptr_t private1, private2;
} __attribute__((aligned(16)));
struct cursor;
typedef int (*Personality)(int, unsigned, uint64_t, struct exception *, struct cursor *);
struct cursor {
    uint64_t x[12], sp, d[8], ip, result[2], region;
    const uint8_t *lsda, *end;
    Personality personality;
};
_Static_assert(offsetof(struct cursor, ip) == 168 && sizeof(struct cursor) == 224, "raise.s");
#endif

// Linux reader and ARM64 producer share the little-endian simfb wire layout.
#ifndef BX_SFBR_H
#define BX_SFBR_H
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#define BX_SIMFB_DIR "/Volumes/SystemRoot/dev/shm"

enum { HEADER = 4096, MAX_FRAME = 128 * 1024 * 1024 };
typedef struct {
    _Atomic uint64_t seq;
    uint64_t time_ns;
    uint32_t width, height, stride, age_us;
} Slot;
typedef struct {
    char magic[4];
    uint32_t version, slots, capacity, width, height, stride, pad;
    _Atomic uint64_t seq;
    _Atomic uint32_t latest;
    uint32_t reserved;
    _Atomic uint64_t want_ns, held;
    Slot records[4];
    _Atomic uint64_t submits, superseded, watchdog, copied, ready, wait_ns, wait_max_ns,
                     copy_ns, copy_max_ns, pid;
} Ring;
_Static_assert(sizeof(Slot) == 32 && offsetof(Ring, records) == 64 &&
               offsetof(Ring, seq) == 32 && offsetof(Ring, submits) == 192 &&
               offsetof(Ring, pid) == 264, "SFBR layout");

#endif

// Private instrumentation adapter linked once per instrumented Mach-O.
// Clang's own definitions describe its raw profile format. C/Objective-C
// frontend instrumentation uses 64-bit counters, without value profiling,
// bitmaps, build IDs or vtables. The guest never opens a host report path.
#include <stddef.h>
#include <stdint.h>
#include <profile/InstrProfData.inc>

enum {
#define VALUE_PROF_KIND(Name, Value, Description) Name = Value,
#include <profile/InstrProfData.inc>
};
typedef uintptr_t IntPtrT;
struct record {
#define INSTR_PROF_DATA(Type, IR, Field, Init) Type Field;
#include <profile/InstrProfData.inc>
};
struct header {
#define INSTR_PROF_RAW_HEADER(Type, Field, Init) Type Field;
#include <profile/InstrProfData.inc>
};

int __llvm_profile_runtime;
#define SECTION(name, section) \
    extern const uint8_t name##_start[] __asm("section$start$__DATA$__llvm_prf_" #section); \
    extern const uint8_t name##_end[] __asm("section$end$__DATA$__llvm_prf_" #section)
SECTION(data, data);
SECTION(names, names);
SECTION(counts, cnts);
#define LENGTH(name) ((uintptr_t)name##_end - (uintptr_t)name##_start)

int BX_PROFILE(int (*emit)(const void *, size_t)) {
    const size_t bytes = LENGTH(data), counters = LENGTH(counts), names = LENGTH(names);
    if (!bytes || !names || !counters || bytes % sizeof(struct record) || counters % 8) return 0;
    const struct header h = {
        .Magic = INSTR_PROF_RAW_MAGIC_64,
        .Version = INSTR_PROF_RAW_VERSION,
#if INSTR_PROF_RAW_VERSION >= 9
        .NumData = bytes / sizeof(struct record),
        .NumCounters = counters / 8,
#else
        .DataSize = bytes / sizeof(struct record),
        .CountersSize = counters / 8,
#endif
        .NamesSize = names,
        .CountersDelta = (uintptr_t)counts_start - (uintptr_t)data_start,
        .NamesDelta = (uintptr_t)names_start,
        .ValueKindLast = IPVK_Last
    };
    const uint64_t zero = 0;
    return emit(&h, sizeof h) && emit(data_start, bytes) && emit(counts_start, counters)
        && emit(names_start, names) && emit(&zero, (-names) & 7);
}

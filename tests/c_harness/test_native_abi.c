// SysV calls, alternate stack and a host-driven ARM64 callback. The helper
// below emulates a trusted native trampoline without generating code at run time.
#include "arm64host.h"
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t word;
typedef struct { word a, b; } pair;
typedef struct { double a, b; } floats;
__attribute__((visibility("hidden"))) word target;
__asm__(".text\n.globl enter_arm\n.type enter_arm,@function\n"
        "enter_arm:\nmovq target(%rip),%r10\njmp a64_tramp_entry@PLT\n"
        ".size enter_arm,.-enter_arm\n");
extern pair enter_arm(word, word, word, word, word, word, word, word,
                      double, double, double, double, double, double, double, double);

static pair mixed(word first, ...) {
    va_list ap;
    va_start(ap, first);
    pair result = {first, 0};
    for (int i = 1; i < 16; ++i) result.a += va_arg(ap, word) * (i + 1);
    for (int i = 0; i < 8; ++i) result.b += (word)(va_arg(ap, double) * (i + 1));
    va_end(ap);
    return result;
}
static floats floating(double a, double b, double c, double d, double e, double f, double g, double h) {
    return (floats){a+b+c+d, e+f+g+h};
}
static double value(word raw) {
    double x;
    memcpy(&x, &raw, 8);
    return x;
}
static word ints[16], fp[8];
static unsigned char alternate[65536];
static void on_stack(void *arg) {
    volatile char marker;
    uintptr_t here = (uintptr_t)&marker, base = (uintptr_t)alternate;
    assert(here >= base && here < base + sizeof alternate);
    ++*(int *)arg;
}

static int host(void *context) {
    int *called = context;
    assert(!(*called)++);
    assert(!bloodx86_guest_address("_not_here"));
    target = bloodx86_guest_address("_mix");
    assert(target && a64_gbt_dump() == 0);
    struct bx_native_result r;
    assert(bloodx86_guest_invoke(1, ints, fp, &r) == EINVAL && !r.rax);
    assert(bloodx86_guest_invoke(target, ints, fp, &r) == 0);
    assert(r.rax == 36 && r.rdx == 204);
    assert(value(r.xmm0) == 10.0 && value(r.xmm1) == 26.0);
    pair res = enter_arm(2,3,4,5,6,7,8,9, 2,3,4,5,6,7,8,9);
    assert(res.a == 44 && res.b == 284);
    return 0;
}

int main(int argc, char **argv) {
    for (int i = 0; i < 16; ++i) {
        ints[i] = i + 1;
        if (i < 8) {
            double v = i + 1;
            memcpy(fp+i, &v, 8);
        }
    }
    struct bx_native_result r;
    assert(!x86sim_a64_key_scheme && !x86sim_a64_dyld_patches);
    a64_ncall(mixed, ints, fp, &r);
    assert(r.rax == 1496 && r.rdx == 204);
    a64_ncall(floating, ints, fp, &r);
    assert(value(r.xmm0) == 10 && value(r.xmm1) == 26);
    int called = 0;
    a64_call_on_stack(on_stack, &called, alternate + sizeof alternate);
    assert(called == 1);
    assert(bloodx86_guest_invoke(4, ints, fp, &r) == EPERM);
    assert(a64_gbt_dump() == -1);
    if (argc > 1) {
        called = 0;
        char *env[] = {NULL};
        int code = bloodx86_arm64host_run(argc, argv, env, NULL, NULL, host, &called);
        assert(code == 0 && called == 1);
        assert(!bloodx86_guest_address("_mix"));
        assert(bloodx86_guest_invoke(target, ints, fp, &r) == EPERM);
    }
    puts("native ABI ok");
    return 0;
}

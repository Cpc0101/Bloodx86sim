#define _GNU_SOURCE
#include "loader.h"
#include "events.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

// A bounded libSystem subset for SDK-free tools. No host dlsym of guest
// imports. Every callable binding is a two-instruction ARM64 guest wrapper.
static const char *const calls[END_CALLS] = {
    [PRINTF] = "_printf", [PUTS] = "_puts", [PUTCHAR] = "_putchar",
    [SNPRINTF] = "_snprintf", [FPRINTF] = "_fprintf", [FWRITE] = "_fwrite",
    [FFLUSH] = "_fflush", [STRLEN] = "_strlen", [STRCMP] = "_strcmp",
    [MEMCPY] = "_memcpy", [MEMMOVE] = "_memmove", [MEMSET] = "_memset",
    [MEMCMP] = "_memcmp", [MEMCPY_CHK] = "___memcpy_chk",
    [STACK_FAIL] = "___stack_chk_fail", [EXIT] = "_exit", [GETPID] = "_getpid",
    [ABSOLUTE_TIME] = "_mach_absolute_time", [TIMEBASE_INFO] = "_mach_timebase_info",
    [ATOI] = "_atoi",
    BX_THREAD_CALLS(BX_BINDING)
    BX_LIBC_CALLS(BX_BINDING)
    BX_EXEC_CALLS(BX_BINDING)
    BX_PROCESS_CALLS(BX_BINDING)
    BX_SEM_CALLS(BX_BINDING)
    BX_SIGNAL_CALLS(BX_BINDING)
    BX_DYLD_CALLS(BX_BINDING)
    BX_POSIX_CALLS(BX_BINDING)
    BX_STREAM_CALLS(BX_BINDING)
    BX_KERNEL_CALLS(BX_BINDING)
    BX_ZLIB_CALLS(BX_BINDING)
    BX_CODEC_CALLS(BX_BINDING)
    BX_CACHE_CALLS(BX_BINDING)
    BX_MACH_CALLS(BX_BINDING)
    BX_FILE_CALLS(BX_BINDING)
    BX_SHARE_CALLS(BX_BINDING)
    BX_AIO_CALLS(BX_BINDING)
    BX_DISPATCH_CALLS(BX_BINDING)
    BX_ULOCK_CALLS(BX_BINDING)
    BX_EVENT_CALLS(BX_BINDING)
    BX_BINDING(__bx_text_mask)
};

int bx_system_image(struct bx_process *p) {
    struct bx_image *im = &p->loader->system;
    uint64_t base = p->gateway, data = base + BX_DARWIN_PAGE;
    *im = (struct bx_image){.base = base, .index = BX_IMAGES, .state = 2,
                            .path = strdup("/usr/lib/libSystem.B.dylib")};
    if (!im->path || !(im->guest_path = bx_loader_string(p, im->path))) return -1;
    struct bx_image *z = &p->loader->zlib;
    *z = (struct bx_image){.base = base + BX_zlibVersion * 8, .index = BX_IMAGES + 1,
                           .state = 2, .path = strdup("/usr/lib/libz.1.dylib")};
    if (!z->path || !(z->guest_path = bx_loader_string(p, z->path))) return -1;
    struct bx_image *c = &p->loader->compression;
    *c = (struct bx_image){.base = base + BX_compression_encode_scratch_buffer_size * 8,
                           .index = BX_IMAGES + 2, .state = 2, .path = strdup("/usr/lib/libcompression.dylib")};
    if (!c->path || !(c->guest_path = bx_loader_string(p, c->path))) return -1;
    static const uint32_t thunk[] = {0xd4001021, 0xd65f03c0}; // svc #0x81, ret
    _Static_assert(sizeof(thunk) * END_CALLS < BX_DARWIN_PAGE, "guest wrapper table");
    for (unsigned i = 0; i < END_CALLS; ++i) {
        uint64_t address = base + i * sizeof(thunk);
        struct bx_image *owner = i >= BX_zlibVersion && i <= BX_uncompress ? z : im;
        if (i >= BX_compression_encode_scratch_buffer_size && i <= BX_compression_stream_destroy) owner = c;
        if (!calls[i] || bx_add_export(owner, calls[i], address, 0, NULL)) return -1;
        memcpy(p->ram + address, thunk, sizeof thunk);
    }
    static const struct { const char *name; unsigned offset; } globals[] = {
        {"___stack_chk_guard", 0}, {"___stdoutp", 8}, {"___stderrp", 16},
        {"_mach_task_self_", 24}, {"___stdinp", 32}, {"_vm_page_size", 40},
        {"_vm_page_mask", 48}, {"__dispatch_source_type_timer", BX_TIMER_TYPE},
        {"__dispatch_source_type_read", BX_READ_TYPE}, {"__dispatch_source_type_write", BX_WRITE_TYPE},
        {"__dispatch_source_type_proc", BX_PROC_TYPE}, {"__dispatch_source_type_mach_send", BX_MACH_SEND_TYPE},
        {"__dispatch_source_type_mach_recv", BX_MACH_RECV_TYPE}, {"__dispatch_main_q", BX_MAIN_QUEUE},
        {"_in6addr_any", 160}, {"_in6addr_loopback", 176},
        {"_NDR_record", 128}, {"_environ", 112}, {"___progname", 120}
    };
    for (unsigned i = 0; i < sizeof globals / sizeof *globals; ++i)
        if (bx_add_export(im, globals[i].name, data + globals[i].offset, 0, NULL)) return -1;
    // Lazy binds are already resolved. Entering an unbound lazy stub is a fault.
    if (bx_add_export(im, "dyld_stub_binder", base + STACK_FAIL * 8, 0, NULL) ||
        bx_add_export(im, "___tlv_atexit", base + BX__tlv_atexit * 8, 0, NULL)) return -1;
    uint64_t handles[] = {data + 8, data + 16, BX_TASK_PORT, data + 32,
                          BX_DARWIN_PAGE, BX_DARWIN_PAGE - 1};
    memcpy(p->ram + data + 8, handles, sizeof handles);
    p->ram[data + 191] = 1; // in6addr_loopback
    p->ram[data + 132] = 1; // NDR_INT_LITTLE_ENDIAN
    if (getrandom(p->ram + data, 8, 0) != 8) return -1;
    memset(p->pages + base / BX_PAGE, BX_R | BX_X, BX_DARWIN_PAGE / BX_PAGE);
    memset(p->pages + data / BX_PAGE, BX_R, BX_DARWIN_PAGE / BX_PAGE);
    bx_sort_exports(im);
    bx_sort_exports(z);
    bx_sort_exports(c);
    return 0;
}

static int dispatch(struct bx_process *p, enum call nr, uint64_t *out) {
    if (nr <= BX_sigprocmask) return bx_thread_call(p, nr, out);
    if (nr <= BX___error) return bx_libc_call(p, nr, out);
    if (nr <= BX_posix_spawn) return bx_exec_call(p, nr, out);
    if (nr <= BX_getrusage) return bx_process_call(p, nr, out);
    if (nr <= BX_sem_wait) return bx_sem_call(p, nr, out);
    if (nr <= BX_qsort) return bx_signal_call(p, nr, out);
    if (nr <= BX__exit) return bx_dyld_call(p, nr, out);
    if (nr <= BX_abort) return bx_posix_call(p, nr, out);
    if (nr <= BX_putc) return bx_stream_call(p, nr, out);
    if (nr <= BX_task_threads) return bx_kernel_call(p, nr, out);
    if (nr <= BX_uncompress) return bx_zlib_call(p, nr, out);
    if (nr <= BX_compression_stream_destroy) return bx_codec_call(p, nr, out);
    if (nr <= BX___shared_region_check_np) return bx_cache_call(p, nr, out);
    if (nr <= BX_mach_error_string) return bx_mach_call(p, nr, out);
    if (nr <= BX_uuid_is_null) return bx_file_call(p, nr, out);
    if (nr <= BX_mach_vm_remap) return bx_share_call(p, nr, out);
    if (nr <= BX_lio_listio) return bx_aio_call(p, nr, out);
    if (nr <= BX_dispatch_activate) return bx_dispatch_call(p, nr, out);
    if (nr <= BX_os_sync_wake_by_address_all) return bx_ulock_call(p, nr, out);
    if (nr == BX___bx_text_mask) return bx_text_call(p, out);
    return bx_event_call(p, nr, out);
}

int bx_libsystem(struct bx_process *p) {
    uint64_t pc = p->cpu.pc - 4;
    if (!p->gateway || pc < p->gateway || pc - p->gateway >= END_CALLS * 8 ||
        (pc - p->gateway) % 8) return 132;
    unsigned nr = (pc - p->gateway) / 8;
    uint64_t *x = p->cpu.x;
    uint64_t a = bx_strip(x[0]), b = bx_strip(x[1]), n = x[2], value = 0;
    const char *s, *t;
    int result = 0;
    if (nr >= BX_pthread_create || (nr <= FFLUSH && nr != SNPRINTF)) {
        int code = nr <= FFLUSH ? bx_stream_call(p, nr, &value) : dispatch(p, nr, &value);
        if (code >= 0) return code;
        x[0] = value;
        return -1;
    }
    switch (nr) {
    case SNPRINTF:
        result = bx_format(p, -1, n, a, x[1]);
        break;
    case ATOI: case STRLEN: case STRCMP:
        s = bx_string(p, a, SIZE_MAX);
        if (!s) return bx_library_fault(p, a);
        if (nr == STRLEN) value = strlen(s);
        else if (nr == ATOI) value = (uint32_t)strtol(s, NULL, 10);
        else {
            t = bx_string(p, b, SIZE_MAX);
            if (!t) return bx_library_fault(p, b);
            value = (uint32_t)strcmp(s, t);
        }
        break;
    case MEMSET: case MEMCMP: case MEMCPY: case MEMMOVE: case MEMCPY_CHK:
        if (nr == MEMCPY_CHK && n > x[3]) return 134;
        if (!bx_access(p, a, n, nr == MEMCMP ? BX_R : BX_W)) return bx_library_fault(p, a);
        if (nr != MEMSET && !bx_access(p, b, n, BX_R)) return bx_library_fault(p, b);
        value = nr == MEMCMP ? 0 : x[0];
        if (n) {
            if (nr == MEMCMP) value = (uint32_t)memcmp(p->ram + a, p->ram + b, n);
            else if (nr == MEMSET) memset(p->ram + a, (int)x[1], n);
            else memmove(p->ram + a, p->ram + b, n);
        }
        break;
    case STACK_FAIL: return 134;
    case EXIT: p->task->normal_exit = true; return x[0] & 255;
    case GETPID: value = bx_pid(p); break;
    case ABSOLUTE_TIME: {
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 126;
        value = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        break;
    }
    case TIMEBASE_INFO: {
        if (!bx_access(p, a, 8, BX_W)) return 139;
        uint32_t ratio[] = {1, 1}; // clock is already in ns
        memcpy(p->ram + a, ratio, sizeof ratio);
        break;
    }
    default: return 132;
    }
    if (result < 0) return 139;
    x[0] = result ? (unsigned)result : value;
    return -1;
}

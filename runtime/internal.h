#ifndef BX_INTERNAL_H
#define BX_INTERNAL_H

#include "arm64host.h"
#include "blood_arm64jit.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>
#include "calls.h"

enum {
    BX_R = 1, BX_W = 2, BX_X = 4, BX_PRESENT = 8, BX_MANAGED = 16,
    BX_ALIAS = 32, BX_FILE = 64, BX_NOWRITE = 128,
    BX_PAGE = 4096, BX_DARWIN_PAGE = 16384,
    BX_HEAP = 256 << 20, BX_STACK = 8 << 20,
    BX_IMAGES = 128, BX_TLV_SPACE = 4 << 20,
    BX_EVENT_SPACE = (1 << 20) + BX_DARWIN_PAGE, BX_THREADS = 128,
    BX_THREAD_STRIDE = BX_STACK + BX_TLV_SPACE + BX_EVENT_SPACE + 3 * BX_DARWIN_PAGE,
    BX_KEYS = 768, BX_SEMAPHORES = 128, BX_TASK_PORT = 0x101,
    BX_NONE = 0, BX_HALT = 1, BX_SVC = 2, BX_BRK = 3,
    BX_UNIMPL = 5, BX_FAULT = 6
};

struct bx_profile;
struct bx_jit;
struct bx_jit_metrics { uint64_t submitted, published, batches, parallel; };
struct bx_idle {
    uint64_t interval, deadline, trims, measured, reclaimed;
    uint64_t objc_pc;
    bool restore_objc;
};
struct bx_mutex;
struct bx_action { uint64_t handler; uint32_t mask, flags; };
struct bx_frame { uint64_t uc; uint32_t saved_mask; bool restore, aborting; };
struct bx_semaphore { uint32_t port, count; };

// A bounded dispatch holds the sole mutable Blood memory slice. ABI calls
// that must block use the condition variable to release this ownership.
struct bx_task {
    pthread_mutex_t gate;
    pthread_cond_t change;
    struct bx_process *thread[BX_THREADS];
    struct bx_process *active;
    struct bx_mutex *mutexes;
    struct bx_once *once;
    struct bx_ipc *ipc;
    struct bx_storage *fs;
    struct bx_stream *streams;
    uint64_t stream_serial, stream_bytes;
    struct bx_family *family;
    struct bx_bus *bus;
    unsigned member;
    struct bx_named_sem *named;
    struct bx_events *events;
    struct bx_waiter *waiters;
    struct bx_heap *allocations;
    uint64_t envp, env_bytes, fixed_bytes;
    bool dynamic_env;
    struct bx_profile *profile;
    struct bx_jit *jit;
    struct bx_idle idle;
    struct debugger *debugger;
    struct bx_sampler *sampler;
    struct bx_semaphore sem[BX_SEMAPHORES];
    struct bx_action action[32];
    uint64_t timer_due, timer_interval, started;
    uint32_t bootstrap;
    uint64_t keys[BX_KEYS];
    uint64_t worker_insns;
    uint32_t serial, workers;
    unsigned fatal_signal;
    bool stopping, normal_exit;
    int status;
};

struct bx_work { uint64_t queue, owner, when, ticket; bool notify; };

struct bx_process {
    struct bx_work work;
    const struct bx_darwin_api *api;
    const struct bx_origin *origin;
    uint8_t *ram;
    uint8_t *pages;
    size_t size;
    struct bx_loader *loader;
    struct bx_destructor *tlv_exits;
    unsigned ntlv_exits;
    uint32_t reply_port;
    bool tlv_ready[BX_IMAGES], dl_error, launch_proxy;
    uint64_t gateway;
    uint64_t heap;
    uint64_t heap_end;
    uint64_t stack;
    uint64_t engine;
    struct bx_jit_metrics metrics;
    struct bx_idle idle;
    a64_core_GuestState cpu;
    a64_core_CpuLocal local;
    struct bx_task *task;
    pthread_t host;
    uint64_t tls, stack_size, waited_cond;
    uint32_t slot, port, suspended, wait_sem, sigmask;
    bool finished, joining, detached, thread_exit;
    struct bx_frame frames[32];
    uint64_t alt_base, alt_size;
    uint32_t pending, depth, saved_mask, callbacks, unwind;
    bool restore_mask;
    char name[64];
};

static inline uint64_t bx_strip(uint64_t value) {
    return value & UINT64_C(0x00ffffffffffffff);
}

static inline void *bx_symbol(const struct bx_process *p, const char *name) {
    return p->api && p->api->symbol ? p->api->symbol((void *)-2, name) : NULL;
}

enum { BX_MAX_SAMPLES = 1024 * 1024 / sizeof(uint64_t) };
struct bx_profile {
    const char *path;
    uint64_t *samples;
    uint64_t counts;
    size_t used;
    bool shards;
    bool failed;
};
struct stat;
int bx_task_begin(struct bx_process *, struct bx_profile *);
int bx_task_end(struct bx_process *, int);
int bx_execute(struct bx_process *);
int bx_schedule(struct bx_process *);
uint64_t bx_dispatch(struct bx_process *, unsigned);
int bx_jit_init(struct bx_process *, char **);
void bx_jit_close(struct bx_process *);
void bx_jit_trim(struct bx_process *);
uint64_t bx_jit_dispatch(struct bx_process *, unsigned);
uint64_t bx_alloc(struct bx_process *, uint64_t, uint64_t);
int bx_release(struct bx_process *, uint64_t);
void bx_heap_close(struct bx_task *);
int bx_libc_call(struct bx_process *, enum call, uint64_t *);
int bx_thread_call(struct bx_process *, enum call, uint64_t *);
struct bx_process *bx_find_thread(struct bx_process *, uint64_t, bool);
enum { BX_UNWIND = 256, BX_REPLACE = 257 };
int bx_signal_call(struct bx_process *, enum call, uint64_t *);
int bx_signals(struct bx_process *);
bool bx_restart(struct bx_process *, bool, uint64_t *);
bool bx_exception(struct bx_process *);
unsigned bx_memory_signal(struct bx_process *, uint64_t);
int bx_library_fault(struct bx_process *, uint64_t);
int bx_abort_signal(struct bx_process *, uint64_t *);
int bx_qsort(struct bx_process *, uint64_t, uint64_t, uint64_t, uint64_t);
int bx_callback(struct bx_process *, uint64_t, uint64_t, uint64_t, uint64_t *);
void bx_stats(struct bx_process *);
int bx_catalog(struct bx_process *, const char *, uint64_t *, const char *);
int bx_profile_open(struct bx_profile *, const char *, uint64_t, const struct stat *, const char *);
bool bx_profile_merge(struct bx_profile *);
void bx_profile_discard(struct bx_profile *);
int bx_profile_close(struct bx_profile *);

bool bx_access(const struct bx_process *, uint64_t, uint64_t, unsigned);
int bx_map_image(struct bx_process *, const uint8_t *, const struct stat *, const x64_jit_MachOInfo *,
                 const char *, char **);
int bx_stack(struct bx_process *, int, char **, char **, const char *, bool);
void bx_unmap(struct bx_process *);
int bx_link(struct bx_process *, const uint8_t *, const struct stat *, const x64_jit_MachOInfo *,
                 const char *, char **);
bool bx_image_path_conflict(struct bx_process *, const char *);
int bx_open_image(struct bx_process *, const char *);
uint8_t *bx_read_image(int, struct stat *);
void bx_loader_close(struct bx_process *);
int bx_init_group(struct bx_process *, unsigned);
int bx_finish(struct bx_process *, int);
int bx_tls_end(struct bx_process *);
void bx_free_exits(struct bx_destructor **);
int bx_dyld_call(struct bx_process *, enum call, uint64_t *);
int bx_posix_call(struct bx_process *, enum call, uint64_t *);
int bx_mach_call(struct bx_process *, enum call, uint64_t *);
uint64_t bx_mach_trap(struct bx_process *, int32_t, const uint64_t *);
int bx_port_deallocate(struct bx_process *, uint32_t, uint32_t);
void bx_ipc_close(struct bx_task *);
int bx_bus_begin(struct bx_task *);
bool bx_bus_join(struct bx_task *, unsigned, uint32_t);
void bx_bus_leave(struct bx_task *, unsigned, uint32_t, bool);
void bx_bus_end(struct bx_task *);
void bx_family_scan(struct bx_task *);
void bx_dispatch_reaped(struct bx_task *, uint32_t);
int bx_port_ready(struct bx_task *, uint32_t, bool);
int bx_sem_call(struct bx_process *, enum call, uint64_t *);
void bx_sems_end(struct bx_task *);
int bx_family_begin(struct bx_process *, char **);
void bx_family_end(struct bx_task *, int);
void bx_child_signals(struct bx_process *);
int bx_child_status(struct bx_task *, uint64_t, int *);
void bx_child_reaped(struct bx_task *, uint32_t, int);
int bx_child_kill(struct bx_process *, int, unsigned);
void bx_dispatch_forget(struct bx_task *, unsigned);
void bx_dispatch_end(struct bx_task *);
int bx_process_trap(struct bx_process *, int, const uint64_t *, uint64_t *);
int bx_process_call(struct bx_process *, enum call, uint64_t *);
void bx_streams_close(struct bx_task *);
int bx_codec_stream_call(struct bx_process *, enum call, uint64_t *);
int bx_storage_begin(struct bx_task *);
int bx_container_begin(struct bx_process *, char **);
int bx_container_end(struct bx_task *, int);
int bx_relaunch(struct bx_process *, uint64_t, uint64_t, uint64_t);
int bx_exec_call(struct bx_process *, enum call, uint64_t *);
int bx_fork(struct bx_process *, uint64_t *);
void bx_spawn_failed(struct bx_process *, int);
int bx_frame_begin(struct bx_process *, char **);
int64_t bx_frame_wake(struct bx_process *);
void bx_storage_end(struct bx_task *);
int bx_files(struct bx_process *, int, const uint64_t *, uint64_t *);
int bx_ulock_trap(struct bx_process *, int, const uint64_t *, uint64_t *);
int bx_ulock_call(struct bx_process *, enum call, uint64_t *);
int bx_event_trap(struct bx_process *, int, const uint64_t *, uint64_t *);
int bx_event_call(struct bx_process *, enum call, uint64_t *);
struct bx_message *bx_take_event(struct bx_task *, uint32_t);
void bx_drop_event(struct bx_task *, struct bx_message *);
int bx_port_event(struct bx_process *, uint32_t, uint32_t *, uint64_t *,
                  struct bx_message *, unsigned *);
int bx_perform_work(struct bx_process *);
int bx_spawn(struct bx_process *, uint64_t, uint64_t, uint64_t, uint64_t, const struct bx_work *);
int bx_dispatch_call(struct bx_process *, enum call, uint64_t *);
int bx_aio_call(struct bx_process *, enum call, uint64_t *);
int bx_aio_trap(struct bx_process *, int, const uint64_t *, uint64_t *);
int bx_file_call(struct bx_process *, enum call, uint64_t *);
int bx_share_call(struct bx_process *, enum call, uint64_t *);
int bx_file_mapping(struct bx_process *, const uint64_t *, uint64_t *);
int bx_share_reset(struct bx_process *, uint64_t, uint64_t);
bool bx_share_port_drop(struct bx_process *, uint32_t);
void bx_signal_queue(struct bx_process *, unsigned);
int bx_thread_state(struct bx_process *, struct bx_process *, bool, unsigned, uint64_t, uint64_t);
int bx_mask_call(struct bx_process *, uint64_t, uint64_t, uint64_t);
int bx_kernel_call(struct bx_process *, enum call, uint64_t *);
int bx_errno(struct bx_process *, uint64_t *, int);
int bx_bsd(struct bx_process *, int32_t, const uint64_t *, uint64_t *);
int bx_vm_allocate(struct bx_process *, uint64_t *, size_t, bool);
int bx_vm_free(struct bx_process *, uint64_t, size_t);
int bx_mincore(struct bx_process *, const uint64_t *);
int bx_shared_region(struct bx_process *, uint64_t);
int bx_sysctl(struct bx_process *, const uint64_t *, bool);
int bx_wait(struct bx_process *, const struct timespec *);
int bx_delay(struct bx_process *, struct timespec, struct timespec *);
uint32_t bx_pid(struct bx_process *);
int bx_stream(const struct bx_process *, uint64_t);
int bx_text_call(struct bx_process *, uint64_t *);
int bx_stream_call(struct bx_process *, enum call, uint64_t *);
int bx_stream_write(struct bx_process *, int, const void *, size_t, uint64_t *);
int bx_stream_get(struct bx_process *, int);
int bx_scan(struct bx_process *, enum call, uint64_t *);
int bx_format_args(struct bx_process *, int, uint64_t, uint64_t, uint64_t, uint64_t);
int bx_format(struct bx_process *, int, uint64_t, uint64_t, uint64_t);
const char *bx_string(struct bx_process *, uint64_t, size_t);
int bx_libsystem(struct bx_process *);
int bx_vm_trap(struct bx_process *, uint64_t, const uint64_t *, uint64_t *);
int bx_svc(struct bx_process *);
int bx_debug(struct bx_process *, const char *);
int bx_debug_before(struct bx_process *, unsigned *);
int bx_debug_exception(struct bx_process *);
void bx_debug_close(struct bx_task *);
int bx_ready(struct bx_process *, int (*)(void *), void *);
int bx_guest_dump(struct bx_process *);
int bx_sampler_open(struct bx_process *, char **);
uint64_t bx_sampler_begin(struct bx_process *);
void bx_sampler_end(struct bx_process *, uint64_t);
int bx_sampler_close(struct bx_process *);
const char *bx_env(char **, const char *);

#endif

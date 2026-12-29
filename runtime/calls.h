#ifndef BX_CALLS_H
#define BX_CALLS_H

// Mach-O C imports gain a leading underscore. Keep the name table and the
// virtual call numbers in sync, with no host function addresses in RAM.
#define BX_THREAD_CALLS(M) \
    M(pthread_create) M(pthread_join) M(pthread_detach) M(pthread_exit) \
    M(pthread_once) M(pthread_setname_np) M(pthread_getname_np) M(pthread_key_init_np) \
    M(pthread_mutexattr_init) M(pthread_mutexattr_destroy) M(pthread_mutexattr_settype) \
    M(pthread_mutexattr_gettype) M(os_unfair_lock_lock) M(os_unfair_lock_trylock) M(os_unfair_lock_unlock) \
    M(pthread_self) M(pthread_equal) M(pthread_main_np) M(pthread_threadid_np) \
    M(pthread_mach_thread_np) M(pthread_from_mach_thread_np) \
    M(pthread_get_stackaddr_np) M(pthread_get_stacksize_np) \
    M(pthread_attr_init) M(pthread_attr_destroy) M(pthread_attr_setstacksize) \
    M(pthread_attr_getstacksize) M(pthread_attr_setdetachstate) \
    M(pthread_mutex_init) M(pthread_mutex_destroy) M(pthread_mutex_lock) \
    M(pthread_mutex_trylock) M(pthread_mutex_unlock) \
    M(pthread_cond_init) M(pthread_cond_destroy) M(pthread_cond_wait) \
    M(pthread_cond_timedwait) M(pthread_cond_timedwait_relative_np) M(pthread_cond_broadcast) M(pthread_cond_signal) \
    M(pthread_key_create) M(pthread_key_delete) M(pthread_getspecific) \
    M(pthread_setspecific) M(sched_yield) M(pthread_yield_np) \
    M(mach_thread_self) M(mach_port_deallocate) M(thread_suspend) M(thread_resume) \
    M(thread_get_state) M(thread_set_state) M(thread_info) M(semaphore_create) M(semaphore_destroy) \
    M(semaphore_wait) M(semaphore_timedwait) M(semaphore_signal) M(semaphore_signal_all) \
    M(pthread_sigmask) M(sigprocmask)

#define BX_LIBC_CALLS(M) \
    M(malloc) M(calloc) M(realloc) M(free) M(malloc_size) M(posix_memalign) \
    M(bzero) M(getenv) M(atof) M(time) M(gettimeofday) M(clock_gettime) \
    M(clock_gettime_nsec_np) M(nanosleep) M(sleep) M(usleep) M(__error)

#define BX_SIGNAL_CALLS(M) \
    M(sigaction) M(signal) M(sigaltstack) M(sigpending) M(sigsuspend) M(pause) \
    M(raise) M(kill) M(pthread_kill) M(setitimer) M(getitimer) M(alarm) \
    M(setjmp) M(_setjmp) M(sigsetjmp) M(longjmp) M(_longjmp) M(siglongjmp) \
    M(sigreturn) M(qsort)

#define BX_DYLD_CALLS(M) \
    M(_dyld_image_count) M(_dyld_get_image_header) M(_dyld_get_image_name) \
    M(_dyld_get_image_vmaddr_slide) M(_dyld_register_func_for_add_image) \
    M(_NSGetExecutablePath) M(_NSGetArgc) M(_NSGetArgv) M(_NSGetEnviron) \
    M(_NSGetProgname) M(getprogname) M(dlopen) M(dlsym) M(dladdr) M(dlclose) M(dlerror) \
    M(_tlv_bootstrap) M(_tlv_atexit) M(atexit) M(__cxa_atexit) M(__cxa_finalize) M(_exit)

#define BX_POSIX_CALLS(M) \
    M(atol) M(atoll) M(strtol) M(strtoll) M(strtoul) M(strtoull) M(strtod) M(strtof) \
    M(strncmp) M(strcasecmp) M(strncasecmp) M(strchr) M(strrchr) M(strstr) M(strnlen) \
    M(strcspn) M(strspn) M(strpbrk) M(strdup) M(strndup) M(strcpy) M(strncpy) M(strcat) \
    M(strncat) M(strlcat) M(strlcpy) M(__strcpy_chk) M(__strncpy_chk) M(__strcat_chk) \
    M(__strncat_chk) M(__strlcpy_chk) M(__strlcat_chk) M(__memset_chk) M(__memmove_chk) \
    M(memchr) M(bcmp) M(bcopy) M(memset_pattern4) M(memset_pattern8) M(memset_pattern16) \
    M(setvbuf) M(setbuf) M(fputs) M(fputc) M(perror) M(strerror) M(strerror_r) M(fileno) \
    M(sprintf) M(vsnprintf) M(vsprintf) M(vprintf) M(vfprintf) M(__snprintf_chk) M(__sprintf_chk) \
    M(abs) M(labs) M(llabs) M(arc4random) M(arc4random_uniform) M(arc4random_buf) M(getentropy) \
    M(rand_r) M(aligned_alloc) M(valloc) M(malloc_good_size) M(malloc_default_zone) \
    M(malloc_zone_malloc) M(malloc_zone_calloc) M(malloc_zone_free) M(malloc_zone_size) M(abort)

#define BX_KERNEL_CALLS(M) \
    M(sysctl) M(sysctlbyname) M(proc_pidinfo) M(getuid) M(geteuid) M(getgid) M(getegid) \
    M(getppid) M(getpagesize) M(thread_selfid) M(mach_continuous_time) M(mach_approximate_time) \
    M(mach_continuous_approximate_time) M(mach_wait_until) M(mmap) M(munmap) M(mprotect) \
    M(mincore) M(madvise) M(sys_icache_invalidate) M(sys_dcache_flush) M(read) M(write) M(close) \
    M(vm_allocate) M(vm_deallocate) M(vm_protect) M(vm_read) M(vm_read_overwrite) M(vm_copy) \
    M(vm_region_64) M(mach_vm_allocate) M(mach_vm_deallocate) M(mach_vm_protect) \
    M(mach_vm_read) M(mach_vm_read_overwrite) M(mach_vm_copy) M(mach_vm_region) M(task_threads)

#define BX_ZLIB_CALLS(M) \
    M(zlibVersion) M(compressBound) M(crc32) M(adler32) M(compress) M(compress2) M(uncompress)

#define BX_CACHE_CALLS(M) \
    M(_dyld_get_shared_cache_range) M(_dyld_get_shared_cache_uuid) M(dyld_shared_cache_file_path) \
    M(__shared_region_check_np)

#define BX_MACH_CALLS(M) \
    M(mach_port_allocate) M(mach_port_insert_right) M(mach_port_mod_refs) M(mach_port_type) \
    M(mach_port_get_refs) M(mach_port_set_attributes) M(mach_port_destroy) M(mach_host_self) \
    M(host_create_mach_voucher) M(mach_voucher_extract_attr_content) M(mach_reply_port) M(mig_get_reply_port) M(mig_dealloc_reply_port) M(mach_msg) M(mach_error_string)

#define BX_FILE_CALLS(M) \
    M(open) M(openat) M(creat) M(unlink) M(access) M(stat) M(lstat) M(fstat) M(mkstemp) \
    M(pipe) M(fcntl) M(dup) M(dup2) M(pread) M(pwrite) M(lseek) M(ftruncate) M(fsync) \
    M(getcwd) M(isatty) M(uuid_unparse) M(uuid_unparse_upper) M(uuid_unparse_lower) \
    M(uuid_generate) M(uuid_generate_random) M(uuid_copy) M(uuid_compare) M(uuid_clear) M(uuid_is_null)

#define BX_SHARE_CALLS(M) \
    M(mach_make_memory_entry_64) M(vm_map) M(mach_vm_map) M(vm_remap) M(mach_vm_remap)

// In BSD trap order 313..320.
#define BX_AIO_CALLS(M) M(aio_fsync) M(aio_return) M(aio_suspend) M(aio_cancel) M(aio_error) M(aio_read) M(aio_write) M(lio_listio)

#define BX_DISPATCH_CALLS(M) \
    M(dispatch_time) M(dispatch_walltime) M(dispatch_get_global_queue) M(dispatch_queue_create) \
    M(dispatch_semaphore_create) M(dispatch_semaphore_wait) M(dispatch_semaphore_signal) \
    M(dispatch_group_create) M(dispatch_group_enter) M(dispatch_group_leave) M(dispatch_group_wait) \
    M(dispatch_after_f) M(dispatch_async_f) M(dispatch_sync_f) M(dispatch_group_async_f) \
    M(dispatch_group_notify_f) M(dispatch_retain) M(dispatch_release) M(dispatch_source_create) \
    M(dispatch_source_set_timer) M(dispatch_source_set_event_handler_f) M(dispatch_source_cancel) \
    M(dispatch_source_testcancel) M(dispatch_set_context) M(dispatch_get_context) \
    M(dispatch_suspend) M(dispatch_resume) M(dispatch_activate)

#define BX_ULOCK_CALLS(M) \
    M(__ulock_wait) M(__ulock_wait2) M(__ulock_wake) M(os_sync_wait_on_address) \
    M(os_sync_wait_on_address_with_timeout) M(os_sync_wait_on_address_with_deadline) \
    M(os_sync_wake_by_address_any) M(os_sync_wake_by_address_all)

#define BX_EVENT_CALLS(M) \
    M(kqueue) M(kevent) M(kevent64) M(poll) M(select) M(pselect) M(__darwin_check_fd_set_overflow)

#define BX_NUMBER(name) BX_##name,
#define BX_BINDING(name) [BX_##name] = "_" #name,
enum call {
    PRINTF, PUTS, PUTCHAR, SNPRINTF, FPRINTF, FWRITE, FFLUSH, STRLEN, STRCMP,
    MEMCPY, MEMMOVE, MEMSET, MEMCMP, MEMCPY_CHK, STACK_FAIL, EXIT, GETPID,
    ABSOLUTE_TIME, TIMEBASE_INFO, ATOI,
    BX_THREAD_CALLS(BX_NUMBER)
    BX_LIBC_CALLS(BX_NUMBER)
    BX_SIGNAL_CALLS(BX_NUMBER)
    BX_DYLD_CALLS(BX_NUMBER)
    BX_POSIX_CALLS(BX_NUMBER)
    BX_KERNEL_CALLS(BX_NUMBER)
    BX_ZLIB_CALLS(BX_NUMBER)
    BX_CACHE_CALLS(BX_NUMBER)
    BX_MACH_CALLS(BX_NUMBER)
    BX_FILE_CALLS(BX_NUMBER)
    BX_SHARE_CALLS(BX_NUMBER)
    BX_AIO_CALLS(BX_NUMBER)
    BX_DISPATCH_CALLS(BX_NUMBER)
    BX_ULOCK_CALLS(BX_NUMBER)
    BX_EVENT_CALLS(BX_NUMBER)
    END_CALLS
};
#endif

// freestanding declarations for the ARM64 Simulator guest, no SDK needed
#ifndef BLOOD_GUEST_H
#define BLOOD_GUEST_H
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

void *malloc(size_t);
void *calloc(size_t, size_t);
void *realloc(void *, size_t);
void free(void *);
void abort(void) __attribute__((noreturn));
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strstr(const char *, const char *);
char *strchr(const char *, int);
void *memchr(const void *, int, size_t);
size_t strlen(const char *);
char *strdup(const char *);
char *strndup(const char *, size_t);
long strtol(const char *, char **, int);
int vsnprintf(char *, size_t, const char *, va_list);
int sched_yield(void);
int open(const char *, int, ...);
int close(int);
long read(int, void *, size_t);

static inline void lock(atomic_bool *flag) {
    while (atomic_exchange_explicit(flag, true, memory_order_acquire)) sched_yield();
}
static inline void unlock(atomic_bool *flag) {
    atomic_store_explicit(flag, false, memory_order_release);
}
#endif

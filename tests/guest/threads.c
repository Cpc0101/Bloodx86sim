// Freestanding C for the Darwin AArch64 ABI. No host pthread headers.
typedef unsigned long word;
extern int pthread_create(word *, const void *, void *(*)(void *), void *);
extern int pthread_join(word, void **);
extern word pthread_self(void), pthread_get_stacksize_np(word);
extern int pthread_key_create(word *, void (*)(void *)), pthread_key_delete(word);
extern int pthread_setspecific(word, void *);
extern void *pthread_getspecific(word);
extern int pthread_mutex_lock(void *), pthread_mutex_unlock(void *);
extern int pthread_cond_wait(void *, void *), pthread_cond_signal(void *);
extern int printf(const char *, ...);
extern void *malloc(word), *realloc(void *, word), *calloc(word, word);
extern int posix_memalign(void **, word, word);
extern void free(void *);
extern char *getenv(const char *);

static word mutex[8], cond[8], key;
static int answer, destroyed;

static void drop(void *v) {
    if (!pthread_getspecific(key)) ++destroyed;
    if (v == (void *)1) pthread_setspecific(key, (void *)2);
}

static void *child(void *arg) {
    if (pthread_getspecific(key) || pthread_setspecific(key, arg)) return 0;
    if (pthread_get_stacksize_np(pthread_self()) < 16384) return 0;
    if (pthread_mutex_lock(mutex)) return 0;
    answer = 42;
    pthread_cond_signal(cond);
    pthread_mutex_unlock(mutex);
    return (void *)0x123456789abcdef0ul;
}

int main(void) {
    const char *value = getenv("BX_VALUE");
    if (!value || *value != 'v') return 1;
    void *aligned;
    if (posix_memalign(&aligned, 65536, 4096) || ((word)aligned & 65535)) return 2;
    char *buf = calloc(1024, 2);
    if (!buf || buf[2047] || malloc(~0ul)) return 3;
    buf[0] = 11;
    buf = realloc(buf, 32768);
    if (!buf || buf[0] != 11) return 4;
    free(buf);
    free(aligned);
    if (pthread_key_create(&key, drop) || pthread_setspecific(key, (void *)3)) return 5;
    if (pthread_mutex_lock(mutex)) return 6;
    word tid;
    if (pthread_create(&tid, 0, child, (void *)1)) return 7;
    while (!answer) if (pthread_cond_wait(cond, mutex)) return 8;
    if (pthread_mutex_unlock(mutex)) return 9;
    void *ret;
    if (pthread_join(tid, &ret) || (word)ret != 0x123456789abcdef0ul) return 10;
    if (pthread_getspecific(key) != (void *)3 || pthread_key_delete(key)) return 11;
    printf("guest threads %d, destructors %d\n", answer, destroyed);
    return destroyed != 2;
}

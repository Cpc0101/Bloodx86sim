typedef unsigned long u64;
struct event {
    u64 ident;
    short filter;
    unsigned short flags;
    unsigned notes;
    long data;
    u64 cookie, ext[2];
};
struct desc { int fd; short request, result; };
extern int kqueue(void), kevent64(int, const struct event *, int, struct event *, int, int, const void *);
extern int poll(struct desc *, unsigned, int), select(int, void *, void *, void *, const void *);
extern int pipe(int *), close(int), pthread_create(u64 *, void *, void *(*)(void *), void *);
extern int pthread_join(u64, void **), __ulock_wait(unsigned, void *, u64, unsigned);
extern long read(int, void *, u64), write(int, const void *, u64);
extern int os_sync_wake_by_address_all(void *, u64, unsigned);
extern int * __error(void);

static unsigned word;
static int ends[2];
static void *worker(void *arg) {
    (void)arg;
    if (write(ends[1], "x", 1) != 1) return (void *)1;
    __atomic_store_n(&word, 1, __ATOMIC_RELEASE);
    os_sync_wake_by_address_all(&word, 4, 0);
    return 0;
}
int main(void) {
    if (pipe(ends)) return 1;
    int q = kqueue();
    struct event e = {ends[0], -1, 1 | 128, 0, 0, 0xabc, {0,0}};
    if (q < 3 || kevent64(q, &e, 1, 0, 0, 0, 0)) return 2;
    u64 tid;
    if (pthread_create(&tid, 0, worker, 0)) return 3;
    if (__ulock_wait(1, &word, 0, 1000000) || !__atomic_load_n(&word, __ATOMIC_ACQUIRE)) return 4;
    struct desc pd = {ends[0], 1, 0};
    if (poll(&pd, 1, 100) != 1 || pd.result != 1) return 5;
    unsigned in = 1u << ends[0];
    if (select(ends[0]+1, &in, 0, 0, 0) != 1 || !in) return 6;
    if (kevent64(q, 0, 0, &e, 1, 1, 0) != 1 || e.data != 1 || e.cookie != 0xabc) return 7;
    if (kevent64(q, 0, 0, &e, 1, 1, 0)) return 8;
    char v;
    if (read(ends[0], &v, 1) != 1 || v != 'x') return 9;
    if (__ulock_wait(1, &word, 1, 2000) != -1 || *__error() != 60) return 10;
    e = (struct event){18, -10, 1 | 32, 0x01000000, 0, 123, {0,0}};
    if (kevent64(q, &e, 1, &e, 1, 1, 0) != 1 || e.cookie != 123) return 11;
    if (kevent64(q, 0, 0, &e, 1, 1, 0)) return 12;
    void *status = (void *)1;
    if (pthread_join(tid, &status) || status) return 13;
    if (close(ends[1]) || poll(&pd, 1, 0) != 1 || !(pd.result & 16)) return 14;
    return close(ends[0]) || close(q);
}

typedef unsigned long word;
extern int pthread_create(word *, const void *, void *(*)(void *), void *);
extern int pthread_join(word, void **);
extern void _tlv_atexit(void (*)(void *), void *);
extern int printf(const char *, ...);
static __thread long number = 41;
static __thread char empty[30];
static int destructors;

static void cleanup(void *value) {
    if (value == &number && number == 42 && empty[7] == 7) ++destructors;
}

static void *child(void *arg) {
    if (&number == arg || number != 41 || empty[7] != 0) return (void *)1;
    ++number;
    empty[7] = 7;
    _tlv_atexit(cleanup, &number);
    return 0;
}

int main(void) {
    number = 64;
    empty[7] = 9;
    for (int i = 0; i < 5; ++i) {
        word thread;
        void *rc;
        if (pthread_create(&thread, 0, child, &number)) return 1;
        if (pthread_join(thread, &rc) || rc) return 2;
    }
    if (number != 64 || empty[7] != 9 || destructors != 5) return 3;
    printf("TLS %ld, cleanups %d\n", number, destructors);
    return 0;
}

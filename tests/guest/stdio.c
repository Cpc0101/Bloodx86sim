// Waiting on inherited input must release the dispatch gate. A signal
// arriving during pthread_cond_wait must not lose the reacquired mutex.
typedef unsigned long word;
extern int pthread_create(word *, const void *, void *(*)(void *), void *);
extern int pthread_join(word, void **), pthread_kill(word, int);
extern word pthread_self(void);
extern int pthread_mutex_lock(void *), pthread_mutex_unlock(void *), pthread_cond_wait(void *, void *);
struct action { void (*handler)(int, void *, void *); unsigned mask, flags; };
extern int sigaction(int, const struct action *, struct action *);
extern long read(int, void *, word), write(int, const void *, word);
extern int usleep(unsigned);
static word mutex[8], cond[8], parent;
static volatile int seen;
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

static void caught(int sig, void *info, void *ctx) {
    (void)info; (void)ctx;
    seen = sig;
}
static void *signal_parent(void *arg) {
    if (pthread_mutex_lock(mutex) || pthread_kill(parent, 30)) return (void *)1;
    usleep(20000);
    if (pthread_mutex_unlock(mutex)) return (void *)2;
    usleep(30000);
    return write(1, "ready", 5) == 5 ? arg : (void *)3;
}
int main(void) {
    word thread;
    void *result;
    parent = pthread_self();
    struct action act = {caught, 0, 64};
    CHECK(!sigaction(30, &act, 0));
    CHECK(!pthread_mutex_lock(mutex));
    CHECK(!pthread_create(&thread, 0, signal_parent, 0));
    CHECK(!pthread_cond_wait(cond, mutex));
    CHECK(!pthread_mutex_unlock(mutex));
    CHECK(seen == 30);
    char c;
    CHECK(read(0, &c, 1) == 1 && c == '!');
    CHECK(!pthread_join(thread, &result) && !result);
    return 0;
}

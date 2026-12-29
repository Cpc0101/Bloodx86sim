typedef unsigned long word;
extern word dispatch_semaphore_create(long), dispatch_group_create(void);
extern long dispatch_semaphore_wait(word, word), dispatch_semaphore_signal(word);
extern long dispatch_group_wait(word, word);
extern word dispatch_queue_create(const char *, word), dispatch_get_global_queue(long, word);
extern void dispatch_group_async_f(word, word, void *, void (*)(void *));
extern void dispatch_group_notify_f(word, word, void *, void (*)(void *));
extern void dispatch_sync_f(word, void *, void (*)(void *));
extern word dispatch_source_create(const void *, word, word, word);
extern const char _dispatch_source_type_timer;
extern void dispatch_set_context(word, void *), dispatch_resume(word), dispatch_release(word);
extern void dispatch_source_set_timer(word, word, word, word);
extern void dispatch_source_set_event_handler_f(word, void (*)(void *));
extern void dispatch_source_cancel(word);
extern long dispatch_source_testcancel(word);
extern word dispatch_time(word, long), dispatch_walltime(const void *, long);
extern int pthread_main_np(void);

static volatile word value;
static int ticks;
static word sem, timer;

static void append(void *x) { value = value * 10 + (word)x; }
static void notify(void *s) { dispatch_semaphore_signal((word)s); }
static void tick(void *s) {
    if (pthread_main_np()) ticks = -100;
    if (++ticks == 3) {
        dispatch_source_cancel(timer);
        notify(s);
    }
}
int main(void) {
    word serial = dispatch_queue_create("ordered", 0), group = dispatch_group_create();
    word concurrent = dispatch_get_global_queue(0, 0);
    sem = dispatch_semaphore_create(0);
    if (!serial || !group || !concurrent || !sem || !dispatch_semaphore_wait(sem, 0)) return 1;
    for (word i = 1; i <= 6; ++i) dispatch_group_async_f(group, serial, (void *)i, append);
    dispatch_group_notify_f(group, concurrent, (void *)sem, notify);
    if (dispatch_semaphore_wait(sem, dispatch_time(0, 2000000000)) || dispatch_group_wait(group, 0)) return 2;
    dispatch_sync_f(serial, (void *)7, append);
    if (value != 1234567) return 3;
    timer = dispatch_source_create(&_dispatch_source_type_timer, 0, 0, serial);
    if (!timer) return 4;
    dispatch_source_set_event_handler_f(timer, tick);
    dispatch_set_context(timer, (void *)sem);
    dispatch_source_set_timer(timer, dispatch_time(0, 1000000), 2000000, 0);
    dispatch_resume(timer);
    if (dispatch_semaphore_wait(sem, dispatch_walltime(0, 2000000000))) return 5;
    if (ticks != 3 || !dispatch_source_testcancel(timer)) return 6;
    dispatch_release(timer);
    dispatch_release(group);
    dispatch_release(sem);
    dispatch_release(serial);
    return 0;
}

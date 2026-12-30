typedef unsigned long word;
struct event {
    word id;
    short filter;
    unsigned short flags;
    unsigned notes;
    long data;
    word cookie, ext[2];
};
extern int kqueue(void), kevent64(int, const struct event *, int, struct event *, int, int, const void *);
extern int getpid(void), fork(void), waitpid(int, int *, int), close(int), *__error(void);
extern int proc_pid_rusage(int, int, void *);
extern unsigned mach_task_self_;
extern int mach_port_construct(unsigned, void *, word, unsigned *);
extern int mach_port_destruct(unsigned, unsigned, int, word);
extern int mach_port_deallocate(unsigned, unsigned);
extern int task_set_special_port(unsigned, int, unsigned), task_get_special_port(unsigned, int, unsigned *);
extern void _exit(int);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

int main(void) {
    unsigned opts[6] = {0x91}, name = 0, out = 0, task = mach_task_self_;
    CHECK(!mach_port_construct(task, opts, 0x123, &name));
    CHECK(!task_set_special_port(task, 4, name));
    CHECK(!mach_port_deallocate(task, name));
    CHECK(!task_get_special_port(task, 4, &out) && out == name);
    CHECK(!task_set_special_port(task, 4, 0));
    CHECK(mach_port_destruct(task, name, -1, 0x456) != 0);
    CHECK(!mach_port_destruct(task, name, -1, 0x123));
    CHECK(task_set_special_port(task, 4, name) != 0);
    word r[38] = {0};
    r[37] = 42;
    CHECK(!proc_pid_rusage(getpid(), 4, r) && r[10] && !r[11] && r[37] == 42);
    CHECK(proc_pid_rusage(1, 4, r) == -1 && *__error() == 3);
    int q = kqueue();
    CHECK(q >= 3);
    struct event sub = {1, -5, 1, 0x84000000, 0, 246, {0,0}}, e;
    CHECK(kevent64(q, &sub, 1, 0, 0, 0, 0) == -1 && *__error() == 3);
    int pid = fork();
    if (!pid) _exit(7);
    CHECK(pid > 0);
    sub.id = pid;
    CHECK(!kevent64(q, &sub, 1, 0, 0, 0, 0));
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && status == 7 * 256);
    CHECK(proc_pid_rusage(pid, 4, r) == -1 && *__error() == 3);
    CHECK(kevent64(q, 0, 0, &e, 1, 1, 0) == 1);
    CHECK(e.id == (word)pid && e.filter == -5 && e.notes == 0x84000000);
    CHECK(e.data == status && e.cookie == 246);
    CHECK(!kevent64(q, 0, 0, &e, 1, 1, 0));
    CHECK(!close(q));
    return 0;
}

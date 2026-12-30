// COW memory, shared pipe ends, process budget and Darwin wait status.
typedef unsigned long word;
extern int fork(void), waitpid(int, int *, int), wait(int *), getpid(void), getppid(void);
extern int kill(int, int), pipe(int *), close(int), pause(void), *__error(void);
extern long write(int, const void *, word), read(int, void *, word);
extern void _exit(int);
extern int signal(int, void (*)(int));
static volatile int token;
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)

static void stop(int signum) { _exit(signum + 1); }

int main(int argc, char **argv) {
    int parent = getpid(), fds[2], status = 0;
    if (argc == 2 && argv[1][0] == 'd') {
        CHECK(fork() < 0 && *__error() == 78);
        return 0;
    }
    CHECK(!pipe(fds));
    CHECK(kill(-1, 0) == -1 && *__error() == 3);
    CHECK(waitpid(-1, &status, 1) < 0 && *__error() == 10);
    int pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        token = 42;
        CHECK(getppid() == parent && getpid() != parent);
        CHECK(!close(fds[0]));
        CHECK(kill(parent, 0) < 0 && *__error() == 3);
        CHECK(fork() < 0);
        CHECK(signal(30, stop) == 0);
        CHECK(write(fds[1], "ok", 2) == 2 && !close(fds[1]));
        for (;;) pause();
    }
    char bytes[2];
    CHECK(!close(fds[1]));
    CHECK(read(fds[0], bytes, 2) == 2 && bytes[0] == 'o' && bytes[1] == 'k');
    CHECK(read(fds[0], bytes, 1) == 0 && !close(fds[0]));
    CHECK(token == 0 && !kill(pid, 0));
    CHECK(waitpid(pid, &status, 1) == 0);
    CHECK(waitpid(pid, (int *)1, 0) < 0 && *__error() == 14);
    CHECK(fork() < 0 && *__error() == 35);
    CHECK(!kill(pid, 30));
    CHECK(wait(&status) == pid && status == (31 << 8));
    CHECK(kill(pid, 0) < 0 && waitpid(pid, &status, 0) < 0);
    pid = fork();
    if (!pid) _exit(139);
    CHECK(waitpid(pid, &status, 0) == pid && status == (139 << 8));
    pid = fork();
    if (!pid) for (;;) pause();
    CHECK(!kill(pid, 9) && waitpid(pid, &status, 0) == pid && status == 9);
    pid = fork();
    if (!pid) for (;;) pause();
    CHECK(pid > 0);
    // Parent return must also reap an otherwise blocked child.
    return 0;
}

// Exercise Darwin spawn through the same ARM64 ABI as a Simulator app.
typedef unsigned long word;
typedef void *handle;
extern int posix_spawn(int *, const char *, handle *, handle *, char **, char **);
extern int posix_spawnattr_init(handle *), posix_spawnattr_destroy(handle *);
extern int posix_spawnattr_setflags(handle *, short), posix_spawnattr_getflags(handle *, short *);
extern int posix_spawnattr_setsigmask(handle *, unsigned *), posix_spawnattr_getsigmask(handle *, unsigned *);
extern int posix_spawnattr_setsigdefault(handle *, unsigned *), posix_spawnattr_getsigdefault(handle *, unsigned *);
extern int posix_spawn_file_actions_init(handle *), posix_spawn_file_actions_destroy(handle *);
extern int posix_spawn_file_actions_addclose(handle *, int), posix_spawn_file_actions_adddup2(handle *, int, int);
extern int posix_spawn_file_actions_addinherit_np(handle *, int);
extern int getpid(void), waitpid(int, int *, int), *__error(void);
extern int close(int), dup(int), dup2(int, int), pipe(int *), open(const char *, int, ...), unlink(const char *);
extern int fcntl(int, int, ...), strcmp(const char *, const char *), sigprocmask(int, unsigned *, unsigned *);
extern int snprintf(char *, word, const char *, ...), printf(const char *, ...), puts(const char *), atoi(const char *);
extern void perror(const char *);
extern void *signal(int, void *);
extern long read(int, void *, word), write(int, const void *, word), pwrite(int, const void *, word, long);
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)
enum { USR1 = 1u << 29, UNMASKABLE = (1u << 8) | (1u << 16) };
static char buffer[8192];

int main(int argc, char **argv) {
    unsigned current = 0;
    if (argc == 6) {
        int repeat = !strcmp(argv[1], "same"), inherited = atoi(argv[3]), dropped = atoi(argv[4]);
        CHECK((getpid() == atoi(argv[2])) == repeat);
        CHECK(!sigprocmask(1, 0, &current) && current == USR1);
        CHECK(signal(30, 0) == 0);
        CHECK(fcntl(inherited, 1) == 0 && fcntl(dropped, 1) < 0 && *__error() == 9);
        CHECK(fcntl(0, 1) < 0 && *__error() == 9);
        CHECK(printf("n=%d ", 12) == 5);
        CHECK(write(2, "e", 1) == 1 && puts("nd") >= 0);
        *__error() = 9;
        perror("test");
        if (repeat) {
            int reader = atoi(argv[5]);
            long n = read(reader, buffer, sizeof buffer - 1);
            CHECK(n > 0);
            buffer[n] = 0;
            CHECK(!strcmp(buffer, "n=12 end\ntest: Bad file descriptor\n") && !close(reader));
            CHECK(dup2(inherited, 1) == 1 && !close(inherited));
            CHECK(puts("spawn ok") >= 0);
        }
        return 0;
    }
    int setexec = argc == 2, child = -1, status;
    handle attr = 0, actions = 0;
    unsigned defaults = USR1, mask = USR1 | UNMASKABLE;
    short flags = 0;
    CHECK(posix_spawnattr_getflags(&attr, &flags) == 22);
    CHECK(!posix_spawnattr_init(&attr) && !posix_spawn_file_actions_init(&actions));
    CHECK(posix_spawnattr_setflags(&attr, 1) == 45);
    CHECK(posix_spawnattr_getflags(&attr, (void *)1) == 14);
    CHECK(!posix_spawnattr_setflags(&attr, 0x40));
    CHECK(!posix_spawnattr_getflags(&attr, &flags) && flags == 0x40);
    CHECK(!posix_spawnattr_setsigmask(&attr, &mask));
    CHECK(!posix_spawnattr_getsigmask(&attr, &current) && current == mask);
    CHECK(!posix_spawnattr_setsigdefault(&attr, &defaults));
    CHECK(!posix_spawnattr_getsigdefault(&attr, &current) && current == defaults);
    CHECK(!signal(30, (void *)1));
    CHECK(posix_spawn_file_actions_addclose(&actions, -1) == 9);
    CHECK(!posix_spawn_file_actions_addclose(&actions, 1));
    CHECK(!posix_spawn_file_actions_adddup2(&actions, 1, 2));
    CHECK(posix_spawn(&child, argv[0], &actions, &attr, argv, 0) == 9);
    CHECK(!posix_spawn_file_actions_destroy(&actions) && !actions);
    CHECK(posix_spawn_file_actions_destroy(&actions) == 22);
    CHECK(puts("alive") >= 0 && child == -1);
    flags = 0x400c | (setexec ? 0x40 : 0);
    CHECK(!posix_spawnattr_setflags(&attr, flags));
    int fds[2], saved = dup(1);
    CHECK(saved >= 3 && !fcntl(saved, 2, 1) && !pipe(fds));
    CHECK(!posix_spawn_file_actions_init(&actions));
    CHECK(!posix_spawn_file_actions_adddup2(&actions, fds[1], 1));
    CHECK(!posix_spawn_file_actions_adddup2(&actions, 1, 2));
    if (setexec) CHECK(!posix_spawn_file_actions_addinherit_np(&actions, fds[0]));
    else CHECK(!posix_spawn_file_actions_addclose(&actions, fds[0]));
    CHECK(!posix_spawn_file_actions_addclose(&actions, fds[1]));
    CHECK(!posix_spawn_file_actions_addinherit_np(&actions, saved));
    char reader[24], keep[24], drop[24], pid[24];
    snprintf(reader, sizeof reader, "%d", fds[0]);
    snprintf(keep, sizeof keep, "%d", saved);
    snprintf(drop, sizeof drop, "%d", fds[1]);
    snprintf(pid, sizeof pid, "%d", getpid());
    char *copy = "/tmp/guest-copy";
    char *args[] = {copy, setexec ? "same" : "other", pid, keep, drop, reader, 0};
    int bad = open(copy, 0x602, 0644);
    CHECK(bad >= 3 && !close(bad));
    CHECK(posix_spawn(&child, copy, &actions, &attr, args, 0) == 13 && child == -1);
    CHECK(!unlink(copy));
    int src = open(argv[0], 0), dst = open(copy, 0x602, 0755);
    CHECK(src >= 3 && dst >= 3);
    long n, total = 0;
    char last = 0;
    while ((n = read(src, buffer, sizeof buffer)) > 0) {
        CHECK(write(dst, buffer, n) == n);
        total += n;
        last = buffer[n - 1];
    }
    CHECK(!n && total > 0 && !close(src));
    last ^= 1;
    CHECK(pwrite(dst, &last, 1, total - 1) == 1);
    CHECK(posix_spawn(&child, copy, &actions, &attr, args, 0) == 8 && child == -1);
    last ^= 1;
    CHECK(pwrite(dst, &last, 1, total - 1) == 1 && !close(dst));
    CHECK(!posix_spawn(&child, copy, &actions, &attr, args, 0));
    CHECK(!setexec && child > 0 && !close(fds[1]));
    CHECK(fcntl(saved, 1) == 1 && !close(saved));
    CHECK(!sigprocmask(1, 0, &current) && !current && signal(30, 0) == (void *)1);
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    n = read(fds[0], buffer, sizeof buffer - 1);
    CHECK(n > 0);
    buffer[n] = 0;
    CHECK(!strcmp(buffer, "n=12 end\ntest: Bad file descriptor\n"));
    CHECK(!read(fds[0], buffer, 1) && !close(fds[0]));
    CHECK(!posix_spawnattr_destroy(&attr) && !attr && !posix_spawn_file_actions_destroy(&actions));
    CHECK(puts("spawn ok") >= 0);
    return 0;
}

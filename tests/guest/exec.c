// Only the original guest bytes are executable. The guest environment may
// contain host option names, but they remain ordinary guest strings.
typedef unsigned long word;
extern int setenv(const char *, const char *, int), unsetenv(const char *);
extern const char *getenv(const char *);
extern int execve(const char *, char **, char **), execv(const char *, char **);
extern int posix_spawn(int *, const char *, const void *, const void *, char **, char **);
extern int getpid(void), getrusage(int, void *), wait4(int, int *, int, void *), *__error(void);
extern int close(int), dup(int), pipe(int *), open(const char *, int, ...), unlink(const char *);
extern int rename(const char *, const char *), fcntl(int, int, ...), strcmp(const char *, const char *);
extern int snprintf(char *, word, const char *, ...), atoi(const char *);
extern long read(int, void *, word), write(int, const void *, word);
extern char **environ;
static int initialized;
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)

int main(int argc, char **argv) {
    CHECK(!initialized);
    initialized = 1;
    if (argc == 4) {
        int dest = atoi(argv[2]), closed = atoi(argv[3]);
        CHECK(!strcmp(argv[1], "child"));
        CHECK(!getenv("BX_GUEST_EXEC") && !strcmp(getenv("BLOODX86SIM_AOT"), "invalid"));
        CHECK(write(closed, "?", 1) < 0 && *__error() == 9);
        CHECK(write(dest, "!", 1) == 1);
        return 6;
    }
    if (argc == 3) {
        CHECK(!strcmp(argv[1], "second") && atoi(argv[2]) == getpid());
        CHECK(!strcmp(getenv("BX_GUEST_EXEC"), "yes"));
        char *args[] = {argv[0], "last", 0};
        char *env[] = {"BX_GUEST_EXEC=again", "BLOODX86SIM_CHILDREN=900", 0};
        execve(argv[0], args, env);
        return 3;
    }
    if (argc == 2) {
        CHECK(!strcmp(argv[1], "last"));
        CHECK(!strcmp(getenv("BX_GUEST_EXEC"), "again"));
        CHECK(!strcmp(getenv("BLOODX86SIM_CHILDREN"), "900") && !environ[2]);
        return 0;
    }
    CHECK(!setenv("BX_GUEST_EXEC", "yes", 1));
    CHECK(!setenv("BX_GUEST_EXEC", "ignored", 0));
    CHECK(!strcmp(getenv("BX_GUEST_EXEC"), "yes"));
    CHECK(!setenv("BX_REMOVE_ME", "x", 1));
    CHECK(!unsetenv("BX_REMOVE_ME") && !getenv("BX_REMOVE_ME"));
    CHECK(unsetenv("bad=key") < 0 && *__error() == 22);
    CHECK(execv("/bin/sh", argv) < 0 && *__error() == 2);
    CHECK(execve(argv[0], (char **)1, 0) < 0 && *__error() == 14);
    int pipefd[2], child = 0, status = 0;
    CHECK(!pipe(pipefd));
    int alias = dup(pipefd[1]);
    CHECK(alias >= 3 && !fcntl(pipefd[1], 2, 1));
    CHECK(!fcntl(alias, 1) && fcntl(pipefd[1], 1) == 1);
    char keep[24], drop[24], pid[24], c;
    snprintf(keep, sizeof keep, "%d", alias);
    snprintf(drop, sizeof drop, "%d", pipefd[1]);
    char *args[] = {argv[0], "child", keep, drop, 0};
    char *env[] = {"BLOODX86SIM_AOT=invalid", 0};
    // Failed activations must not consume a slot or leave waitable children.
    for (int i = 0; i < 8; ++i)
        CHECK(posix_spawn(&child, "/bin/sh", 0, 0, args, env) == 2 && !child);
    CHECK(!posix_spawn(&child, argv[0], 0, 0, args, env) && child > 0);
    CHECK(!close(pipefd[1]) && !close(alias));
    CHECK(read(pipefd[0], &c, 1) == 1 && c == '!');
    CHECK(!close(pipefd[0]));
    word usage[19] = {0};
    usage[18] = 55;
    CHECK(wait4(child, &status, 0, usage) == child && status == (6 << 8));
    CHECK(usage[18] == 55 && usage[4] && !getrusage(0, usage) && usage[4] && usage[18] == 55);
    CHECK(getrusage(2, usage) < 0 && *__error() == 22);
    int src = open("/tmp/from", 0x602, 0600), old = open("/tmp/to", 0x602, 0600);
    CHECK(src >= 3 && old >= 3 && write(src, "z", 1) == 1);
    CHECK(!rename("/tmp/from", "/tmp/to") && !close(src));
    CHECK(open("/tmp/from", 0) < 0 && !read(old, &c, 1));
    src = open("/tmp/to", 0);
    CHECK(src >= 3 && !unlink("/tmp/to") && read(src, &c, 1) == 1 && c == 'z');
    CHECK(!close(src) && !close(old));
    snprintf(pid, sizeof pid, "%d", getpid());
    char *second[] = {argv[0], "second", pid, 0};
    execv(argv[0], second);
    return 2;
}

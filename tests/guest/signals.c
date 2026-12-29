typedef unsigned long word;
struct action { void (*handler)(int, void *, void *); unsigned mask, flags; };
struct altstack { void *base; word size; unsigned flags, pad; };
extern int sigaction(int, const struct action *, struct action *);
extern int sigaltstack(const struct altstack *, struct altstack *);
extern int sigsetjmp(void *, int) __attribute__((returns_twice));
extern void siglongjmp(void *, int) __attribute__((noreturn));
extern int puts(const char *), raise(int);
extern void qsort(void *, word, word, int (*)(const void *, const void *));

static char alt[65536];
static word jump[32];
static volatile int count, fail;

static void handler(int sig, void *info, void *ctx) {
    word sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    if (sp < (word)alt || sp >= (word)(alt + sizeof alt)) fail = 1;
    if (*(int *)info != sig) fail = 2;
    word *mc = *(word **)((char *)ctx + 48);
    if (sig == 4) {
        mc[34] += 4; // resume beyond the invalid instruction
        ++count;
    } else if (sig == 11) {
        if (mc[0] != 8) fail = 3;
        ++count;
        siglongjmp(jump, 7);
    } else if (sig == 30) ++count;
    else fail = 4;
}

static int compare(const void *a, const void *b) {
    raise(30);
    return *(const int *)a - *(const int *)b;
}

int main(void) {
    struct altstack stack = {alt, sizeof alt, 0, 0};
    struct action action = {handler, 0, 65};
    if (sigaltstack(&stack, 0) || sigaction(4, &action, 0) ||
        sigaction(11, &action, 0) || sigaction(30, &action, 0)) return 1;
    __asm__ volatile(".long 0");
    if (count != 1) return 2;
    int rc = sigsetjmp(jump, 1);
    if (!rc) {
        *(volatile int *)8 = 100;
        return 3;
    }
    if (rc != 7 || count != 2) return 4;
    int a[3] = {5, 3, 1};
    qsort(a, 3, 4, compare);
    if (a[0] != 1 || a[1] != 3 || a[2] != 5 || count < 4) return 5;
    if (fail) return fail + 10;
    puts("signal recovery ok");
    return 0;
}

extern int leaf(int), leaf_value, puts(const char *);
static int state;
static int (*volatile fn)(int) = leaf;
__attribute__((constructor)) static void init(void) {
    state = fn(leaf_value);
    puts("branch init");
}
__attribute__((destructor)) static void fini(void) { puts("branch fini"); }
int branch(void) { return state; }

extern int branch(void), puts(const char *);
static int value;
__attribute__((constructor)) static void init(void) { value = branch(); puts("plugin init"); }
int extra(int n) { return value + n; }

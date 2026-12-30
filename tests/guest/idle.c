// The guest waits twice. An earlier host trim must not report the guest
// timer as elapsed, lose the main thread registers or change the loop.
extern int usleep(unsigned);
extern unsigned long clock_gettime_nsec_np(int);
static volatile unsigned long sum;
static int cycle(void) {
    for (unsigned i = 1; i <= 2000; ++i) sum += i;
    unsigned long start = clock_gettime_nsec_np(6);
    if (usleep(40000)) return 1;
    return clock_gettime_nsec_np(6) - start < 35000000;
}
int main(void) {
    if (cycle() || cycle()) return 1;
    return sum == 4002000 ? 0 : 2;
}

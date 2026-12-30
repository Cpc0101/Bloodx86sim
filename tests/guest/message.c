// Small Simulator-ABI object/cache fixture. All addresses refer to this
// image or its guest stack. The fallback dylib deliberately returns 99.
typedef unsigned long word;
struct bucket { word value, selector; };
struct klass { word isa, parent, cache; };
extern int usleep(unsigned);
extern word objc_msgSend(void *, word) __asm__("_objc_msgSend");

static word answer(void *self, word selector) {
    return self && selector == 0x40 ? 42 : 55;
}

int main(int argc, char **argv) {
    (void)argv;
    struct bucket table[4] __attribute__((aligned(16))) = {{0}};
    struct klass cls = {0, 0, ((word)3 << 48) | (word)table};
    word object = (word)&cls | 1;
    word value = (word)answer ^ (word)&cls;
    table[0] = (struct bucket){value, 0x40};
    if (argc == 1) return (int)objc_msgSend(&object, 0x40);
    if (objc_msgSend(&object, 0x40) != 42) return 1;
    if (argc == 3 && usleep(20000)) return 15;
    // Collision wraps around from index zero to three.
    table[3] = table[0];
    table[0].selector = 0x44;
    if (objc_msgSend(&object, 0x40) != 42) return 2;
    if (objc_msgSend((void *)((word)&object | ((word)0x73 << 56)), 0x40) != 42) return 3;
    if (objc_msgSend(0, 0x40) != 0) return 4;
    if (objc_msgSend(&object, 0x81) != 99) return 5;
    if (objc_msgSend((void *)-1, 0x40) != 99) return 6;
    if (objc_msgSend((void *)0x00fffffffffffffful, 0x40) != 99) return 7;
    if (objc_msgSend((void *)8, 0x40) != 99) return 8;
    table[3].value = (word)&object ^ (word)&cls;
    if (objc_msgSend(&object, 0x40) != 99) return 9;
    table[3].value = 0x00fffffffffffffcul ^ (word)&cls;
    if (objc_msgSend(&object, 0x40) != 99) return 10;
    for (int i = 0; i < 4; i++) table[i] = (struct bucket){value, 0x50};
    if (objc_msgSend(&object, 0x40) != 99) return 11;
    cls.cache = ((word)3 << 48) | 0x0000fffffffffff0ul;
    if (objc_msgSend(&object, 0x40) != 99) return 12;
    cls.cache = ((word)3 << 48) | 0x10;
    if (objc_msgSend(&object, 0x40) != 99) return 13;
    object = 0x007ffffffffffff8ul;
    if (objc_msgSend(&object, 0x40) != 99) return 14;
    return 0;
}

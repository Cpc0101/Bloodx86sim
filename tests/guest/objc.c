#include "cf.h"
typedef void *Class;
typedef const char *SEL;
typedef void (*IMP)(void);
extern Class objc_allocateClassPair(Class, const char *, size_t);
extern void objc_registerClassPair(Class);
extern Class objc_getClass(const char *);
extern Class object_getClass(Ref);
extern SEL sel_registerName(const char *);
extern bool class_addMethod(Class, SEL, IMP, const char *);
extern void *class_getInstanceMethod(Class, SEL);
extern bool class_respondsToSelector(Class, SEL);
extern void *class_createInstance(Class, size_t);
extern IMP method_setImplementation(void *, IMP);
extern IMP method_getImplementation(void *);
extern const char *method_getTypeEncoding(void *);
extern void objc_msgSend(void);
extern void *objc_getAssociatedObject(void *, const void *);
extern void objc_setAssociatedObject(void *, const void *, void *, uintptr_t);
extern void *objc_retain(void *);
extern void objc_release(void *);
extern long CFGetRetainCount(Ref);
#define CHECK(e) do { if (!(e)) return __LINE__; } while (0)

typedef long (*Send)(void *, SEL, long, long, long, long, long, long, long, double, double);
static long total(void *obj, SEL sel, long a, long b, long c, long d, long e, long f, long g,
                  double scale, double bias) {
    if (!obj || !sel) return -1;
    return (long)((a + b + c + d + e + f + g) * scale + bias);
}
static long next(void *obj, SEL sel, long a, long b, long c, long d, long e, long f, long g,
                 double scale, double bias) {
    return 1 + total(obj, sel, a, b, c, d, e, f, g, scale, bias);
}

int main(void) {
    Class parent = objc_allocateClassPair(NULL, "Math", 0);
    SEL selector = sel_registerName("sum:");
    CHECK(parent && selector && selector == sel_registerName("sum:"));
    CHECK(class_addMethod(parent, selector, (IMP)total, "q@:qqqqqqqdd"));
    CHECK(!class_addMethod(parent, selector, (IMP)next, "other"));
    objc_registerClassPair(parent);
    Class child = objc_allocateClassPair(parent, "Child", 0);
    objc_registerClassPair(child);
    CHECK(objc_getClass("Math") == parent && objc_getClass("Child") == child);
    CHECK(!objc_getClass("Missing") && !objc_allocateClassPair(NULL, "Math", 0));
    void *obj = class_createInstance(child, 0);
    CHECK(obj && object_getClass(obj) == child && class_respondsToSelector(child, selector));
    void *m = class_getInstanceMethod(child, selector);
    CHECK(m && !strcmp(method_getTypeEncoding(m), "q@:qqqqqqqdd"));
    CHECK(method_getImplementation(m) == (IMP)total);
    Send send = (Send)objc_msgSend;
    CHECK(send(obj, selector, 1, 2, 3, 4, 5, 6, 7, 1.5, 2) == 44);
    CHECK(method_setImplementation(m, (IMP)next) == (IMP)total);
    CHECK(send(obj, selector, 1, 2, 3, 4, 5, 6, 7, 1.5, 2) == 45);
    CHECK(send(NULL, selector, 1, 2, 3, 4, 5, 6, 7, 1.5, 2) == 0);
    void *v = (void *)CFStringCreateWithCString(NULL, "retained", UTF8);
    CHECK(v && CFGetRetainCount(v) == 1);
    objc_setAssociatedObject(obj, m, v, 0x301);
    CHECK(objc_getAssociatedObject(obj, m) == v && CFGetRetainCount(v) == 2);
    CHECK(objc_retain(obj) == obj);
    objc_release(obj);
    CHECK(objc_getAssociatedObject(obj, m) == v);
    objc_release(obj);
    CHECK(CFGetRetainCount(v) == 1);
    CFRelease(v);
    return 0;
}

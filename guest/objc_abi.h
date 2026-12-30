#ifndef BX_OBJC_ABI_H
#define BX_OBJC_ABI_H
#include <Foundation/Foundation.h>
#include "cf.h"
extern void __bx_bridge_class(Type, Class);
extern void __bx_bridge_refs(id (*)(id), void (*)(id), Index (*)(Ref), void (*)(void *));
extern void __bx_weak_clear(void *);
extern void __bx_literal_class(Class);
extern id class_createInstance(Class, size_t);
extern id object_dispose(id);
extern id objc_retain(id);
extern void objc_release(id);
extern id objc_autorelease(id);
extern Class objc_getClass(const char *);
extern Class object_getClass(id);
extern Class class_getSuperclass(Class);
extern const char *class_getName(Class);
extern BOOL class_respondsToSelector(Class, SEL);
extern SEL sel_registerName(const char *);
extern const char *sel_getName(SEL);
extern long write(int, const void *, size_t);
extern int unlink(const char *), mkstemp(char *), rename(const char *, const char *);
extern int open_dprotected_np(const char *, int, int, int, ...);
extern int fcntl(int, int, ...), getdirentries64(int, void *, size_t, long *);
extern const char *getenv(const char *);
extern int *__error(void);
static inline BOOL bx_file_error(NSError **out, int code) {
    if (out) *out = [NSError errorWithDomain:NSPOSIXErrorDomain code:code userInfo:nil];
    return NO;
}
#endif

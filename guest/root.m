#include "objc_abi.h"
#include <objc/runtime.h>
extern id _objc_rootRetain(id), _objc_rootAutorelease(id);
extern void _objc_rootRelease(id);
extern NSUInteger _objc_rootRetainCount(id);
extern void __bx_initialized(Class);

void __bx_initialize(Class cls, SEL sel, void (*fn)(Class, SEL)) {
    @try { fn(cls, sel); }
    @finally { __bx_initialized(cls); }
}
static BOOL (*equal)(Ref, Ref);
static Ref (*description)(Ref);
void __bx_root_callbacks(BOOL (*compare)(Ref, Ref), Ref (*describe)(Ref)) {
    equal = compare;
    description = describe;
}

@implementation NSObject
+ (Class)class { return self; }
+ (instancetype)alloc { return class_createInstance(self, 0); }
+ (instancetype)new { return [[self alloc] init]; }
- (instancetype)init { return self; }
- (id)copy { return [self copyWithZone:NULL]; }
- (id)mutableCopy { return [(id<NSMutableCopying>)self mutableCopyWithZone:NULL]; }
- (id)copyWithZone:(void *)zone { (void)zone; return [self retain]; }
- (Class)class { return object_getClass(self); }
- (BOOL)isKindOfClass:(Class)cls {
    for (Class c = object_getClass(self); c; c = class_getSuperclass(c)) if (c == cls) return YES;
    return NO;
}
- (BOOL)respondsToSelector:(SEL)name { return class_respondsToSelector(object_getClass(self), name); }
- (BOOL)conformsToProtocol:(Protocol *)proto {
    for (Class c = object_getClass(self); c; c = class_getSuperclass(c))
        if (class_conformsToProtocol(c, proto)) return YES;
    return NO;
}
- (BOOL)isMemberOfClass:(Class)cls { return object_getClass(self) == cls; }
- (BOOL)isEqual:(id)obj { return equal ? equal(self, obj) : obj == self; }
- (NSUInteger)retainCount { return _objc_rootRetainCount(self); }
- (instancetype)retain { return _objc_rootRetain(self); }
- (oneway void)release { _objc_rootRelease(self); }
- (instancetype)autorelease { return _objc_rootAutorelease(self); }
- (void)dealloc { object_dispose(self); }
- (NSString *)description { return description ? objc_autorelease((id)description(self)) : nil; }
@end

@interface NSBlock : NSObject
@end
@implementation NSBlock
- (id)copyWithZone:(void *)zone {
    extern void *_Block_copy(const void *);
    (void)zone;
    return (id)_Block_copy(self);
}
@end

#ifndef BX_OBJC_RUNTIME_H
#define BX_OBJC_RUNTIME_H
#include <stddef.h>
#include <stdbool.h>
typedef struct objc_ivar *Ivar;
typedef struct objc_property *objc_property_t;
typedef struct objc_method *Method;
typedef void (*IMP)(void);
struct objc_method_description { SEL name; char *types; };
Class objc_getClass(const char *);
Class objc_lookUpClass(const char *);
Class objc_getMetaClass(const char *);
Class *objc_copyClassList(unsigned *);
int objc_getClassList(Class *, int);
Class object_getClass(id);
Class class_getSuperclass(Class);
const char *object_getClassName(id);
const char *class_getName(Class);
size_t class_getInstanceSize(Class);
bool class_isMetaClass(Class);
bool class_respondsToSelector(Class, SEL);
SEL sel_registerName(const char *);
const char *sel_getName(SEL);
bool sel_isEqual(SEL, SEL);
Class objc_allocateClassPair(Class, const char *, size_t);
void objc_registerClassPair(Class);
id class_createInstance(Class, size_t);
id object_dispose(id);
Ivar *class_copyIvarList(Class, unsigned *);
Ivar class_getInstanceVariable(Class, const char *);
const char *ivar_getName(Ivar);
const char *ivar_getTypeEncoding(Ivar);
ptrdiff_t ivar_getOffset(Ivar);
id object_getIvar(id, Ivar);
void object_setIvar(id, Ivar, id);
Method class_getClassMethod(Class, SEL);
Method class_getInstanceMethod(Class, SEL);
Method *class_copyMethodList(Class, unsigned *);
IMP class_getMethodImplementation(Class, SEL);
bool class_addMethod(Class, SEL, IMP, const char *);
IMP class_replaceMethod(Class, SEL, IMP, const char *);
IMP method_getImplementation(Method);
IMP method_setImplementation(Method, IMP);
SEL method_getName(Method);
const char *method_getTypeEncoding(Method);
void method_exchangeImplementations(Method, Method);
objc_property_t class_getProperty(Class, const char *);
objc_property_t *class_copyPropertyList(Class, unsigned *);
const char *property_getAttributes(objc_property_t);
const char *property_getName(objc_property_t);
Protocol *objc_getProtocol(const char *);
Protocol * __unsafe_unretained *objc_copyProtocolList(unsigned *);
Protocol * __unsafe_unretained *class_copyProtocolList(Class, unsigned *);
Protocol * __unsafe_unretained *protocol_copyProtocolList(Protocol *, unsigned *);
const char *protocol_getName(Protocol *);
bool class_conformsToProtocol(Class, Protocol *);
bool class_addProtocol(Class, Protocol *);
bool protocol_conformsToProtocol(Protocol *, Protocol *);
bool protocol_isEqual(Protocol *, Protocol *);
struct objc_method_description protocol_getMethodDescription(Protocol *, SEL, bool, bool);
struct objc_method_description *protocol_copyMethodDescriptionList(Protocol *, bool, bool, unsigned *);
typedef unsigned long objc_AssociationPolicy;
enum { OBJC_ASSOCIATION_ASSIGN = 0, OBJC_ASSOCIATION_RETAIN_NONATOMIC = 1,
       OBJC_ASSOCIATION_COPY_NONATOMIC = 3, OBJC_ASSOCIATION_RETAIN = 0x301, OBJC_ASSOCIATION_COPY = 0x303 };
id objc_getAssociatedObject(id, const void *);
void objc_setAssociatedObject(id, const void *, id, objc_AssociationPolicy);
void objc_removeAssociatedObjects(id);
#endif

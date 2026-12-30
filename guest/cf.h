// ABI declarations used by the SDK-free guest libraries.
#ifndef BLOOD_GUEST_CF_H
#define BLOOD_GUEST_CF_H
#include "guest.h"
typedef const void *Ref;
typedef unsigned long Type;
typedef long Index;
// Small NSNumber instances carry a signed payload in the low 32 bits.
// Tag checks always precede an isa load, including on the libobjc side.
static inline bool bx_tagged(Ref r) { return (uintptr_t)r >> 32 == 0x80000001u; }
static inline Ref bx_small_int(int32_t value) {
    return (Ref)(UINT64_C(0x8000000100000000) | (uint32_t)value);
}
struct base { const void *isa; unsigned type; atomic_uint count; };
struct runtime_class {
    Index version;
    const char *name;
    void (*init)(Ref);
    Ref (*copy)(Ref, Ref);
    void (*finalize)(Ref);
    bool (*equal)(Ref, Ref);
    unsigned long (*hash)(Ref);
    Ref (*format)(Ref, Ref);
    Ref (*description)(Ref);
};
Type _CFRuntimeRegisterClass(const struct runtime_class *);
void *_CFRuntimeCreateInstance(Ref, Type, Index, const unsigned char *);
Ref bx_canonical(Ref);
Type CFGetTypeID(Ref);
Ref CFRetain(Ref);
Index CFGetRetainCount(Ref);
void CFRelease(Ref);
bool CFEqual(Ref, Ref);
Type CFStringGetTypeID(void);
Ref CFStringCreateWithBytes(Ref, const uint8_t *, Index, unsigned, bool);
Ref CFStringCreateWithCharacters(Ref, const uint16_t *, Index);
const char *CFStringGetCStringPtr(Ref, unsigned);
Index CFStringGetLength(Ref);
Ref CFStringCreateWithFormatAndArguments(Ref, Ref, Ref, va_list);
Ref CFStringCreateWithFormat(Ref, Ref, Ref, ...);
Ref CFCopyDescription(Ref);
Ref CFStringCreateWithCString(Ref, const char *, unsigned);
bool CFStringGetCString(Ref, char *, Index, unsigned);
Type CFNumberGetTypeID(void);
Type CFBooleanGetTypeID(void);
Type CFDateGetTypeID(void);
double CFAbsoluteTimeGetCurrent(void);
Ref CFDateCreate(Ref, double);
double CFDateGetAbsoluteTime(Ref);
extern Ref const kCFBooleanTrue, kCFBooleanFalse;
bool CFBooleanGetValue(Ref);
Ref __bx_unsigned_number(uint64_t);
Ref __bx_uid(uint64_t);
bool __bx_uid_value(Ref, uint64_t *);
Ref __bx_key_at(Ref, size_t);
size_t bx_utf8_size(Ref);
size_t bx_string_offset(Ref, size_t);
bool bx_string_cluster(Ref, size_t, size_t *, size_t *);
uint16_t CFStringGetCharacterAtIndex(Ref, Index);
uint64_t __bx_unsigned_value(Ref);
Ref CFNumberCreate(Ref, Index, const void *);
bool CFNumberGetValue(Ref, Index, void *);
Type CFDictionaryGetTypeID(void);
Index CFDictionaryGetCount(Ref);
void CFDictionaryGetKeysAndValues(Ref, Ref *, Ref *);
Ref CFDictionaryGetValue(Ref, Ref);
bool CFDictionaryGetValueIfPresent(Ref, Ref, Ref *);
void *CFDictionaryCreateMutable(Ref, Index, Ref, Ref);
Ref CFDictionaryCreate(Ref, const Ref *, const Ref *, Index, Ref, Ref);
void CFDictionarySetValue(void *, Ref, Ref);
void CFDictionaryRemoveValue(void *, Ref);
void CFDictionaryRemoveAllValues(void *);
Ref CFDictionaryCreateCopy(Ref, Ref);
void *CFDictionaryCreateMutableCopy(Ref, Index, Ref);
extern const uintptr_t kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const uintptr_t kCFTypeArrayCallBacks[];
Type CFArrayGetTypeID(void);
Ref CFArrayCreate(Ref, const Ref *, Index, Ref);
void *CFArrayCreateMutable(Ref, Index, Ref);
void CFArrayAppendValue(void *, Ref);
void CFArrayInsertValueAtIndex(void *, Index, Ref);
void CFArraySetValueAtIndex(void *, Index, Ref);
void CFArrayExchangeValuesAtIndices(void *, Index, Index);
void CFArrayRemoveAllValues(void *);
Ref CFArrayCreateCopy(Ref, Ref);
void *CFArrayCreateMutableCopy(Ref, Index, Ref);
void CFArrayRemoveValueAtIndex(void *, Index);
Index CFArrayGetCount(Ref);
Ref CFArrayGetValueAtIndex(Ref, Index);
Type CFDataGetTypeID(void);
void *CFDataCreateMutable(Ref, Index);
Ref CFDataCreate(Ref, const uint8_t *, Index);
void CFDataAppendBytes(void *, const unsigned char *, Index);
const unsigned char *CFDataGetBytePtr(Ref);
Index CFDataGetLength(Ref);
Ref CFPropertyListCreateData(Ref, Ref, Index, unsigned long, Ref *);
Ref CFPropertyListCreateWithData(Ref, Ref, unsigned long, Index *, Ref *);
Ref CFBundleGetMainBundle(void);
Ref CFBundleCopyBundleURL(Ref);
Ref CFURLCopyFileSystemPath(Ref, Index);
Ref CFURLCreateFromFileSystemRepresentation(Ref, const unsigned char *, Index, bool);
Ref CFReadStreamCreateWithFile(Ref, Ref);
bool CFReadStreamOpen(Ref);
void CFReadStreamClose(Ref);
Ref CFPropertyListCreateWithStream(Ref, Ref, Index, unsigned long, Index *, Ref *);
#define BX_STRING(s) ((Ref)__builtin___CFStringMakeConstantString(s))
#define UTF8 0x08000100u
#endif

#ifndef BLOOD_GUEST_SURFACE_H
#define BLOOD_GUEST_SURFACE_H
#include "cf.h"
extern Ref const kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                 kIOSurfaceBytesPerRow, kIOSurfacePixelFormat, kIOSurfaceAllocSize;
Type IOSurfaceGetTypeID(void);
void *IOSurfaceCreate(Ref);
int IOSurfaceLock(void *, uint32_t, uint32_t *);
int IOSurfaceUnlock(void *, uint32_t, uint32_t *);
uint32_t IOSurfaceGetID(Ref);
uint32_t IOSurfaceGetSeed(Ref);
void *IOSurfaceGetBaseAddress(Ref);
size_t IOSurfaceGetWidth(Ref);
size_t IOSurfaceGetHeight(Ref);
size_t IOSurfaceGetBytesPerElement(Ref);
size_t IOSurfaceGetBytesPerRow(Ref);
size_t IOSurfaceGetAllocSize(Ref);
uint32_t IOSurfaceGetPixelFormat(Ref);
#endif

// Present locked CPU surfaces through either the built-in SFBR producer or
// an explicitly loaded x86Sim SimFramebuffer. Both paths run inside the guest.
#include "surface.h"
#include <CoreGraphics/CoreGraphics.h>
#include "../runtime/sfbr.h"
extern char *getenv(const char *);
extern int getpid(void), ftruncate(int,long), rename(const char *,const char *), unlink(const char *);
extern int setenv(const char *,const char *,int), snprintf(char *,size_t,const char *,...);
extern void *mmap(void *,size_t,int,int,int,long), *dlsym(void *,const char *);
extern int munmap(void *,size_t), usleep(unsigned);
extern long pread(int,void *,size_t,long);
extern uint64_t clock_gettime_nsec_np(int);
typedef struct bx_display {
    int w,h,stride;
    unsigned capacity;
    uint64_t sequence;
    void *surface;
    CGContextRef canvas;
    Ring *ring;
    int fd;
    Ref swap;
    bool (*begin)(Ref,uint64_t,Ref *);
    bool (*add)(Ref,Ref,uint64_t,uint64_t,Ref *,CGRect,CGRect);
    bool (*submit)(Ref,Ref *);
} BXDisplay;

static bool native(BXDisplay *d,const char *name) {
    char temp[384];
    int n=snprintf(temp,sizeof temp,"%s.%d",name,getpid());
    if (n<=0 || (size_t)n>=sizeof temp) return false;
    long length=HEADER+3*d->capacity;
    int fd=open(temp,0x602,0600);
    if (fd<0) return false;
    Ring *r=ftruncate(fd,length) ? (void *)-1 : mmap(NULL,length,3,1,fd,0);
    close(fd);
    if (r==(void *)-1) { unlink(temp); return false; }
    d->ring=r;
    memcpy(r->magic,"SFBR",4);
    r->version=3; r->slots=3; r->capacity=d->capacity;
    r->width=d->w; r->height=d->h; r->stride=d->stride; r->pid=getpid();
    if (rename(temp,name)) { unlink(temp); return false; }
    return true;
}
static bool framework(BXDisplay *d) {
    Ref (*create)(Ref,Ref)=dlsym((void *)-2,"SFBConnectionCreate");
    bool (*connect)(Ref,Ref *)=dlsym((void *)-2,"SFBConnectionConnect");
    Ref (*display)(Ref,unsigned)=dlsym((void *)-2,"SFBConnectionCopyDisplay");
    Ref (*swap)(Ref,unsigned,Ref,Ref *,CGSize)=dlsym((void *)-2,"SFBDisplayCreateSwapchain");
    d->begin=dlsym((void *)-2,"SFBSwapchainSwapBegin");
    d->add=dlsym((void *)-2,"SFBSwapchainSwapAddSurface");
    d->submit=dlsym((void *)-2,"SFBSwapchainSwapSubmit");
    if (!create || !connect || !display || !swap || !d->begin || !d->add || !d->submit) return false;
    char w[16],h[16];
    snprintf(w,sizeof w,"%d",d->w); snprintf(h,sizeof h,"%d",d->h);
    if (setenv("SIMULATOR_MAINSCREEN_WIDTH",w,1) || setenv("SIMULATOR_MAINSCREEN_HEIGHT",h,1) ||
        setenv("SIMFB_HZ","0",1) || setenv("SIMFB_LAZY_MS","0",1) || setenv("SIMFB_RING_IDLE_MS","0",1))
        return false;
    Ref conn=create(NULL,NULL);
    Ref lcd=conn && connect(conn,NULL) ? display(conn,1) : NULL;
    if (lcd) d->swap=swap(lcd,0,NULL,NULL,CGSizeMake(d->w,d->h));
    CFRelease(lcd);
    CFRelease(conn);
    return d->swap!=NULL;
}
void bx_close_display(BXDisplay *d) {
    if (!d) return;
    CGContextRelease(d->canvas);
    CFRelease(d->surface);
    CFRelease(d->swap);
    if (d->ring) munmap(d->ring,HEADER+3*d->capacity);
    if (d->fd>=0) close(d->fd);
    free(d);
}
BXDisplay *bx_open_display(size_t w,size_t h) {
    if (!w || !h || w>4096 || h>4096 || w*h>8*1024*1024) return NULL;
    BXDisplay *d=calloc(1,sizeof *d);
    if (!d) return NULL;
    d->w=w; d->h=h; d->fd=-1;
    Ref keys[]={kIOSurfaceWidth,kIOSurfaceHeight,kIOSurfacePixelFormat};
    Ref values[]={CFNumberCreate(NULL,9,&d->w),CFNumberCreate(NULL,9,&d->h),
                  CFNumberCreate(NULL,9,&(int){0x42475241})};
    Ref dict=CFDictionaryCreate(NULL,keys,values,3,kCFTypeDictionaryKeyCallBacks,kCFTypeDictionaryValueCallBacks);
    d->surface=IOSurfaceCreate(dict);
    for (int i=0;i<3;++i) CFRelease(values[i]);
    CFRelease(dict);
    if (!d->surface) goto fail;
    d->stride=IOSurfaceGetBytesPerRow(d->surface);
    d->capacity=(d->stride*h+4095)&~4095u;
    CGColorSpaceRef rgb=CGColorSpaceCreateDeviceRGB();
    d->canvas=CGBitmapContextCreate(IOSurfaceGetBaseAddress(d->surface),w,h,8,d->stride,rgb,
                                     kCGImageAlphaPremultipliedFirst|kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(rgb);
    if (!d->canvas) goto fail;
    const char *mode=getenv("BX_UI_DISPLAY"), *name=getenv("SIMFB_RING");
    if (mode && !strcmp(mode,"simfb")) {
        if (!name || !framework(d)) goto fail;
    } else if (name && !native(d,name)) goto fail;
    return d;
fail:
    bx_close_display(d);
    return NULL;
}
CGContextRef bx_begin(BXDisplay *d) {
    return !IOSurfaceLock(d->surface,0,NULL) ? d->canvas : NULL;
}
static void wake(void *ptr) {
    register long addr __asm__("x0")=(long)ptr;
    register long op __asm__("x1")=1, count __asm__("x2")=0x7fffffff, nr __asm__("x8")=202;
    __asm__ volatile("svc #0xfffe" : "+r"(addr) : "r"(op),"r"(count),"r"(nr) : "memory");
}
// SimFramebuffer suppresses duplicate presents without incrementing
// st_copied. Compare against the last completed slot before submission so a
// repeated layout cannot stall waiting for a copy that will never happen.
// Use our own validated size, even for a mapping shared with Linux readers.
static bool unchanged(BXDisplay *d) {
    if (!d->ring || !d->sequence) return false;
    unsigned i=d->ring->latest;
    if (i>=3 || d->ring->records[i].seq!=d->sequence) return false;
    const uint8_t *a=(const uint8_t *)d->ring+HEADER+i*d->capacity;
    const uint8_t *b=IOSurfaceGetBaseAddress(d->surface);
    for (int k=0;k<8;++k) {
        size_t off=(size_t)((2*k+1)*d->h/16)*d->stride;
        if (memcmp(a+off,b+off,d->stride)) return false;
    }
    return !memcmp(a,b,d->h*d->stride);
}
uint64_t bx_present(BXDisplay *d) {
    if (IOSurfaceUnlock(d->surface,0,NULL)) return 0;
    if (unchanged(d)) return d->sequence;
    uint64_t seq=++d->sequence;
    if (d->swap) {
        CGRect r=CGRectMake(0,0,d->w,d->h);
        if (!d->begin(d->swap,0,NULL) || !d->add(d->swap,d->surface,0,0,NULL,r,r) ||
            !d->submit(d->swap,NULL)) return false;
        // A callback may precede the actual copy. Never reuse the IOSurface
        // while the asynchronous producer still holds its contents.
        for (int i=0;i<5000;++i) {
            if (d->fd<0) d->fd=open(getenv("SIMFB_RING"),0);
            uint64_t copies=0;
            if (d->fd>=0 && pread(d->fd,&copies,8,offsetof(Ring,copied))==8 && copies>=seq) {
                if (!d->ring) {
                    Ring *ring=mmap(NULL,HEADER+3*d->capacity,1,1,d->fd,0);
                    if (ring==(void *)-1) return 0;
                    d->ring=ring;
                    if (memcmp(ring->magic,"SFBR",4) || ring->slots!=3 ||
                        ring->capacity!=d->capacity) return 0;
                }
                return seq;
            }
            usleep(1000);
        }
        return false;
    }
    Ring *r=d->ring;
    if (!r) return seq;
    unsigned idx=seq%3;
    Slot *slot=r->records+idx;
    ++r->submits;
    slot->seq=0;
    uint64_t start=clock_gettime_nsec_np(6);
    memcpy((char *)r+HEADER+idx*d->capacity,IOSurfaceGetBaseAddress(d->surface),d->stride*d->h);
    uint64_t elapsed=clock_gettime_nsec_np(6)-start;
    slot->time_ns=clock_gettime_nsec_np(0);
    slot->width=d->w; slot->height=d->h; slot->stride=d->stride;
    slot->age_us=elapsed/1000;
    ++r->copied;
    r->copy_ns+=elapsed;
    if (elapsed>r->copy_max_ns) r->copy_max_ns=elapsed;
    slot->seq=seq;
    r->latest=idx;
    r->seq=seq;
    wake(&r->seq);
    return seq;
}

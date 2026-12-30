// SDK-free PNG reader and writer. zlib is the only compression dependency.
// All bytes, row filters, Adam7 passes and palette lookups are handled in
// the guest, without opening a host file or exposing a native image handle.
#include "drawing.h"
#include "guest.h"

typedef uint8_t u8;
typedef uint32_t u32;
enum { MAX_PIXELS=8<<20, MAX_INPUT=32<<20, MAX_CHUNKS=4096 };
static const u8 signature[]={137,80,78,71,13,10,26,10};
static unsigned read16(const u8 *p) { return (p[0]<<8)|p[1]; }
static u32 read32(const u8 *p) { return (read16(p)<<16)|read16(p+2); }
static void write32(u8 *p,u32 n) { p[0]=n>>24; p[1]=n>>16; p[2]=n>>8; p[3]=n; }

extern void *dlopen(const char *,int), *dlsym(void *,const char *);
extern int dlclose(void *);
struct library {
    void *handle;
    unsigned long (*crc)(unsigned long,const u8 *,unsigned);
    int (*unpack)(u8 *,size_t *,const u8 *,size_t);
    size_t (*bound)(size_t);
    int (*pack)(u8 *,size_t *,const u8 *,size_t,int);
};
static bool open_z(struct library *z) {
    void *h=dlopen("/usr/lib/libz.1.dylib",1);
    if (!h) return false;
    z->handle=h;
    z->crc=dlsym(h,"crc32");
    z->unpack=dlsym(h,"uncompress");
    z->bound=dlsym(h,"compressBound");
    z->pack=dlsym(h,"compress2");
    if (z->crc && z->unpack && z->bound && z->pack) return true;
    dlclose(h);
    return false;
}

struct png {
    unsigned width,height,depth,type,bits,interlace,colors;
    u8 *data;
    size_t used;
    u32 palette[256];
    bool transparent;
    unsigned tr,tg,tb;
};

static bool header(struct png *p,const u8 *s) {
    unsigned w=read32(s), h=read32(s+4), d=s[8], type=s[9];
    if (!w || !h || w>16384 || h>16384 || w*h>MAX_PIXELS ||
        s[10] || s[11] || s[12]>1 || (d!=1 && d!=2 && d!=4 && d!=8 && d!=16)) return false;
    static const unsigned channels[]={1,0,3,1,2,0,4};
    if (type>6 || !channels[type] || (type==3 && d==16) || (type!=3 && type!=0 && d<8)) return false;
    p->width=w; p->height=h; p->depth=d; p->type=type;
    p->bits=d*channels[type]; p->interlace=s[12];
    return true;
}
static bool chunks(struct library *z,struct png *p,const u8 *data,size_t size) {
    size_t pos=8;
    bool idat=false, endData=false;
    for (unsigned i=0;i<MAX_CHUNKS && size-pos>=12;i++) {
        size_t n=read32(data+pos);
        const u8 *tag=data+pos+4, *s=tag+4;
        if (n>size-pos-12 || z->crc(0,tag,n+4)!=read32(s+n)) return false;
        pos+=n+12;
        for (int k=0;k<4;k++) if ((tag[k]|32)<'a' || (tag[k]|32)>'z') return false;
        if (tag[2]&32) return false;
        if (!i) {
            if (memcmp(tag,"IHDR",4) || n!=13 || !header(p,s)) return false;
        } else if (!memcmp(tag,"IDAT",4)) {
            if (endData || (p->type==3 && !p->colors)) return false;
            idat=true;
            memcpy(p->data+p->used,s,n);
            p->used+=n;
        } else if (!memcmp(tag,"IEND",4)) {
            return !n && pos==size && p->used;
        } else if (!memcmp(tag,"PLTE",4)) {
            if (idat || p->colors || p->transparent || p->type==0 || p->type==4 ||
                !n || n%3 || n>768 || (p->type==3 && n/3>(1u<<p->depth))) return false;
            p->colors=n/3;
            for (unsigned k=0;k<p->colors;k++,s+=3)
                p->palette[k]=0xff000000u|(s[0]<<16)|(s[1]<<8)|s[2];
        } else if (!memcmp(tag,"tRNS",4)) {
            if (idat || p->transparent) return false;
            p->transparent=true;
            if (p->type==3 && n && n<=p->colors) {
                for (unsigned k=0;k<n;k++) p->palette[k]=(p->palette[k]&0xffffff)|((u32)s[k]<<24);
            } else if (p->type==0 && n==2) p->tr=p->tg=p->tb=read16(s);
            else if (p->type==2 && n==6) {
                p->tr=read16(s); p->tg=read16(s+2); p->tb=read16(s+4);
            } else return false;
        } else {
            if (!(tag[0]&32)) return false;
            if (idat) endData=true;
        }
    }
    return false;
}

static int absval(int a) { return a<0?-a:a; }
static unsigned paeth(int left,int above,int corner) {
    int a=absval(above-corner), b=absval(left-corner), c=absval(left+above-2*corner);
    return a<=b && a<=c?left:b<=c?above:corner;
}
static bool unfilter(u8 *row,const u8 *prev,size_t bytes,unsigned step) {
    int filter=row[-1];
    if (filter>4) return false;
    if (!filter) return true;
    for (size_t i=0;i<bytes;i++) {
        unsigned a=i>=step?row[i-step]:0, b=prev?prev[i]:0;
        unsigned c=prev && i>=step?prev[i-step]:0;
        row[i]+=filter==1?a:filter==2?b:filter==3?(a+b)/2:paeth(a,b,c);
    }
    return true;
}
static unsigned sample(const u8 *s,unsigned d) { return d==16?read16(s):*s; }
static unsigned to_byte(unsigned v,unsigned max) { return (v*255+max/2)/max; }
static u32 pixel(unsigned r,unsigned g,unsigned b,unsigned a) {
    return (a<<24)|(((r*a+127)/255)<<16)|(((g*a+127)/255)<<8)|((b*a+127)/255);
}
static bool expand(const struct png *p,const u8 *row,u32 *dst,unsigned count,unsigned stride) {
    unsigned d=p->depth, max=(1u<<d)-1, step=d/8;
    for (unsigned i=0;i<count;i++) {
        const u8 *s=row+i*p->bits/8;
        unsigned r=d<8?(*s>>(8-d-(i*d%8)))&max:sample(s,d);
        if (p->type==3) {
            if (r>=p->colors) return false;
            u32 v=p->palette[r];
            dst[i*stride]=pixel((v>>16)&255,(v>>8)&255,v&255,v>>24);
        } else {
            bool rgb=(p->type&2)!=0;
            unsigned g=rgb?sample(s+step,d):r, b=rgb?sample(s+2*step,d):r;
            unsigned a=(p->type&4)?sample(s+(rgb?3:1)*step,d):max;
            if (p->transparent && r==p->tr && g==p->tg && b==p->tb) a=0;
            dst[i*stride]=pixel(to_byte(r,max),to_byte(g,max),to_byte(b,max),to_byte(a,max));
        }
    }
    return true;
}
struct pass { unsigned x,y,dx,dy; };
static const struct pass passes[]={
    {0,0,8,8},{4,0,8,8},{0,4,4,8},{2,0,4,4},{0,2,2,4},{1,0,2,2},{0,1,1,2},{0,0,1,1}
};
// The same loop computes the exact output budget before inflation and
// traverses it afterward. Empty Adam7 passes have no filter bytes.
static size_t scan(const struct png *p,u8 *data,u32 *dst) {
    size_t size=0;
    for (unsigned i=p->interlace?0:7;i<(p->interlace?7:8);i++) {
        struct pass t=passes[i];
        if (t.x>=p->width || t.y>=p->height) continue;
        unsigned w=(p->width-t.x+t.dx-1)/t.dx, h=(p->height-t.y+t.dy-1)/t.dy;
        size_t row=(w*p->bits+7)/8;
        if (!data) { size+=(row+1)*h; continue; }
        u8 *prev=NULL;
        for (unsigned j=0;j<h;j++) {
            u8 *line=data+size+1;
            if (!unfilter(line,prev,row,(p->bits+7)/8) ||
                !expand(p,line,dst+(t.y+j*t.dy)*p->width+t.x,w,t.dx)) return 0;
            size+=row+1;
            prev=line;
        }
    }
    return size;
}
CGImageRef bx_png_decode(const u8 *data,size_t size) {
    if (!data || size<57 || size>MAX_INPUT || memcmp(data,signature,8)) return NULL;
    struct library z;
    if (!open_z(&z)) return NULL;
    struct png p={.data=malloc(size)};
    CGImageRef image=NULL;
    if (p.data && chunks(&z,&p,data,size)) {
        size_t required=scan(&p,NULL,NULL), bytes=required;
        u8 *raw=malloc(required);
        if (raw && !z.unpack(raw,&bytes,p.data,p.used) && bytes==required) {
            u32 *pixels=malloc((size_t)p.width*p.height*4);
            if (pixels && scan(&p,raw,pixels)==required)
                image=bx_image_create(p.width,p.height,pixels);
            if (!image) free(pixels);
        }
        free(raw);
    }
    free(p.data);
    dlclose(z.handle);
    return image;
}

static void chunk(struct library *z,u8 *p,const char *tag,unsigned n) {
    write32(p,n);
    memcpy(p+4,tag,4);
    write32(p+8+n,(u32)z->crc(0,p+4,n+4));
}
static u8 straight(unsigned premultiplied,unsigned a) {
    if (!a) return 0;
    return premultiplied>=a?255:(premultiplied*255+a/2)/a;
}
uint8_t *bx_png_encode(CGImageRef image,size_t *size) {
    size_t w=CGImageGetWidth(image), h=CGImageGetHeight(image);
    if (!w || !h || w*h>MAX_PIXELS || !size) return NULL;
    struct library z;
    if (!open_z(&z)) return NULL;
    size_t row=4*w+1, count=row*h, cap=z.bound(count);
    const u32 *pixels=bx_image_pixels(image);
    u8 *raw=malloc(count), *output=cap<=MAX_INPUT+(1<<20)?malloc(cap+57):NULL;
    if (raw && output) {
        for (size_t y=0;y<h;y++) {
            u8 *p=raw+y*row;
            *p++=1; // Sub filter, computed on unassociated RGBA bytes
            u8 prev[4]={0};
            for (size_t x=0;x<w;x++) {
                u32 v=*pixels++, a=v>>24;
                u8 components[]={straight((v>>16)&255,a),straight((v>>8)&255,a),straight(v&255,a),a};
                for (int c=0;c<4;c++) { *p++=components[c]-prev[c]; prev[c]=components[c]; }
            }
        }
        if (z.pack(output+41,&cap,raw,count,3) || cap+57>MAX_INPUT) {
            free(output);
            output=NULL;
        } else {
            memcpy(output,signature,8);
            write32(output+16,w); write32(output+20,h);
            memcpy(output+24,(const u8[]){8,6,0,0,0},5);
            chunk(&z,output+8,"IHDR",13);
            chunk(&z,output+33,"IDAT",cap);
            chunk(&z,output+45+cap,"IEND",0);
            *size=57+cap;
        }
    } else { free(output); output=NULL; }
    free(raw);
    dlclose(z.handle);
    return output;
}

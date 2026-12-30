// Probe the fixed two-pass shaping ABI and check bounds on both calls.
typedef unsigned long size_t;
typedef unsigned char byte;
typedef struct { int x, y, w, h, advance; } Metrics;
extern int __bx_text_mask(const void *,size_t,unsigned,unsigned,Metrics *,void *,size_t);
static byte bitmap[65538];
int main(void) {
    const char line[]="中文 Café e\xcc\x81";
    Metrics m={0};
    if (__bx_text_mask(line,sizeof line-1,21*64,0,(void *)1,0,0)) return 1;
    if (__bx_text_mask(line,4097,21*64,0,&m,0,0)) return 2;
    if (__bx_text_mask(line,sizeof line-1,513*64,0,&m,0,0)) return 3;
    if (__bx_text_mask("\xff",1,21*64,0,&m,0,0)) return 4;
    if (__bx_text_mask("a\0b",3,21*64,0,&m,0,0)) return 5;
    if (!__bx_text_mask(line,sizeof line-1,21*64,0,&m,0,0)) return 77;
    if (m.advance<30 || m.y>=0 || m.w<1 || m.h<1 || m.w*m.h>65536) return 6;
    int n=m.w*m.h;
    bitmap[0]=0x45;
    bitmap[n+1]=0x79;
    if (__bx_text_mask(line,sizeof line-1,21*64,0,&m,bitmap+1,n-1)) return 7;
    for (int i=1;i<=n;i++) if (bitmap[i]) return 8;
    if (__bx_text_mask(line,sizeof line-1,21*64,0,&m,(void *)1,n)) return 9;
    if (!__bx_text_mask(line,sizeof line-1,21*64,0,&m,bitmap+1,n)) return 10;
    if (bitmap[0]!=0x45 || bitmap[n+1]!=0x79) return 11;
    int ink=0;
    for (int i=1;i<=n;i++) if (bitmap[i]) ++ink;
    return ink<30 || ink>=n;
}

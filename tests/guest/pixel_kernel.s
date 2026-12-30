// A deterministic 1024-pixel BGRA scanline kernel. Separate load, clamp,
// pairwise average, absolute difference and interleave, repeated in a loop.
.text
.globl _main
_main:
    movi v4.16b, #7
    movi v5.16b, #64
    mov x9, #2048
Lnext:
    adrp x10, Lsource@PAGE
    add x10, x10, Lsource@PAGEOFF
    adrp x11, Loutput@PAGE
    add x11, x11, Loutput@PAGEOFF
    mov x12, #64
Lpixel:
    ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x10], #64
    urhadd v1.16b, v1.16b, v2.16b
    uabd v2.16b, v2.16b, v0.16b
    uqadd v0.16b, v0.16b, v4.16b
    umax v3.16b, v3.16b, v5.16b
    st4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x11], #64
    subs x12, x12, #1
    b.ne Lpixel
    subs x9, x9, #1
    b.ne Lnext
    mov x0, #1
    sub x1, x11, #4096
    mov x2, #4096
    mov x16, #4
    svc #0x80
    mov x0, #0
    ret
.data
.p2align 4
Lsource:
.rept 16
    .set idx, 0
    .rept 256
        .byte (idx * 137 + 23) & 255
        .set idx, idx + 1
    .endr
.endr
Loutput:
    .space 4096

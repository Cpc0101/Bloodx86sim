.text
.globl _main
_main:
    // Anonymous Darwin mappings are 16 KiB even on a 4 KiB Linux host.
    mov x0, #0
    mov x1, #8
    mov x2, #3
    mov x3, #0x1002
    mov x4, #-1
    mov x5, #0
    mov x16, #197
    svc #0x80
    b.cs Lfail
    mov x19, x0
    mov x8, #42
    str x8, [x19]
    mov x1, #8
    mov x2, #1
    mov x16, #74
    svc #0x80
    b.cs Lfail
    ldr x9, [x19]
    cmp x8, x9
    b.ne Lfail
    mov x0, x19
    mov x16, #73
    svc #0x80
    b.cs Lfail

    // A syscall referring to the unmapped page reports Darwin EFAULT.
    mov x0, #1
    mov x1, x19
    mov x2, #8
    mov x16, #4
    svc #0x80
    b.cc Lfail
    cmp x0, #14
    b.ne Lfail
    mov x0, #0
    mov x1, #8
    mov x2, #3
    mov x3, #0x1002
    mov x16, #197
    svc #0x80
    b.cs Lfail
    cmp x0, x19
    b.ne Lfail
    ldr x9, [x0]
    cbnz x9, Lfail
    mov x0, #0
    ret
Lfail:
    mov x0, #42
    ret

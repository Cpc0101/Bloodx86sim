// Preserve AAPCS64 argument registers, including x8 for indirect results.
// A tail call leaves the caller's stack arguments at their original address.
.text
.globl _objc_msgSend
.p2align 2
_objc_msgSend:
    cbz x0, Lnil
    mov x9, #0
    b Lsave
.globl _objc_msgSendSuper
_objc_msgSendSuper:
    mov x9, #1
    b Lsave
.globl _objc_msgSendSuper2
_objc_msgSendSuper2:
    mov x9, #2
Lsave:
    .cfi_startproc
    sub sp, sp, #208
    .cfi_def_cfa_offset 208
    stp x0, x1, [sp]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp x8, x30, [sp, #64]
    .cfi_offset x30, -136
    stp q0, q1, [sp, #80]
    stp q2, q3, [sp, #112]
    stp q4, q5, [sp, #144]
    stp q6, q7, [sp, #176]
    cbnz x9, Lsuper
    bl _bx_find_method
    b Lrestore
Lsuper:
    sub x2, x9, #1
    ldr x10, [x0]
    str x10, [sp]
    bl _bx_find_super
Lrestore:
    mov x16, x0
    ldp x0, x1, [sp]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp x8, x30, [sp, #64]
    ldp q0, q1, [sp, #80]
    ldp q2, q3, [sp, #112]
    ldp q4, q5, [sp, #144]
    ldp q6, q7, [sp, #176]
    add sp, sp, #208
    .cfi_def_cfa_offset 0
    .cfi_restore x30
    br x16
Lnil:
    mov x1, #0
    movi v0.2d, #0
    movi v1.2d, #0
    movi v2.2d, #0
    movi v3.2d, #0
    ret
    .cfi_endproc

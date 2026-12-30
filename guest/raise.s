// Snapshot the thrower's non-volatile registers. A failed search returns
// normally. A successful search transfers to an ARM64 landing pad.
.text
.globl __Unwind_RaiseException
.p2align 2
__Unwind_RaiseException:
    sub sp, sp, #224
    stp x19, x20, [sp]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    add x9, sp, #224
    str x9, [sp, #96]
    stp d8, d9, [sp, #104]
    stp d10, d11, [sp, #120]
    stp d12, d13, [sp, #136]
    stp d14, d15, [sp, #152]
    str x30, [sp, #168]
    mov x1, sp
    bl _bx_raise
    ldr x30, [sp, #88]
    add sp, sp, #224
    ret

.private_extern _bx_install
.globl _bx_install
.p2align 2
_bx_install:
    mov x9, x0
    ldp x19, x20, [x9]
    ldp x21, x22, [x9, #16]
    ldp x23, x24, [x9, #32]
    ldp x25, x26, [x9, #48]
    ldp x27, x28, [x9, #64]
    ldp x29, x30, [x9, #80]
    ldr x10, [x9, #96]
    ldp d8, d9, [x9, #104]
    ldp d10, d11, [x9, #120]
    ldp d12, d13, [x9, #136]
    ldp d14, d15, [x9, #152]
    ldr x16, [x9, #168]
    ldp x0, x1, [x9, #176]
    mov sp, x10
    br x16

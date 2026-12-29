// Freestanding AArch64/Linux oracle. Input and output are 2840-byte records
// (data page prefix + register file). X28 is reserved for dispatch and never
// appears in a test operand. No runtime code patching or executable data.
.data
.balign 4096
memory:
    .zero 2048
registers:
    .zero 792

.text
.global _start
_start:
    mov x0, #0
    adrp x1, memory
    mov x2, #2840
    mov x8, #63
    svc #0
    cbz x0, finish
    cmp x0, #2840
    b.ne error
    clrex
    adrp x28, registers
    add x28, x28, :lo12:registers
    ldr x27, [x28, #248]
    mov sp, x27
    ldr x27, [x28, #256]
    msr nzcv, x27
    ldr w27, [x28, #784]
    msr fpcr, x27
    ldr w27, [x28, #788]
    msr fpsr, x27
    .macro transfer instruction
        \instruction x0, x1, [x28, #0]
        \instruction x2, x3, [x28, #16]
        \instruction x4, x5, [x28, #32]
        \instruction x6, x7, [x28, #48]
        \instruction x8, x9, [x28, #64]
        \instruction x10, x11, [x28, #80]
        \instruction x12, x13, [x28, #96]
        \instruction x14, x15, [x28, #112]
        \instruction x16, x17, [x28, #128]
        \instruction x18, x19, [x28, #144]
        \instruction x20, x21, [x28, #160]
        \instruction x22, x23, [x28, #176]
        \instruction x24, x25, [x28, #192]
        \instruction x26, x27, [x28, #208]
        \instruction x29, x30, [x28, #232]
        \instruction q0, q1, [x28, #272]
        \instruction q2, q3, [x28, #304]
        \instruction q4, q5, [x28, #336]
        \instruction q6, q7, [x28, #368]
        \instruction q8, q9, [x28, #400]
        \instruction q10, q11, [x28, #432]
        \instruction q12, q13, [x28, #464]
        \instruction q14, q15, [x28, #496]
        \instruction q16, q17, [x28, #528]
        \instruction q18, q19, [x28, #560]
        \instruction q20, q21, [x28, #592]
        \instruction q22, q23, [x28, #624]
        \instruction q24, q25, [x28, #656]
        \instruction q26, q27, [x28, #688]
        \instruction q28, q29, [x28, #720]
        \instruction q30, q31, [x28, #752]
    .endm
    transfer ldp
    ldr x28, [x28, #264]
    br x28
// Branch landing pads record the actual direction with X28 only. The
// fall-through pad leaves the original PC in place. These instructions do
// not modify NZCV, LR or any guest operand register.
backward:
    adrp x28, registers
    add x28, x28, :lo12:registers
    str xzr, [x28, #264]
    b collect
forward:
    adrp x28, registers
    add x28, x28, :lo12:registers
    str x28, [x28, #264]
collect:
    adrp x28, registers
    add x28, x28, :lo12:registers
    transfer stp
    mov x27, sp
    str x27, [x28, #248]
    mrs x27, nzcv
    str x27, [x28, #256]
    mrs x27, fpcr
    str w27, [x28, #784]
    mrs x27, fpsr
    str w27, [x28, #788]
    mov x0, #1
    adrp x1, memory
    mov x2, #2840
    mov x8, #64
    svc #0
    cmp x0, #2840
    b.ne error
    b _start
error:
    mov x0, #1
finish:
    mov x8, #93
    svc #0

// Linked at the guest PC used by the comparison driver.
.section .cases,"ax"

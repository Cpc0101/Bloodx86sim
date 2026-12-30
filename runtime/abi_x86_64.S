/* ELF-only SysV bridge for trusted native callers. None of these entries
 * are exported in a Mach-O guest symbol table. */
.text
.p2align 4
.globl a64_ncall
.type a64_ncall,@function
a64_ncall:
    .cfi_startproc
    pushq %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_offset %rbx,-16
    movq %rcx, %rbx
    movq %rdi, %r11
    movq %rsi, %r10
    /* Six register words followed by ten stack words. */
    subq $80, %rsp
    .cfi_adjust_cfa_offset 80
    movq %rsp, %rdi
    addq $48, %rsi
    movl $10, %ecx
    rep movsq
    movq 0(%rdx), %xmm0
    movq 8(%rdx), %xmm1
    movq 16(%rdx), %xmm2
    movq 24(%rdx), %xmm3
    movq 32(%rdx), %xmm4
    movq 40(%rdx), %xmm5
    movq 48(%rdx), %xmm6
    movq 56(%rdx), %xmm7
    movq  0(%r10), %rdi
    movq  8(%r10), %rsi
    movq 16(%r10), %rdx
    movq 24(%r10), %rcx
    movq 32(%r10), %r8
    movq 40(%r10), %r9
    movl $8, %eax
    call *%r11
    movq %rax, 0(%rbx)
    movq %rdx, 8(%rbx)
    movq %xmm0, 16(%rbx)
    movq %xmm1, 24(%rbx)
    addq $80, %rsp
    .cfi_adjust_cfa_offset -80
    popq %rbx
    .cfi_restore %rbx
    .cfi_adjust_cfa_offset -8
    ret
    .cfi_endproc
.size a64_ncall, .-a64_ncall

.p2align 4
.globl a64_call_on_stack
.type a64_call_on_stack,@function
a64_call_on_stack:
    .cfi_startproc
    pushq %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_offset %rbp,-16
    movq %rsp, %rbp
    .cfi_def_cfa_register %rbp
    movq %rdx, %rsp
    andq $-16, %rsp
    movq %rdi, %rax
    movq %rsi, %rdi
    call *%rax
    leave
    .cfi_restore %rbp
    .cfi_def_cfa %rsp,8
    ret
    .cfi_endproc
.size a64_call_on_stack, .-a64_call_on_stack

/* Native trampoline input: r10 carries an ARM64 PC. Save the first eight
 * integer words and FP lanes in two arrays for the checked C entry. */
.p2align 4
.globl a64_tramp_entry
.type a64_tramp_entry,@function
a64_tramp_entry:
    .cfi_startproc
    subq $168, %rsp
    .cfi_adjust_cfa_offset 168
    movq %rdi,  0(%rsp)
    movq %rsi,  8(%rsp)
    movq %rdx, 16(%rsp)
    movq %rcx, 24(%rsp)
    movq %r8,  32(%rsp)
    movq %r9,  40(%rsp)
    movdqu 176(%rsp), %xmm8
    movdqu %xmm8, 48(%rsp)
    movq %xmm0,  64(%rsp)
    movq %xmm1,  72(%rsp)
    movq %xmm2,  80(%rsp)
    movq %xmm3,  88(%rsp)
    movq %xmm4,  96(%rsp)
    movq %xmm5, 104(%rsp)
    movq %xmm6, 112(%rsp)
    movq %xmm7, 120(%rsp)
    movq %r10, %rdi
    movq %rsp, %rsi
    leaq 64(%rsp), %rdx
    leaq 128(%rsp), %rcx
    call bloodx86_guest_invoke@PLT
    movq 128(%rsp), %rax
    movq 136(%rsp), %rdx
    movq 144(%rsp), %xmm0
    movq 152(%rsp), %xmm1
    addq $168, %rsp
    .cfi_adjust_cfa_offset -168
    ret
    .cfi_endproc
.size a64_tramp_entry, .-a64_tramp_entry
.section .note.GNU-stack,"",@progbits

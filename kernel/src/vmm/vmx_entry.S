/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
    .section .text, "ax", @progbits

    .global vmx_enter_asm
    .type vmx_enter_asm, @function
/*
 * void vmx_enter_asm(u64* regs, u64 first)
 *   %rdi = pointer to VcpuRegs (rax, rbx, rcx, rdx, rsi, rdi, rbp, r8-r15)
 *   %rsi = 1 for VMLAUNCH, 0 for VMRESUME
 */
vmx_enter_asm:
    pushq %rbp
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbx

    /* Save guest-reg pointer and launch flag.  The 7 pushes above align RSP
     * to 16 bytes on entry minus 56 bytes, which is 8 mod 16; the two pushes
     * below restore 16-byte alignment before writing HOST_RSP. */
    pushq %rdi
    pushq %rsi

    movq %rsp, %rax
    movq $0x6c14, %rcx        /* VMCS_HOST_RSP */
    vmwrite %rax, %rcx
    leaq 1f(%rip), %rax
    movq $0x6c16, %rcx        /* VMCS_HOST_RIP */
    vmwrite %rax, %rcx

    movq 8(%rsp), %r15        /* regs */
    movq 0(%r15), %rax
    movq 8(%r15), %rbx
    movq 16(%r15), %rcx
    movq 24(%r15), %rdx
    movq 32(%r15), %rsi
    movq 40(%r15), %rdi
    movq 48(%r15), %rbp
    movq 56(%r15), %r8
    movq 64(%r15), %r9
    movq 72(%r15), %r10
    movq 80(%r15), %r11
    movq 88(%r15), %r12
    movq 96(%r15), %r13
    movq 104(%r15), %r14
    movq 112(%r15), %r15

    cmpq $0, 0(%rsp)          /* first? */
    jz 2f
    vmlaunch
    jmp 1f
2:
    vmresume
1:
    /* Save guest R15, then load regs pointer from our saved slot. */
    pushq %r15
    movq 16(%rsp), %r15       /* regs (8 bytes for pushed r15 + 8 for first) */
    movq %rax, 0(%r15)
    movq %rbx, 8(%r15)
    movq %rcx, 16(%r15)
    movq %rdx, 24(%r15)
    movq %rsi, 32(%r15)
    movq %rdi, 40(%r15)
    movq %rbp, 48(%r15)
    movq %r8, 56(%r15)
    movq %r9, 64(%r15)
    movq %r10, 72(%r15)
    movq %r11, 80(%r15)
    movq %r12, 88(%r15)
    movq %r13, 96(%r15)
    movq %r14, 104(%r15)
    popq %rax                 /* guest R15 */
    movq %rax, 112(%r15)

    addq $16, %rsp            /* drop saved first/regs */
    popq %rbx
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    popq %rbp
    ret

    .size vmx_enter_asm, . - vmx_enter_asm

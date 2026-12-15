/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
    .section .text, "ax", @progbits

    .global _start
    .type _start, @function
/*
 * Native WKernelU4X process entry.
 *
 * The kernel enters ring 3 with %rsp pointing at the System V initial stack:
 *   argc, argv[], envp[], auxv...
 * We keep that pointer, pass argc/argv to main(), clear .bss, align the stack
 * for the SysV call, and turn main()'s return value into SYS_EXIT.
 */
_start:
    movq %rsp, %r12
    movq (%r12), %rdi          /* argc */
    leaq 8(%r12), %rsi         /* argv */

    /* The kernel zeroes fresh pages, but explicit clearing keeps .bss correct
     * for any future loader that reuses pages.  The symbols are weak: our own
     * linker.ld defines them strongly, while guest TCC (which has no -T
     * support) resolves them to zero and simply skips this loop. */
    .weak __wblibc_bss_start
    .weak __wblibc_bss_end
    leaq __wblibc_bss_start(%rip), %r8
    leaq __wblibc_bss_end(%rip), %r9
.Lwblibc_clear_bss:
    cmpq %r9, %r8
    jae .Lwblibc_bss_ready
    movb $0, (%r8)
    incq %r8
    jmp .Lwblibc_clear_bss
.Lwblibc_bss_ready:

    andq $-16, %rsp
    call main
    movl %eax, %edi
    call wb_exit

    /* wb_exit is noreturn; keep a trap-free stall if it ever returns. */
.Lwblibc_halt:
    pause
    jmp .Lwblibc_halt

    .size _start, . - _start

    .extern main
    .extern wb_exit

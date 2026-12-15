/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* crt1.o for the minimal guest libc.  TCC adds this object before user code
 * when linking a static ELF; `tcc -run` does not use it (runmain.o supplies
 * its own exit/atexit). */
    .section .text
    .globl _start
    .type _start, @function
_start:
    xorl    %ebp, %ebp
    movq    %rsp, %rdi                  /* argc */
    leaq    8(%rsp), %rsi               /* argv */
    leaq    8(%rsp,%rdi,8), %rdx        /* envp = argv + (argc + 1) slots */
    movq    %rdx, environ(%rip)
    andq    $-16, %rsp
    call    main
    movl    %eax, %edi
    call    exit
    ud2
    .size _start, .-_start

    .globl exit
    .type exit, @function
exit:
    movl    %edi, %eax
    jmp     _exit
    .size exit, .-exit

    .globl atexit
    .type atexit, @function
atexit:
    xorl    %eax, %eax
    ret
    .size atexit, .-atexit

    .data
    .globl environ
environ:
    .quad 0

    .section .note.GNU-stack,"",@progbits

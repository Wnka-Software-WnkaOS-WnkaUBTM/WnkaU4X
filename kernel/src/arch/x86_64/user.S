/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
    .section .text, "ax", @progbits

    .global user_enter
    .type user_enter, @function
/*
 * u64 user_enter(u64 entry, u64 stack_top, u64* saved_rsp)
 *
 * %rdi = entry point (RIP)
 * %rsi = stack top (RSP)
 * %rdx = pointer to store kernel RSP (*saved_rsp)
 */
user_enter:
    /* Save callee-saved registers on the kernel stack. */
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    /* Save the current kernel RSP into *saved_rsp (%rdx). */
    movq %rsp, (%rdx)

    /* Set up user stack frame for iretq:
     *   SS
     *   RSP
     *   RFLAGS
     *   CS
     *   RIP
     */
    pushq $0x1B          # SS: User Data Selector (GDT index 3 | RPL 3)
    pushq %rsi           # RSP: User stack top
    pushq $0x202         # RFLAGS: Interrupts enabled (IF=1)
    pushq $0x23          # CS: User Code Selector (GDT index 4 | RPL 3)
    pushq %rdi           # RIP: User entry point

    /* glibc uses %fs for TLS; the kernel leaves FS as a ring-0 selector,
     * which would make any user access raise #GP(0).  Switch FS to a ring-3
     * data selector; arch_prctl(ARCH_SET_FS) sets the base later.  GS stays
     * a ring-0 selector and keeps the kernel's per-CPU base: Linux x86-64
     * does not use GS for TLS, and reloading it here would reset that base
     * and break %gs-relative scheduler state on the next syscall. */
    movl $0x1B, %eax
    movw %ax, %fs

    /* SysV amd64: %rdx is rtld_fini.  It must be zero for a static binary;
     * the kernel used it as the out-parameter for the saved RSP, so glibc
     * would otherwise register a kernel address as an atexit callback. */
    xorl %edx, %edx

    /* Enter user mode. */
    iretq

    .global user_unwind
    .type user_unwind, @function
/*
 * void user_unwind(void)
 *
 * Called from isr_common after the interrupt has been fully handled (EOI
 * included).  Restores the kernel context saved by user_enter and returns
 * into user::exec() as if user_enter had returned the exit status in %rax.
 * Per-CPU fields (see smp/smp.h):
 *   +72 user_saved_kernel_rsp - kernel RSP stored by user_enter
 *   +80 user_exit_status      - program exit status
 */
user_unwind:
    movq %gs:72, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    movq %gs:80, %rax
    retq

    .global syscall_entry
    .type syscall_entry, @function
/*
 * LSSFWO entry point for the `syscall` instruction.  The CPU does not
 * switch stacks, so save the user RSP, move to the ring-0 stack, build a
 * syscall::LinuxFrame matching the C++ struct, dispatch, then sysretq.
 */
syscall_entry:
    movq %rsp, %gs:104                  /* PerCpu.linux_user_rsp */
    movq %gs:96, %rsp                    /* PerCpu.syscall_stack_top */

    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbp
    pushq %rbx
    pushq %gs:104
    pushq %r11
    pushq %rcx
    pushq %rax
    pushq %r9
    pushq %r8
    pushq %r10
    pushq %rdx
    pushq %rsi
    pushq %rdi

    movq %rsp, %rdi
    callq linux_syscall_dispatch
    movq %rax, 48(%rsp)         # frame->rax = return value

    /* execve() replaced the address space: sysretq would return into the old
     * image.  Build an iretq frame and enter the new one at ring 3. */
    xorl %eax, %eax
    lock xchgq %rax, %gs:112             /* PerCpu.exec_pending */
    testq %rax, %rax
    jne .Lsyscall_exec

    /* Exactly one path may consume the exit request.  An IRQ can arrive
     * after the syscall set user_exit_pending but before this check, and
     * isr_common is also allowed to unwind, so claim it atomically. */
    xorl %eax, %eax
    lock xchgq %rax, %gs:88              /* PerCpu.user_exit_pending */
    testq %rax, %rax
    jne .Lsyscall_unwind

    popq %rdi
    popq %rsi
    popq %rdx
    popq %r10
    popq %r8
    popq %r9
    popq %rax
    popq %rcx
    popq %r11
    movq (%rsp), %r10           # user RSP belongs to this frame, not a global
    addq $8, %rsp
    popq %rbx
    popq %rbp
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    movq %r10, %rsp
    sysretq

.Lsyscall_unwind:
    movq %gs:72, %rsp
    jmp user_unwind

.Lsyscall_exec:
    /* A fresh image sees the Linux process-entry register state.  glibc's
     * _start forwards %rdx to __libc_start_main as rtld_fini and registers it
     * with __cxa_atexit; leaving a dispatcher value here installs a bogus exit
     * callback (the sysretq path has no such problem because exec never uses
     * it).  Zero the argument registers before building the iretq frame. */
    xorl %edx, %edx
    xorl %esi, %esi
    xorl %edi, %edi
    xorl %ecx, %ecx
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    xorl %ebx, %ebx
    xorl %ebp, %ebp
    xorl %r12d, %r12d
    xorl %r13d, %r13d
    xorl %r14d, %r14d
    xorl %r15d, %r15d
    pushq $0x1B                 # SS
    movq %gs:128, %rax                   /* PerCpu.exec_stack */
    pushq %rax                  # RSP
    pushq $0x202                # RFLAGS
    pushq $0x23                 # CS
    movq %gs:120, %rax                   /* PerCpu.exec_entry */
    pushq %rax                  # RIP
    iretq

/*
 * A forked child is scheduled through task_switch_context(), which returns
 * into this stub with the child's kernel RSP.  Restore the copied syscall
 * frame and join the normal epilogue with rax = 0 (the fork return value).
 */
    .global fork_child_resume
    .type fork_child_resume, @function
fork_child_resume:
    movq %gs:136, %rsp                    /* PerCpu.fork_child_frame */
    movq $0, 48(%rsp)
    jmp .Lsyscall_epilogue

    .global syscall_epilogue
    .type syscall_epilogue, @function
syscall_epilogue:
.Lsyscall_epilogue:
    /* Exactly one path may consume the exit request. */
    xorl %eax, %eax
    lock xchgq %rax, %gs:88              /* PerCpu.user_exit_pending */
    testq %rax, %rax
    jne .Lsyscall_unwind

    popq %rdi
    popq %rsi
    popq %rdx
    popq %r10
    popq %r8
    popq %r9
    popq %rax
    popq %rcx
    popq %r11
    movq (%rsp), %r10           # user RSP belongs to this frame, not a global
    addq $8, %rsp
    popq %rbx
    popq %rbp
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    movq %r10, %rsp
    sysretq

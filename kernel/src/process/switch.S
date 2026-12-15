/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
.section .text, "ax", @progbits

/* Per-CPU scheduler state lives in smp::PerCpu reached through %gs.  See
 * kernel/include/smp/smp.h for the offsets. */

.global task_switch_context
.type task_switch_context, @function
/*
 * void task_switch_context(CpuContext* old_ctx, CpuContext* new_ctx)
 * %rdi = old_ctx
 * %rsi = new_ctx
 */
task_switch_context:
    /* Preserve XMM state before switching stacks.  The FXSAVE area lives at
     * offset 64 in CpuContext and is 16-byte aligned. */
    fxsave 64(%rdi)

    /* Save FS base: glibc keeps errno/TLS there and it is per process. */
    movl $0xC0000100, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rax, %rdx
    movq %rdx, 56(%rdi)

    /* Save current callee-saved registers into old_ctx */
    movq %rsp, 0(%rdi)
    movq %r15, 8(%rdi)
    movq %r14, 16(%rdi)
    movq %r13, 24(%rdi)
    movq %r12, 32(%rdi)
    movq %rbx, 40(%rdi)
    movq %rbp, 48(%rdi)

    /* Restore callee-saved registers from new_ctx */
    movq 0(%rsi), %rsp
    movq 8(%rsi), %r15
    movq 16(%rsi), %r14
    movq 24(%rsi), %r13
    movq 32(%rsi), %r12
    movq 40(%rsi), %rbx
    movq 48(%rsi), %rbp

    /* Per-process user page tables.  Kernel higher-half mappings are shared,
     * so switching CR3 here is safe for kernel code and stacks. */
    movq %gs:56, %rax                    /* PerCpu.next_cr3 */
    movq %rax, %cr3

    movq 56(%rsi), %rax
    movl $0xC0000100, %ecx
    movq %rax, %rdx
    shrq $32, %rdx
    wrmsr
    fxrstor 64(%rsi)

    /* The outgoing task's context is now fully saved.  Publish it as runnable
     * before the incoming task starts: this runs on the incoming stack, so the
     * old stack is untouched and another CPU can safely resume it. */
    call task_publish_switch_prev

    retq

    .global task_kickoff
    .type task_kickoff, @function
/*
 * void task_kickoff(void)
 *
 * Entered via `ret` from task_switch_context when a freshly created task
 * runs for the first time.  Stack on entry:
 *   (%rsp)  -> entry function  <- popped into %rax
 *   8(%rsp) -> entry argument  <- popped into %rdi
 */
task_kickoff:
    popq %rax
    popq %rdi
    /* A fresh kernel task is entered by a `ret` from the switch path, where
     * IF may still be clear from interrupt entry.  Kernel tasks that sleep or
     * use hlt need timer interrupts, so start them with IF set; a task that
     * really wants interrupts masked can clear them itself. */
    sti
    call *%rax
    xorl %edi, %edi
    call task_exit_stub


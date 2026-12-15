/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
    .section .text, "ax", @progbits

.macro ISR_NOERR num
    .global isr_\num
    .type isr_\num, @function
isr_\num:
    pushq $0
    pushq $\num
    jmp isr_common
.endm

.macro ISR_ERR num
    .global isr_\num
    .type isr_\num, @function
isr_\num:
    pushq $\num
    jmp isr_common
.endm

    ISR_NOERR 0
    ISR_NOERR 1
    ISR_NOERR 2
    ISR_NOERR 3
    ISR_NOERR 4
    ISR_NOERR 5
    ISR_NOERR 6
    ISR_NOERR 7
    ISR_ERR   8
    ISR_NOERR 9
    ISR_ERR   10
    ISR_ERR   11
    ISR_ERR   12
    ISR_ERR   13
    ISR_ERR   14
    ISR_NOERR 15
    ISR_NOERR 16
    ISR_ERR   17
    ISR_NOERR 18
    ISR_NOERR 19
    ISR_NOERR 20
    ISR_ERR   21
    ISR_NOERR 22
    ISR_NOERR 23
    ISR_NOERR 24
    ISR_NOERR 25
    ISR_NOERR 26
    ISR_NOERR 27
    ISR_NOERR 28
    ISR_ERR   29
    ISR_ERR   30
    ISR_NOERR 31

    ISR_NOERR 32
    ISR_NOERR 33
    ISR_NOERR 34
    ISR_NOERR 35
    ISR_NOERR 36
    ISR_NOERR 37
    ISR_NOERR 38
    ISR_NOERR 39
    ISR_NOERR 40
    ISR_NOERR 41
    ISR_NOERR 42
    ISR_NOERR 43
    ISR_NOERR 44
    ISR_NOERR 45
    ISR_NOERR 46
    ISR_NOERR 47

    /* Vectors for explicit device-IRQ routing tests (IOAPIC -> LAPIC). */
    ISR_NOERR 64
    ISR_NOERR 65
    ISR_NOERR 66
    ISR_NOERR 67
    ISR_NOERR 68
    ISR_NOERR 69
    ISR_NOERR 70
    ISR_NOERR 71

    /* SMP resynchronisation IPI (BSP -> AP) and per-AP scheduler tick. */
    ISR_NOERR 80
    ISR_NOERR 81

    /* System call gate, reachable from ring 3. */
    ISR_NOERR 128

    /* Vectors reserved for PCI MSI. The dispatcher handles their EOI via
     * the LAPIC (never via the PIC). */
    ISR_NOERR 192
    ISR_NOERR 193
    ISR_NOERR 194
    ISR_NOERR 195
    ISR_NOERR 196
    ISR_NOERR 197
    ISR_NOERR 198
    ISR_NOERR 199
    ISR_NOERR 200
    ISR_NOERR 201
    ISR_NOERR 202
    ISR_NOERR 203
    ISR_NOERR 204
    ISR_NOERR 205
    ISR_NOERR 206
    ISR_NOERR 207
    ISR_NOERR 208
    ISR_NOERR 209
    ISR_NOERR 210
    ISR_NOERR 211
    ISR_NOERR 212
    ISR_NOERR 213
    ISR_NOERR 214
    ISR_NOERR 215
    ISR_NOERR 216
    ISR_NOERR 217
    ISR_NOERR 218
    ISR_NOERR 219
    ISR_NOERR 220
    ISR_NOERR 221
    ISR_NOERR 222
    ISR_NOERR 223
    ISR_NOERR 224
    ISR_NOERR 225
    ISR_NOERR 226
    ISR_NOERR 227
    ISR_NOERR 228
    ISR_NOERR 229
    ISR_NOERR 230
    ISR_NOERR 231
    ISR_NOERR 232
    ISR_NOERR 233
    ISR_NOERR 234
    ISR_NOERR 235
    ISR_NOERR 236
    ISR_NOERR 237
    ISR_NOERR 238
    ISR_NOERR 239
    ISR_NOERR 240
    ISR_NOERR 241
    ISR_NOERR 242
    ISR_NOERR 243
    ISR_NOERR 244
    ISR_NOERR 245
    ISR_NOERR 246
    ISR_NOERR 247
    ISR_NOERR 248
    ISR_NOERR 249
    ISR_NOERR 250
    ISR_NOERR 251
    ISR_NOERR 252
    ISR_NOERR 253
    ISR_NOERR 254
    ISR_NOERR 255

    .global isr_default
    .type isr_default, @function
isr_default:
    pushq $0
    pushq $255
    jmp isr_common

    .type isr_common, @function
isr_common:
    /* Push order is the reverse of struct InterruptFrame. */
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %r11
    pushq %r10
    pushq %r9
    pushq %r8
    pushq %rbp
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %rbx
    pushq %rax

    cld
    movq %rsp, %rdi
    movq %rsp, %rbx
    andq $-16, %rsp           /* align stack for the SysV call */
    call isr_dispatch
    movq %rbx, %rsp

    /* A staged preemptive switch runs after the interrupt is fully handled.
     * The switch saves the outgoing task's context and publishes it as
     * runnable, then resumes another task at its own switch site.  Check the
     * switch before the exit request: tick() refuses to stage a switch while
     * an unwind is pending, so the two paths are mutually exclusive, and a
     * task resumed here must not re-run the exit check against the incoming
     * task's freshly loaded per-CPU state. */
    movq %gs:32, %rax                    /* PerCpu.switch_pending */
    testq %rax, %rax
    jz 2f
    movq $0, %gs:32
    movq %gs:40, %rdi                    /* PerCpu.switch_from */
    movq %gs:48, %rsi                    /* PerCpu.switch_to */
    call task_switch_context
    jmp 4f
2:
    /* If a user program asked to terminate (Ctrl+C, exit syscall or fault),
     * unwind back into user::exec() here: the IRQ handler has already run,
     * so the EOI was sent and the interrupt frame is safe to abandon. */
    /* Claim the exit request atomically: syscall_entry can race with this
     * interrupt after the exit syscall set the flag.  Only the winner may
     * unwind, otherwise the kernel stack is unwound twice and register
     * state (notably %r12) is corrupted. */
    xorl %eax, %eax
    lock xchgq %rax, %gs:88              /* PerCpu.user_exit_pending */
    testq %rax, %rax
    jz 4f
    /* We resume the kernel via a plain ret (no iretq), so the interrupt
     * entry cleared IF.  Re-enable interrupts before returning to the
     * kernel, otherwise the shell would sleep in hlt forever. */
    sti
    jmp user_unwind
4:
    popq %rax
    popq %rbx
    popq %rcx
    popq %rdx
    popq %rsi
    popq %rdi
    popq %rbp
    popq %r8
    popq %r9
    popq %r10
    popq %r11
    popq %r12
    popq %r13
    popq %r14
    popq %r15

    addq $16, %rsp           /* discard vector and error code */
    iretq
    .size isr_common, . - isr_common

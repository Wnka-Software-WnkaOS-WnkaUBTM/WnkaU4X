/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/*
 * KmodD demonstration module, written for the GNU assembler.
 *
 * The flat WKMOD image is produced by tools/build-kmods.sh:
 *   as -> ELF object -> ld with modules/kmod.ld -> objcopy -O binary
 * The checksum field is filled by tools/patch-kmod-checksum.py.
 *
 * Nothing here is linked against the kernel.  The only external entry point
 * is the log callback supplied in Context+16, so no kernel symbols are needed.
 */

            .section .kmod_header,"a",@progbits
            .globl kmod_header_start
kmod_header_start:
            .byte 'W', 'K', 'M', 'O', 'D', 0, 0, 0
            .quad 0                         /* checksum, patched at build time */
            .long 1                         /* abi_version */
            .long 0                         /* flags (must be zero) */
            .long kmod_total_size           /* total_size */
            .long kmod_header_end - kmod_header_start
            .long kmod_text_start
            .long kmod_text_size
            .long kmod_rodata_start
            .long kmod_rodata_size
            .long kmod_data_start
            .long kmod_data_size
            .long kmod_init
            .long kmod_info
            .long kmod_cleanup
            .long kmod_name
            .long kmod_name_end - kmod_name
            .long 10                        /* sysdev::Type::Other */
            .short 0x1234                   /* no real device uses this pair */
            .short 0x5678
            .long 0                         /* reserved */
            .globl kmod_header_end
kmod_header_end:

            .section .text.kmod,"ax",@progbits
            .balign 16
            .globl kmod_init
            .type kmod_init,@function
kmod_init:
            pushq %rbx
            movq  %rdi, %rbx                /* Context* */
            incl  kmod_ticks(%rip)          /* prove the data page stays RW */
            leaq  kmod_msg_init(%rip), %rdi /* void (*)(const char*, u64) */
            movl  $(kmod_msg_init_end - kmod_msg_init), %esi
            call  *16(%rbx)
            xorl  %eax, %eax
            popq  %rbx
            ret
            .size kmod_init, .-kmod_init

            .balign 16
            .globl kmod_info
            .type kmod_info,@function
kmod_info:
            pushq %rbx
            pushq %r12
            pushq %r13
            movq  %rdi, %rbx                /* Context* */
            movq  %rsi, %r12                /* char* buffer */
            movq  %rdx, %r13                /* u64 capacity */
            leaq  kmod_msg_info(%rip), %rdi
            movl  $(kmod_msg_info_end - kmod_msg_info), %esi
            call  *16(%rbx)

            movl  $(kmod_msg_info_end - kmod_msg_info), %ecx
            cmpq  %rcx, %r13
            jb    .Linfo_small
            leaq  kmod_msg_info(%rip), %rsi
            movq  %r12, %rdi
            cld
            rep   movsb
            movq  %rcx, %rax
            jmp   .Linfo_done
.Linfo_small:
            xorl  %eax, %eax
.Linfo_done:
            popq  %r13
            popq  %r12
            popq  %rbx
            ret
            .size kmod_info, .-kmod_info

            .balign 16
            .globl kmod_cleanup
            .type kmod_cleanup,@function
kmod_cleanup:
            pushq %rbx
            movq  %rdi, %rbx
            leaq  kmod_msg_cleanup(%rip), %rdi
            movl  $(kmod_msg_cleanup_end - kmod_msg_cleanup), %esi
            call  *16(%rbx)
            popq  %rbx
            ret
            .size kmod_cleanup, .-kmod_cleanup

            .section .rodata.kmod,"a",@progbits
            .globl kmod_name
kmod_name:
            .ascii "kmod_probe"
            .globl kmod_name_end
kmod_name_end:
kmod_msg_init:
            .ascii "WKMOD-INIT OK\n"
            .globl kmod_msg_init_end
kmod_msg_init_end:
kmod_msg_info:
            .ascii "kmod_probe: WKMOD-INFO ok\n"
            .globl kmod_msg_info_end
kmod_msg_info_end:
kmod_msg_cleanup:
            .ascii "WKMOD-CLEANUP ok\n"
            .globl kmod_msg_cleanup_end
kmod_msg_cleanup_end:

            .section .data.kmod,"aw",@progbits
            .globl kmod_ticks
kmod_ticks:
            .long 0

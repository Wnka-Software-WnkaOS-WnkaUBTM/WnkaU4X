/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
    /* UEFI calls the ELF entry with its 1:1 mapping, before our higher-half
       page tables exist.  Map the first 4 GiB identity (for the bootloader's
       handoff buffers) and the same 4 GiB at KERNEL_VMA, then switch CR3 and
       jump into the real entry.

       Only 2 MiB pages are used: 1 GiB pages are optional on x86-64 (absent
       on several older AMD/Intel parts), and using them here made the kernel
       triple-fault before it could print anything on such hardware.

       Firmware may also run with 5-level paging (CR4.LA57) enabled and/or
       PCID.  Our tables are 4-level, and every later CR3 load (per-process
       roots) assumes 4-level, so LA57 must be turned off.  Clearing it
       directly would make the very next instruction fetch use the firmware
       PML5 as a PML4 and fault.  Instead a small dual-mode root (valid as
       both a PML5 and a PML4) maps this first 4 KiB page, LA57 is cleared
       while that root is active, and then the real 4-level root is loaded.
       APs use the same transition root through ap_boot_stub below. */
    .section .text.boot, "ax", @progbits
    .global _boot_start
    .type _boot_start, @function
_boot_start:
    cli
    cld

    /* Some firmware leaves CET (shadow stacks) enabled.  The kernel is not
       CET-aware and uses ordinary call/ret, so clear CR4.CET when the CPU
       advertises it.  CPUID leaves 0 and 7 are available on every x86-64
       part; the feature bit guards the reserved CR4 bit on older CPUs. */
    xor  %eax, %eax
    cpuid
    cmp  $7, %eax
    jb   .Lno_cet
    mov  $7, %eax
    xor  %ecx, %ecx
    cpuid
    bt   $7, %ecx
    jnc  .Lno_cet
    mov  %cr4, %rax
    btr  $23, %rax
    mov  %rax, %cr4
.Lno_cet:

    /* A CR3 load with PCIDE set keeps the firmware TLB context alive, which
       can leave stale translations of the low identity window.  PCIDE can
       only be cleared after CR3[11:0] is zero. */
    mov  %cr4, %rax
    bt   $17, %rax
    jnc  .Lno_pcid
    mov  %cr3, %rdx
    and  $-4096, %rdx
    mov  %rdx, %cr3
    mov  %cr4, %rax
    btr  $17, %rax
    mov  %rax, %cr4
.Lno_pcid:

    lea  boot_pml4(%rip), %rdx

    lea  boot_pdpt_low(%rip), %rax
    or   $3, %rax                       /* PRESENT | WRITE */
    mov  %rax, (%rdx)                   /* PML4[0]  -> identity PDPT */

    lea  boot_pdpt_high(%rip), %rax
    or   $3, %rax
    mov  %rax, 511*8(%rdx)              /* PML4[511] -> kernel PDPT */

    /* Link four PD tables into the identity PDPT: 0..4 GiB with 2 MiB pages. */
    lea  boot_pdpt_low(%rip), %rdx
    lea  boot_pd(%rip), %rax
    or   $3, %rax
    mov  %rax, 0*8(%rdx)
    add  $4096, %rax
    mov  %rax, 1*8(%rdx)
    add  $4096, %rax
    mov  %rax, 2*8(%rdx)
    add  $4096, %rax
    mov  %rax, 3*8(%rdx)

    /* The kernel window maps the same physical 0..4 GiB. */
    lea  boot_pdpt_high(%rip), %rdx
    lea  boot_pd(%rip), %rax
    or   $3, %rax
    mov  %rax, 510*8(%rdx)              /* KERNEL_VMA (PDPT index 510) */

    /* Dual-mode transition tables.  They only map the 4 KiB page at
       0x02000000 (the start of .boot, where this code and ap_boot_stub live)
       and are interpreted differently by 5-level and 4-level walks:

         5-level: PML5[0]->PML4[0]->PDPT[0]->PD[16]->PT[0]->page
         4-level: PML4[0]->PDPT[0]->PD[16]->PT[0]->page

       Index 16 is 0x02000000 / 2 MiB, index 0 is the page offset, so the
       two interpretations can share the tables without conflicting. */
    lea  boot_pml5(%rip), %r8
    lea  boot_trans_pml4(%rip), %r9
    lea  boot_trans_pdpt(%rip), %r10
    lea  boot_trans_pd(%rip), %r11
    lea  boot_trans_pt(%rip), %r12

    mov  %r9, %rcx
    or   $3, %rcx
    mov  %rcx, 0(%r8)                   /* PML5[0] = PML4 */
    mov  %r10, %rcx
    or   $3, %rcx
    mov  %rcx, 0(%r9)                   /* PML4[0] = PDPT */
    mov  %r11, %rcx
    or   $3, %rcx
    mov  %rcx, 0(%r10)                  /* PDPT[0] = PD (5-level) */
    mov  %rcx, 16*8(%r10)               /* PD[16]  = PT (4-level) */
    mov  %r12, %rcx
    or   $3, %rcx
    mov  %rcx, 16*8(%r11)               /* PD[16]  = PT (5-level) */
    movabs $0x02000000, %rcx
    or   $3, %rcx
    mov  %rcx, 0(%r11)                  /* PT[0] = page (4-level) */
    mov  %rcx, 0(%r12)                  /* PT[0] = page (5-level) */

    /* Record whether firmware used 5-level paging, for the boot log. */
    mov  %cr4, %rax
    xor  %ecx, %ecx
    bt   $12, %rax
    setc %cl
    mov  %cl, boot_la57_seen(%rip)

    /* If LA57 is active, switch through the dual-mode root, clear LA57 while
       that root still maps this page, then load the real root. */
    mov  %cr4, %rax
    bt   $12, %rax
    jnc  .Lload_kernel_root
    mov  %r8, %cr3
    mov  %cr4, %rax
    btr  $12, %rax
    mov  %rax, %cr4
.Lload_kernel_root:
    lea  boot_pml4(%rip), %rax
    mov  %rax, %cr3

    movabs $_start, %rax
    jmp  *%rax
    .size _boot_start, . - _boot_start

    /* AP entry used by WnkaBTIN.  RDI is the physical WnkaCpuInfo pointer.
       Read kernel_cr3 first: the dual-mode root maps only this page, not the
       BTIN block.  Preserve RDI for ap_entry. */
    .global ap_boot_stub
    .type ap_boot_stub, @function
ap_boot_stub:
    cli
    /* Same CET guard as the BSP; CPUID clobbers only caller-saved registers. */
    xor  %eax, %eax
    cpuid
    cmp  $7, %eax
    jb   .Lap_no_cet
    mov  $7, %eax
    xor  %ecx, %ecx
    cpuid
    bt   $7, %ecx
    jnc  .Lap_no_cet
    mov  %cr4, %rax
    btr  $23, %rax
    mov  %rax, %cr4
.Lap_no_cet:
    mov  24(%rdi), %r14                 /* CpuInfo.kernel_cr3 */

    mov  %cr4, %rax
    bt   $17, %rax
    jnc  .Lap_no_pcid
    mov  %cr3, %rdx
    and  $-4096, %rdx
    mov  %rdx, %cr3
    mov  %cr4, %rax
    btr  $17, %rax
    mov  %rax, %cr4
.Lap_no_pcid:
    mov  %cr4, %rax
    bt   $12, %rax
    jnc  .Lap_load_root
    lea  boot_pml5(%rip), %rax
    mov  %rax, %cr3
    mov  %cr4, %rax
    btr  $12, %rax
    mov  %rax, %cr4
.Lap_load_root:
    mov  %r14, %cr3
    movabs $ap_entry, %rax
    jmp  *%rax
    .size ap_boot_stub, . - ap_boot_stub

    .section .boot_tables, "aw", @progbits
    .align 4096
boot_pml4:
    .skip 4096
    .align 4096
boot_pdpt_low:
    .skip 4096
    .align 4096
boot_pdpt_high:
    .skip 4096
    .align 4096
boot_pd:
    /* 2048 × 2 MiB entries covering physical 0..4 GiB.  Page zero stays
       unmapped, matching paging::init. */
    .quad 0
    .set boot_pde, 1
    .rept 2047
    .quad (boot_pde * 0x200000) | 0x83  /* PRESENT | WRITE | LARGE */
    .set boot_pde, boot_pde + 1
    .endr

    /* Dual-mode (PML5/PML4) transition tables, see _boot_start. */
    .align 4096
boot_pml5:
    .skip 4096
    .align 4096
boot_trans_pml4:
    .skip 4096
    .align 4096
boot_trans_pdpt:
    .skip 4096
    .align 4096
boot_trans_pd:
    .skip 4096
    .align 4096
boot_trans_pt:
    .skip 4096

    /* Set by _boot_start when firmware ran with CR4.LA57=1. */
    .global boot_la57_seen
boot_la57_seen:
    .byte 0

    .section .text.entry, "ax", @progbits
    .global _start
    .type _start, @function

_start:
    cli
    cld

    /* BootInfo pointer arrives in RDI. */
    test %rdi, %rdi
    jz   .Lhang
    mov  %rdi, %rbx

    /* Switch to the kernel stack and clear .bss.  rep stosb does not use the
       stack, so the stack may live inside .bss. */
    lea  __stack_top(%rip), %rsp
    xor  %ebp, %ebp

    lea  __bss_start(%rip), %rdi
    lea  __bss_end(%rip), %rcx
    sub  %rdi, %rcx
    xor  %eax, %eax
    rep  stosb

    mov  %rbx, %rdi
    call _kernel_entry

.Lhang:
    cli
    hlt
    jmp  .Lhang
    .size _start, . - _start

    /* WnkaUBTM parks each AP in long mode on its EfiLoaderData stack.  After
       the kernel publishes kernel_cr3 and goto_address, the AP loads the
       kernel PML4 and jumps here with RDI = physical WnkaCpuInfo pointer and
       RSP = temporary stack (both identity-mapped by paging::init).  Switch to
       the per-AP high-half stack before calling into C++.
     */
    .section .text, "ax", @progbits
    .global ap_entry
    .type ap_entry, @function
ap_entry:
    movq 40(%rdi), %rsp           /* CpuInfo.kernel_stack_top */
    andq $-16, %rsp
    call ap_main
1:
    hlt
    jmp 1b
    .size ap_entry, . - ap_entry

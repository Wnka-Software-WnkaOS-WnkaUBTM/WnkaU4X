/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_boot_start)

PHDRS
{
    boot PT_LOAD FLAGS(5);   /* low physical trampoline: RX */
    text PT_LOAD FLAGS(5);   /* higher-half kernel: RX */
    data PT_LOAD FLAGS(6);   /* higher-half kernel: RW */
}

SECTIONS
{
    /* The UEFI loader copies PT_LOAD images to p_paddr and calls e_entry with
       the 1:1 UEFI mapping.  This small trampoline lives at its physical
       address, installs higher-half page tables, then jumps to the real
       kernel entry.  Keep 0x400000 free for static Linux executables. */
    .boot 0x02000000 : AT(0x02000000) {
        KEEP(*(.text.boot))
        KEEP(*(.boot_tables))
        . = ALIGN(4096);
    } :boot

    __kernel_phys_start = 0x02000000;
    /* The boot trampoline occupies physical 0x02000000..+SIZEOF(.boot), so the
       higher-half image starts at KERNEL_VMA + its physical load address. */
    . = 0xffffffff80000000 + 0x02000000 + SIZEOF(.boot);

    __kernel_start = .;

    .text : AT(0x02000000 + SIZEOF(.boot)) {
        *(.text .text.*)
    } :text

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.*)
    } :text

    .init_array : ALIGN(8) {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __init_array_end = .;
    } :text

    .data : ALIGN(4096) {
        *(.data .data.*)
    } :data

    .bss : ALIGN(4096) {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)

        /* 64 KiB kernel stack.  It lives inside .bss so the loader has to
           allocate one contiguous RW segment and zero it for us. */
        . = ALIGN(16);
        __stack_bottom = .;
        . += 65536;
        __stack_top = .;

        __bss_end = .;
    } :data

    __kernel_end = .;
    __kernel_phys_end = __kernel_end - 0xffffffff80000000;

    /DISCARD/ : {
        *(.eh_frame) *(.eh_frame_hdr) *(.comment) *(.note*)
        *(.gnu.build-id) *(.gnu.hash)
    }
}

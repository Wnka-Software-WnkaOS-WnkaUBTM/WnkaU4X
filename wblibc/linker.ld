/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Linker layout for native WKernelU4X programs built with WBLibC.
 * Same fixed load address as kernel/user/linker.ld, plus explicit .bss
 * bounds so crt0 can clear it before main(). */
ENTRY(_start)
SECTIONS
{
    . = 0x0000004000000000;

    .text : { *(.text) *(.text.*) }
    .rodata : { *(.rodata) *(.rodata.*) }
    .data : { *(.data) *(.data.*) }

    . = ALIGN(16);
    __wblibc_bss_start = .;
    .bss : { *(.bss) *(.bss.*) *(COMMON) }
    __wblibc_bss_end = .;
}

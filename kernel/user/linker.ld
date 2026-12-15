/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
ENTRY(_start)
SECTIONS
{
    . = 0x0000004000000000;
    .text : { *(.text) *(.text.*) }
    .rodata : { *(.rodata) *(.rodata.*) }
    .data : { *(.data) *(.data.*) }
    .bss : { *(.bss) *(.bss.*) }
}
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Flat layout for WKMOD images.  Offsets are part of the KmodD ABI. */
ENTRY(kmod_init)

SECTIONS
{
    . = 0;
    .header : { *(.kmod_header) }

    . = 0x100;
    .text : {
        kmod_text_start = .;
        *(.text.kmod)
        kmod_text_end = .;
    }

    . = ALIGN(16);
    .rodata : {
        kmod_rodata_start = .;
        *(.rodata.kmod)
        kmod_rodata_end = .;
    }

    . = 0x1000;
    .data : {
        kmod_data_start = .;
        *(.data.kmod)
        . = 0x1000;             /* section-relative: pad to one full page */
    }
    kmod_image_end = 0x2000;

    kmod_text_size = kmod_text_end - kmod_text_start;
    kmod_rodata_size = kmod_rodata_end - kmod_rodata_start;
    kmod_data_size = kmod_image_end - kmod_data_start;
    kmod_total_size = kmod_image_end;

    /DISCARD/ : {
        *(.note.GNU-stack)
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}

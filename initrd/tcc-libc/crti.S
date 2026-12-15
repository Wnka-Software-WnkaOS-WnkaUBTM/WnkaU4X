/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* crti.o: opening halves of the constructor/destructor arrays.  TCC defines
 * the __init_array_start/end symbols itself, so these sections stay empty. */
    .section .init_array,"aw",@init_array
    .align 8
    .section .fini_array,"aw",@fini_array
    .align 8
    .section .note.GNU-stack,"",@progbits

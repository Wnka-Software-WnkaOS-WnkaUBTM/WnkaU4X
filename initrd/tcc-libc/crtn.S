/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* crtn.o: closing halves of the constructor/destructor arrays. */
    .section .init_array,"aw",@init_array
    .align 8
    .section .fini_array,"aw",@fini_array
    .align 8
    .section .note.GNU-stack,"",@progbits

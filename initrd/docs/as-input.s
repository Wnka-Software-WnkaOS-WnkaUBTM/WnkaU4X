/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Input for the in-guest GNU as regression test. */
    .text
    .globl as_probe
    .type as_probe, @function
as_probe:
    movl $42, %eax
    ret
    .size as_probe, .-as_probe

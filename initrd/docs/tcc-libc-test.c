/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Guest demo for the minimal static libc in /tcc/libc.a.
 *
 * Unlike /tcc-test.c, this uses ordinary libc calls.  `tcc -static` links
 * crt1.o, libc.a and libtcc1.a automatically from /tcc, with no -nostdlib
 * and no raw syscall wrappers in the source.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    char text[16];

    strcpy(text, "TCC-LIBC-OK");
    printf("%s %d\n", text, 44);
    write(1, "TCC-LIBC-WRITE-OK\n", sizeof("TCC-LIBC-WRITE-OK\n") - 1);

    void* block = malloc(64);
    if (block != NULL) {
        memset(block, 0, 64);
        free(block);
        puts("TCC-LIBC-ALLOC-OK");
    }
    return 0;
}

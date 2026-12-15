/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Guest TCC demo: compile against WBLibC, not against /tcc/libc.a. */
#include "wblibc.h"

int main(int argc, char** argv) {
    char text[32];
    wb_memset(text, 0, sizeof(text));
    wb_strcpy(text, "TCC-WBLIBC");

    if (wb_strcmp(text, "TCC-WBLIBC") != 0) {
        wb_puts("TCC-WBLIBC-FAIL string");
        return 1;
    }

    wb_printf("TCC-WBLIBC-OK argc=%d argv0=%s\n", argc, argv[0]);
    wb_printf("TCC-WBLIBC pid=%d ticks=%lu hex=%x\n",
              wb_getpid(), wb_ticks(), 0xabcdu);
    return 0;
}

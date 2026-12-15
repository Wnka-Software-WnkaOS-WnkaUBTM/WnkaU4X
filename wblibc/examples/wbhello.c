/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "wblibc.h"

/*
 * Minimal native program built entirely against WBLibC.  It exercises crt0
 * (argc/argv), the freestanding string layer, the formatter and the native
 * syscall wrappers.  It uses no Linux ABI entry point.
 */
int main(int argc, char** argv) {
    char name[64];
    wb_memset(name, 0, sizeof(name));
    wb_strcpy(name, "WBLIBC");

    if (wb_strcmp(name, "WBLIBC") != 0) {
        wb_puts("WBLIBC-FAIL string layer");
        return 1;
    }

    const char* invoked_as = argc > 0 ? argv[0] : "(no argv[0])";

    wb_printf("WBLIBC-OK argc=%d argv0=%s\n", argc, invoked_as);
    wb_printf("WBLIBC pid=%d ticks=%lu hex=%x\n",
              wb_getpid(), wb_ticks(), 0x1234u);

    return 0;
}

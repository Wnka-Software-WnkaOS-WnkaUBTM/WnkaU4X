/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* TinyCC guest smoke test.  Uses raw Linux syscalls so it needs no host libc
 * headers; both `tcc -run` (main) and `tcc -nostdlib -static` (_start) work. */

typedef long i64;

static i64 sys3(i64 n, i64 a, i64 b, i64 c) {
    i64 result;
    __asm__ volatile("syscall"
                     : "=a"(result)
                     : "a"(n), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return result;
}

int main(void) {
    const char message[] = "TCC-RUN-OK\n";
    sys3(1, 1, (i64)message, sizeof(message) - 1);
    return 0;
}

void _start(void) {
    main();
    sys3(60, 0, 0, 0);
}

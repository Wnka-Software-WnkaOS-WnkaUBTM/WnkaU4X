/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Guest TinyCC demo used by the `tcc-test` shell command.
 *
 * Raw Linux syscalls only: no libc headers are needed, so the same source
 * works with `tcc -run`, with `tcc -nostdlib -static` and when executed as a
 * standalone ELF from /mnt. */
typedef long i64;

static i64 sys3(i64 number, i64 arg1, i64 arg2, i64 arg3) {
    i64 result;
    __asm__ volatile("syscall"
                     : "=a"(result)
                     : "a"(number), "D"(arg1), "S"(arg2), "d"(arg3)
                     : "rcx", "r11", "memory");
    return result;
}

int main(void) {
    const char message[] = "TCC-TEST-OK\n";
    sys3(1, 1, (i64)message, sizeof(message) - 1);
    return 0;
}

void _start(void) {
    main();
    sys3(60, 0, 0, 0);
}

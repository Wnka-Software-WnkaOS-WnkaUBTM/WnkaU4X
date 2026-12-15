/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Regression test for the SysV amd64 user-entry ABI.
 *
 * The kernel used to leave %rdx (rtld_fini) pointing at its own stack-save
 * variable.  glibc registers that value as an atexit callback, so the first
 * exit crashed with #PF at a kernel address.  This program checks %rdx before
 * touching libc and exits 0 only when it is NULL.
 *
 * Build: gcc -static -nostdlib -no-pie -Wl,-e,_start -O2 ...
 */
typedef unsigned long u64;
typedef long i64;

__attribute__((noreturn)) void _start(void) {
    u64 rdx;
    asm volatile("mov %%rdx, %0" : "=r"(rdx));

    static const char ok[] = "entry-rdx-ok\n";
    static const char bad[] = "entry-rdx-bad\n";
    const char* message = rdx == 0 ? ok : bad;
    u64 length = rdx == 0 ? sizeof(ok) - 1 : sizeof(bad) - 1;

    i64 written;
    asm volatile("syscall"
                 : "=a"(written)
                 : "a"(1L), "D"(1L), "S"(message), "d"(length)
                 : "rcx", "r11", "memory");

    asm volatile("syscall"
                 :
                 : "a"(60L), "D"(rdx == 0 ? 0L : 1L)
                 : "rcx", "r11", "memory");
    __builtin_unreachable();
}

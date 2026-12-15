/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "wblibc.h"

/*
 * One trap gate for the whole native ABI.  Keeping it out of the header means
 * there is exactly one definition of the calling convention in the library.
 */
wb_ssize wb_syscall(long number, long arg1, long arg2, long arg3) {
    long result;
    __asm__ __volatile__("int $0x80"
                 : "=a"(result)
                 : "a"(number), "D"(arg1), "S"(arg2), "d"(arg3)
                 : "memory");
    return result;
}

void wb_exit(int status) {
    wb_syscall(WB_SYS_EXIT, (long)status, 0, 0);
    /* SYS_EXIT never returns.  If the kernel is ever changed to return, spin
     * instead of falling into arbitrary memory. */
    for (;;) {
        __asm__ __volatile__("pause");
    }
}

void wb_yield(void) {
    wb_syscall(WB_SYS_YIELD, 0, 0, 0);
}

void wb_sleep(wb_u32 milliseconds) {
    wb_syscall(WB_SYS_SLEEP, (long)milliseconds, 0, 0);
}

int wb_open(const char* path, int flags, int mode) {
    return (int)wb_syscall(WB_SYS_OPEN, (long)path, (long)flags, (long)mode);
}

int wb_close(int fd) {
    return (int)wb_syscall(WB_SYS_CLOSE, (long)fd, 0, 0);
}

wb_ssize wb_read(int fd, void* buffer, wb_usize length) {
    return wb_syscall(WB_SYS_READ, (long)fd, (long)buffer, (long)length);
}

wb_ssize wb_write(int fd, const void* buffer, wb_usize length) {
    return wb_syscall(WB_SYS_WRITE, (long)fd, (long)buffer, (long)length);
}

long wb_lseek(int fd, long offset, int whence) {
    return (long)wb_syscall(WB_SYS_LSEEK, (long)fd, offset, (long)whence);
}

int wb_stat(const char* path, WbStat* info) {
    return (int)wb_syscall(WB_SYS_STAT, (long)path, (long)info, 0);
}

int wb_mkdir(const char* path) {
    return (int)wb_syscall(WB_SYS_MKDIR, (long)path, 0, 0);
}

int wb_unlink(const char* path) {
    return (int)wb_syscall(WB_SYS_UNLINK, (long)path, 0, 0);
}

int wb_rmdir(const char* path) {
    return (int)wb_syscall(WB_SYS_RMDIR, (long)path, 0, 0);
}

int wb_chdir(const char* path) {
    return (int)wb_syscall(WB_SYS_CHDIR, (long)path, 0, 0);
}

wb_ssize wb_getcwd(char* buffer, wb_usize size) {
    return wb_syscall(WB_SYS_GETCWD, (long)buffer, (long)size, 0);
}

int wb_truncate(const char* path, wb_usize length) {
    return (int)wb_syscall(WB_SYS_TRUNCATE, (long)path, (long)length, 0);
}

int wb_readdir(int fd, WbDirent* entry) {
    return (int)wb_syscall(WB_SYS_READDIR, (long)fd, (long)entry,
                           (long)sizeof(WbDirent));
}

wb_u64 wb_ticks(void) {
    return (wb_u64)wb_syscall(WB_SYS_TICKS, 0, 0, 0);
}

int wb_getpid(void) {
    return (int)wb_syscall(WB_SYS_GETPID, 0, 0, 0);
}

int wb_getchar(void) {
    return (int)wb_syscall(WB_SYS_GETCHAR, 0, 0, 0);
}

int wb_putchar(int c) {
    unsigned char byte = (unsigned char)c;
    return wb_write(1, &byte, 1) == 1 ? c : -1;
}

int wb_puts(const char* text) {
    wb_usize length = wb_strlen(text);
    if (length != 0 && wb_write(1, text, length) != (wb_ssize)length) {
        return -1;
    }
    return wb_putchar('\n') == '\n' ? 0 : -1;
}

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#ifndef WBLIBC_H
#define WBLIBC_H

/*
 * WBLibC — Wnka Basic Library for C.
 *
 * This is the user-space library for the NATIVE WKernelU4X int 0x80 ABI.
 * It is deliberately separate from LSSFWO: no Linux syscall numbers, no
 * glibc headers, no PT_INTERP, no shared libraries.  A program linked with
 * libwblibc.a talks directly to the kernel that boots this machine.
 *
 * Every pointer declared here points to ordinary user memory checked by
 * user::valid_user_range() in the kernel.  Errors are the native ABI's -1,
 * not Linux -errno values.
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __cplusplus
#define WB_STATIC_ASSERT(condition, message) static_assert(condition, message)
#else
#define WB_STATIC_ASSERT(condition, message) _Static_assert(condition, message)
#endif

typedef unsigned long wb_usize;
typedef long wb_ssize;
typedef unsigned long wb_u64;
typedef long wb_i64;
typedef unsigned int wb_u32;
typedef int wb_i32;

/* Native WKernelU4X syscall numbers (kernel/include/user/syscall.h). */
#define WB_SYS_EXIT     0
#define WB_SYS_WRITE    1
#define WB_SYS_YIELD    2
#define WB_SYS_SLEEP    3
#define WB_SYS_OPEN     4
#define WB_SYS_CLOSE    5
#define WB_SYS_READ     6
#define WB_SYS_LSEEK    7
#define WB_SYS_STAT     8
#define WB_SYS_MKDIR    9
#define WB_SYS_UNLINK   10
#define WB_SYS_RMDIR    11
#define WB_SYS_CHDIR    12
#define WB_SYS_GETCWD   13
#define WB_SYS_READDIR  14
#define WB_SYS_TRUNCATE 15
#define WB_SYS_TICKS    16
#define WB_SYS_GETPID   17
#define WB_SYS_GETCHAR  18

/* open() flags.  The kernel accepts mode but currently ignores it. */
#define WB_O_RDONLY   0
#define WB_O_WRONLY   1
#define WB_O_RDWR     2
#define WB_O_CREAT    0x0040
#define WB_O_TRUNC    0x0200
#define WB_O_APPEND   0x0400
#define WB_O_DIRECTORY 0x10000

#define WB_SEEK_SET 0
#define WB_SEEK_CUR 1
#define WB_SEEK_END 2

/* stat() type bits and readdir() entry types. */
#define WB_S_IFREG 0x8000u
#define WB_S_IFDIR 0x4000u
#define WB_S_IRUSR 0x0100u
#define WB_S_IWUSR 0x0080u
#define WB_S_IXUSR 0x0040u
#define WB_S_IRGRP 0x0020u
#define WB_S_IWGRP 0x0010u
#define WB_S_IXGRP 0x0008u
#define WB_S_IROTH 0x0004u
#define WB_S_IWOTH 0x0002u
#define WB_S_IXOTH 0x0001u

#define WB_DT_UNKNOWN 0u
#define WB_DT_FILE    1u
#define WB_DT_DIR     2u

#define WB_NAME_MAX 256

/* Plain-old-data mirrors of the kernel structs.  Layouts must match exactly. */
typedef struct {
    wb_u64 size;
    wb_u32 type;
    wb_u32 mode;
    wb_u32 cluster;
    wb_u32 links;
} WbStat;
WB_STATIC_ASSERT(sizeof(WbStat) == 24, "WbStat must match kernel::Stat");

typedef struct {
    char name[WB_NAME_MAX];
    wb_u32 type;
    wb_u32 size;
    wb_u64 reserved;
} WbDirent;
WB_STATIC_ASSERT(sizeof(WbDirent) == 272, "WbDirent must match kernel::Dirent");

/* Raw trap.  rax = number, rdi/rsi/rdx = arguments, rax = result. */
wb_ssize wb_syscall(long number, long arg1, long arg2, long arg3);

/* Process and descriptor wrappers. */
void wb_exit(int status) __attribute__((noreturn));
void wb_yield(void);
void wb_sleep(wb_u32 milliseconds);
int wb_open(const char* path, int flags, int mode);
int wb_close(int fd);
wb_ssize wb_read(int fd, void* buffer, wb_usize length);
wb_ssize wb_write(int fd, const void* buffer, wb_usize length);
long wb_lseek(int fd, long offset, int whence);
int wb_stat(const char* path, WbStat* info);
int wb_mkdir(const char* path);
int wb_unlink(const char* path);
int wb_rmdir(const char* path);
int wb_chdir(const char* path);
wb_ssize wb_getcwd(char* buffer, wb_usize size);
int wb_truncate(const char* path, wb_usize length);
int wb_readdir(int fd, WbDirent* entry);
wb_u64 wb_ticks(void);
int wb_getpid(void);
int wb_getchar(void);

/* Freestanding C runtime. */
int wb_putchar(int c);
int wb_puts(const char* text);
int wb_printf(const char* format, ...);

typedef __builtin_va_list wb_va_list;
int wb_vprintf(const char* format, wb_va_list arguments);

wb_usize wb_strlen(const char* text);
char* wb_strcpy(char* destination, const char* source);
int wb_strcmp(const char* left, const char* right);
void* wb_memcpy(void* destination, const void* source, wb_usize length);
void* wb_memset(void* destination, int value, wb_usize length);
int wb_memcmp(const void* left, const void* right, wb_usize length);

/* Familiar short names for programs that only include wblibc.h. */
#define exit(status)     wb_exit(status)
#define printf(...)      wb_printf(__VA_ARGS__)
#define puts(text)       wb_puts(text)
#define putchar(c)       wb_putchar(c)
#define strlen(text)     wb_strlen(text)
#define strcpy(dst, src) wb_strcpy(dst, src)
#define strcmp(a, b)     wb_strcmp(a, b)
#define memcpy(dst, src, n) wb_memcpy(dst, src, n)
#define memset(dst, v, n)   wb_memset(dst, v, n)
#define memcmp(a, b, n)     wb_memcmp(a, b, n)

#define O_RDONLY   WB_O_RDONLY
#define O_WRONLY   WB_O_WRONLY
#define O_RDWR     WB_O_RDWR
#define O_CREAT    WB_O_CREAT
#define O_TRUNC    WB_O_TRUNC
#define O_APPEND   WB_O_APPEND
#define O_DIRECTORY WB_O_DIRECTORY
#define SEEK_SET   WB_SEEK_SET
#define SEEK_CUR   WB_SEEK_CUR
#define SEEK_END   WB_SEEK_END

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* WBLIBC_H */

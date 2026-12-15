/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Raw-syscall regression test for the LSSFWO hardening iteration.
 *
 * Checks getrandom() lengths (including partial ChaCha blocks), bad pointers
 * and flags, plus openat() semantics for absolute paths, AT_FDCWD, directory
 * dirfds, invalid dirfds and non-directory dirfds.  It also checks that the
 * generated /proc files are readable but cannot be overwritten or unlinked.
 * Built without libc so it tests only the kernel ABI.
 */
typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

#define SYS_READ       0
#define SYS_WRITE      1
#define SYS_OPEN       2
#define SYS_CLOSE      3
#define SYS_POLL       7
#define SYS_LSEEK      8
#define SYS_MMAP       9
#define SYS_MUNMAP     11
#define SYS_DUP        32
#define SYS_DUP2       33
#define SYS_FCNTL      72
#define SYS_FTRUNCATE  77
#define SYS_MKDIR      83
#define SYS_RMDIR      84
#define SYS_UNLINK     87
#define SYS_CHMOD      90
#define SYS_GETCWD     98
#define SYS_GETCWD64   79
#define SYS_GETPID     39
#define SYS_GETPPID    110
#define SYS_PRCTL      157
#define SYS_GETRANDOM  318
#define SYS_OPENAT     257
#define SYS_NEWFSTATAT 262
#define SYS_UNLINKAT   263
#define SYS_UTIMENSAT  280
#define SYS_DUP3       292
#define SYS_PIPE2      293
#define SYS_EXIT_GROUP 231

#define F_DUPFD        0
#define F_GETFL        3

#define AT_FDCWD    (-100)
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0x40
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_NONBLOCK  0x800
#define O_DIRECTORY 0x10000

#define EBADF       9
#define EAGAIN      11
#define EFAULT      14
#define EINVAL      22
#define ERANGE      34

#define POLLIN      0x001
#define POLLOUT     0x004
#define POLLNVAL    0x020

struct PollFd {
    int fd;
    short events;
    short revents;
};

static i64 syscall6(u64 number, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6) {
    register u64 r10 __asm__("r10") = a4;
    register u64 r8  __asm__("r8")  = a5;
    register u64 r9  __asm__("r9")  = a6;
    i64 result;
    asm volatile("syscall"
                 : "=a"(result)
                 : "a"(number), "D"(a1), "S"(a2), "d"(a3),
                   "r"(r10), "r"(r8), "r"(r9)
                 : "rcx", "r11", "memory");
    return result;
}

static i64 sys2(u64 n, u64 a1, u64 a2) {
    return syscall6(n, a1, a2, 0, 0, 0, 0);
}

static i64 sys3(u64 n, u64 a1, u64 a2, u64 a3) {
    return syscall6(n, a1, a2, a3, 0, 0, 0);
}

static i64 sys4(u64 n, u64 a1, u64 a2, u64 a3, u64 a4) {
    return syscall6(n, a1, a2, a3, a4, 0, 0);
}

static void print(const char* text) {
    u64 length = 0;
    while (text[length] != '\0') ++length;
    sys3(SYS_WRITE, 1, (u64)text, length);
}

static void report(const char* name, int ok) {
    print(name);
    print(ok ? ": ok\n" : ": FAIL\n");
}

static int test_getrandom(void) {
    static const u64 lengths[] = {1, 7, 8, 9, 255, 512};
    static const char* const names[] = {
        "getrandom-len-1", "getrandom-len-7", "getrandom-len-8",
        "getrandom-len-9", "getrandom-len-255", "getrandom-len-512",
    };
    static unsigned char first[528], second[528];
    int all_ok = 1;

    for (unsigned index = 0; index < sizeof(lengths) / sizeof(lengths[0]); ++index) {
        const u64 length = lengths[index];
        for (u64 i = 0; i < sizeof(first); ++i) first[i] = 0xaa;
        for (u64 i = 0; i < sizeof(second); ++i) second[i] = 0xaa;

        const i64 a = sys3(SYS_GETRANDOM, (u64)first, length, 0);
        const i64 b = sys3(SYS_GETRANDOM, (u64)second, length, 0);

        int nonzero = 0, canary_ok = 1, same = 1;
        for (u64 i = 0; i < length; ++i) {
            if (first[i] != 0) nonzero = 1;
            if (first[i] != second[i]) same = 0;
        }
        for (u64 i = length; i < sizeof(first); ++i) {
            if (first[i] != 0xaa || second[i] != 0xaa) canary_ok = 0;
        }

        /* Comparing two short samples can collide by chance; only require
         * different blocks for the full 512-byte request. */
        const int ok = a == (i64)length && b == (i64)length && nonzero &&
                       canary_ok && (length != 512 || !same);
        report(names[index], ok);
        if (!ok) all_ok = 0;
    }

    report("getrandom-badptr", sys3(SYS_GETRANDOM, 0, 8, 0) == -14);
    report("getrandom-badflags", sys3(SYS_GETRANDOM, (u64)first, 8, 8) == -22);
    /* GRND_RANDOM has no blocking pool here and must be rejected, not ignored. */
    report("getrandom-grnd-random-unsupported",
           sys3(SYS_GETRANDOM, (u64)first, 8, 2) == -22);
    report("getrandom-grnd-nonblock",
           sys3(SYS_GETRANDOM, (u64)first, 8, 1) == 8);
    report("getrandom-grnd-insecure",
           sys3(SYS_GETRANDOM, (u64)first, 8, 4) == 8);
    report("getrandom-zero", sys3(SYS_GETRANDOM, 0, 0, 0) == 0);
    return all_ok;
}

static int test_openat(void) {
    int all_ok = 1;
    i64 fd;

    /* Absolute paths ignore dirfd, even an invalid one. */
    fd = sys4(SYS_OPENAT, (u64)-1, (u64)"/README.txt", O_RDONLY, 0);
    report("openat-absolute-bad-dirfd", fd >= 3);
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
    else all_ok = 0;

    /* AT_FDCWD resolves against the boot cwd (the VFS root). */
    fd = sys4(SYS_OPENAT, (u64)AT_FDCWD, (u64)"README.txt", O_RDONLY, 0);
    report("openat-at-fdcwd", fd >= 3);
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
    else all_ok = 0;

    /* Relative path with a bad dirfd must fail with EBADF. */
    report("openat-relative-bad-dirfd",
           sys4(SYS_OPENAT, (u64)-1, (u64)"README.txt", O_RDONLY, 0) == -9);

    report("openat-empty-path",
           sys4(SYS_OPENAT, (u64)AT_FDCWD, (u64)"", O_RDONLY, 0) == -2);
    report("openat-trailing-slash-file",
           sys4(SYS_OPENAT, (u64)-1, (u64)"/README.txt/", O_RDONLY, 0) == -20);

    /* ".." is clamped at the VFS root and never escapes it. */
    fd = sys4(SYS_OPENAT, (u64)-1, (u64)"/../../README.txt", O_RDONLY, 0);
    report("openat-dotdot-clamped", fd >= 3);
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
    else all_ok = 0;

    i64 dirfd = sys3(SYS_OPEN, (u64)"/cfg/sys", O_RDONLY | O_DIRECTORY, 0);
    report("open-directory", dirfd >= 3);
    if (dirfd < 3) return 0;

    fd = sys4(SYS_OPENAT, (u64)dirfd, (u64)"system.conf", O_RDONLY, 0);
    report("openat-relative-dirfd", fd >= 3);
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
    else all_ok = 0;

    i64 subdirfd = sys3(SYS_OPEN, (u64)"/cfg/sys/shell", O_RDONLY | O_DIRECTORY, 0);
    if (subdirfd >= 3) {
        fd = sys4(SYS_OPENAT, (u64)subdirfd, (u64)"../system.conf", O_RDONLY, 0);
        report("openat-relative-dotdot-dirfd", fd >= 3);
        if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
        else all_ok = 0;
        sys3(SYS_CLOSE, (u64)subdirfd, 0, 0);
    } else {
        report("openat-relative-dotdot-dirfd", 0);
        all_ok = 0;
    }

    /* Absolute path ignores even a valid directory dirfd. */
    fd = sys4(SYS_OPENAT, (u64)dirfd, (u64)"/README.txt", O_RDONLY, 0);
    report("openat-absolute-valid-dirfd", fd >= 3);
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);
    else all_ok = 0;

    i64 filefd = sys3(SYS_OPEN, (u64)"/README.txt", O_RDONLY, 0);
    report("open-file", filefd >= 3);
    if (filefd >= 3) {
        report("openat-nondir-dirfd",
               sys4(SYS_OPENAT, (u64)filefd, (u64)"system.conf", O_RDONLY, 0) == -20);
        sys3(SYS_CLOSE, (u64)filefd, 0, 0);
    } else {
        all_ok = 0;
    }

    sys3(SYS_CLOSE, (u64)dirfd, 0, 0);
    return all_ok;
}

static int test_procfs(void) {
    static char buffer[32];
    static const char prefix[] = "Linux version ";
    const u64 prefix_len = sizeof(prefix) - 1;

    const i64 fd = sys3(SYS_OPEN, (u64)"/proc/version", O_RDONLY, 0);
    report("proc-open-read", fd >= 3);
    if (fd < 3) return 0;

    const i64 count = sys3(SYS_READ, (u64)fd, (u64)buffer, sizeof(buffer));
    int prefix_ok = count >= (i64)prefix_len;
    for (u64 i = 0; prefix_ok && i < prefix_len; ++i) {
        if (buffer[i] != prefix[i]) prefix_ok = 0;
    }
    report("proc-version-content", prefix_ok);
    sys3(SYS_CLOSE, (u64)fd, 0, 0);

    const int write_rejected =
        sys4(SYS_OPENAT, (u64)AT_FDCWD, (u64)"/proc/version",
             O_WRONLY | O_CREAT | O_TRUNC, 0) == -13;
    report("proc-write-rejected", write_rejected);
    const int unlink_rejected =
        sys3(SYS_UNLINKAT, (u64)AT_FDCWD, (u64)"/proc/version", 0) == -1;
    report("proc-unlink-rejected", unlink_rejected);
    return prefix_ok && write_rejected && unlink_rejected;
}

struct Timespec {
    i64 sec;
    i64 nsec;
};

static u32 read32(const unsigned char* p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u64 read64(const unsigned char* p) {
    return (u64)read32(p) | ((u64)read32(p + 4) << 32);
}

/* Real applets (mkdir, rm, touch, chmod) call the plain Linux syscalls, not
 * only the *at() variants.  Exercise the whole create -> write -> timestamp ->
 * chmod -> stat -> unlink -> rmdir path here. */
static int test_fs_ops(void) {
    static const char dir[] = "/abi-hardening-fs";
    static const char file[] = "/abi-hardening-fs/probe";
    int all_ok = 1;
    int ok;

    ok = sys3(SYS_MKDIR, (u64)dir, 0, 0) == 0;
    report("mkdir-basic", ok);
    if (!ok) all_ok = 0;

    i64 fd = sys4(SYS_OPENAT, (u64)AT_FDCWD, (u64)file,
                  O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ok = fd >= 3;
    report("openat-create-in-new-dir", ok);
    if (ok) {
        sys3(SYS_WRITE, (u64)fd, (u64)"x", 1);
        sys3(SYS_CLOSE, (u64)fd, 0, 0);
    } else {
        all_ok = 0;
    }

    struct Timespec times[2];
    times[0].sec = 12345;
    times[0].nsec = 0;
    times[1].sec = 12345;
    times[1].nsec = 0;
    ok = sys4(SYS_UTIMENSAT, (u64)AT_FDCWD, (u64)file, (u64)times, 0) == 0;
    report("utimensat-basic", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_CHMOD, (u64)file, 0600, 0) == 0;
    report("chmod-basic", ok);
    if (!ok) all_ok = 0;

    unsigned char statbuf[144];
    ok = sys4(SYS_NEWFSTATAT, (u64)AT_FDCWD, (u64)file, (u64)statbuf, 0) == 0;
    if (ok) {
        const u32 mode = read32(statbuf + 24);
        const u64 mtime = read64(statbuf + 88);
        ok = (mode & 0777) == 0600 && mtime == 12345;
    }
    report("stat-mode-and-time", ok);
    if (!ok) all_ok = 0;

    /* glibc passes 32-bit AT_FDCWD with the upper register half zeroed. */
    ok = sys4(SYS_NEWFSTATAT, (u64)(u32)AT_FDCWD, (u64)".", (u64)statbuf, 0) == 0;
    report("newfstatat-dot-zeroext-fdcwd", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_UNLINK, (u64)file, 0, 0) == 0;
    report("unlink-basic", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_RMDIR, (u64)dir, 0, 0) == 0;
    report("rmdir-basic", ok);
    if (!ok) all_ok = 0;

    return all_ok;
}

static int equal(const char* a, const char* b, u64 length) {
    for (u64 i = 0; i < length; ++i) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

/* dup/dup2/fcntl share file offsets with their source descriptor.  Redirecting
 * fd 1 must send write(1) to the replacement file and must be undoable with a
 * saved descriptor, which also proves 0/1/2 are real dup2 targets. */
static int test_fd_ops(void) {
    static const char file[] = "/mnt/abi-fd-probe";
    int all_ok = 1;
    int ok;

    i64 fd = sys4(SYS_OPENAT, (u64)AT_FDCWD, (u64)file,
                  O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ok = fd >= 3;
    report("fd-open-basic", ok);
    if (!ok) return 0;
    sys3(SYS_WRITE, (u64)fd, (u64)"abcdef", 6);
    sys3(SYS_CLOSE, (u64)fd, 0, 0);

    fd = sys3(SYS_OPEN, (u64)file, 2 /* O_RDWR */, 0);
    ok = fd >= 3;
    report("fd-open-rdwr", ok);
    if (!ok) return 0;

    i64 copy = sys3(SYS_DUP, (u64)fd, 0, 0);
    ok = copy >= 3 && copy != fd;
    report("dup-basic", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_FCNTL, (u64)copy, F_GETFL, 0) == 2;
    report("fcntl-getfl", ok);
    if (!ok) all_ok = 0;

    i64 high = sys3(SYS_FCNTL, (u64)fd, F_DUPFD, 10);
    ok = high >= 10;
    report("fcntl-dupfd", ok);
    if (!ok) all_ok = 0;

    char buffer[16];
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = '\0';
    const i64 seeked = sys3(SYS_LSEEK, (u64)fd, 0, 0);
    const i64 first = sys3(SYS_READ, (u64)fd, (u64)buffer, 3);
    const i64 second = sys3(SYS_READ, (u64)copy, (u64)buffer + 3, 3);
    ok = seeked == 0 && first == 3 && second == 3 && equal(buffer, "abcdef", 6);
    report("dup-shares-offset", ok);
    if (!ok) all_ok = 0;

    i64 saved_stdout = sys3(SYS_DUP, 1, 0, 0);
    i64 out = sys3(SYS_OPEN, (u64)file, O_WRONLY | O_APPEND, 0);
    ok = saved_stdout >= 3 && out >= 3;
    report("dup-console", ok);
    if (!ok) {
        all_ok = 0;
    } else {
        ok = sys3(SYS_DUP2, (u64)out, 1, 0) == 1;
        if (ok) sys3(SYS_WRITE, 1, (u64)"X", 1);
        const i64 restored = sys3(SYS_DUP2, (u64)saved_stdout, 1, 0);
        report("dup2-redirect-stdout", ok && restored == 1);
        sys3(SYS_CLOSE, (u64)out, 0, 0);
        sys3(SYS_CLOSE, (u64)saved_stdout, 0, 0);
        if (!ok) all_ok = 0;
    }

    i64 check = sys3(SYS_OPEN, (u64)file, 0 /* O_RDONLY */, 0);
    if (check >= 3) {
        for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = '\0';
        const i64 count = sys3(SYS_READ, (u64)check, (u64)buffer, 7);
        ok = count == 7 && equal(buffer, "abcdefX", 7);
        report("dup2-stdout-content", ok);
        if (!ok) all_ok = 0;
        sys3(SYS_CLOSE, (u64)check, 0, 0);
    } else {
        report("dup2-stdout-content", 0);
        all_ok = 0;
    }

    report("dup-badfd", sys3(SYS_DUP, (u64)-1, 0, 0) == -9);
    report("dup2-badfd", sys3(SYS_DUP2, (u64)-1, 4, 0) == -9);
    report("dup3-same-fd", sys3(SYS_DUP3, (u64)fd, (u64)fd, 0) == -22);

    sys3(SYS_CLOSE, (u64)fd, 0, 0);
    sys3(SYS_CLOSE, (u64)copy, 0, 0);
    sys3(SYS_CLOSE, (u64)high, 0, 0);
    sys3(SYS_UNLINK, (u64)file, 0, 0);
    return all_ok;
}

/* pipe2() must be a real kernel ring buffer, not a pair of /dev/null fds.
 * We use O_NONBLOCK so the test never depends on a timer wakeup. */
static int test_pipe(void) {
    static u32 fds[2];
    static unsigned char buffer[64];
    /* Must cover the full 2*capacity request: valid_user_range() checks every
     * byte, so a 4096-byte array made this test depend on adjacent BSS pages. */
    static unsigned char fill[8192];
    int all_ok = 1;
    int ok;

    ok = sys3(SYS_PIPE2, (u64)fds, O_NONBLOCK, 0) == 0 &&
         fds[0] >= 3 && fds[1] >= 3;
    report("pipe2-basic", ok);
    if (!ok) return 0;

    ok = (sys3(SYS_FCNTL, fds[0], F_GETFL, 0) & O_NONBLOCK) != 0;
    report("pipe2-flags", ok);
    if (!ok) all_ok = 0;

    report("pipe2-empty-eagain",
           sys3(SYS_READ, fds[0], (u64)buffer, 4) == -EAGAIN);

    sys3(SYS_WRITE, fds[1], (u64)"pipe", 4);
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = '\0';
    ok = sys3(SYS_READ, fds[0], (u64)buffer, 4) == 4 &&
         equal((const char*)buffer, "pipe", 4);
    report("pipe2-data", ok);
    if (!ok) all_ok = 0;

    i64 reader = sys3(SYS_DUP, fds[0], 0, 0);
    sys3(SYS_CLOSE, fds[0], 0, 0);
    sys3(SYS_WRITE, fds[1], (u64)"XY", 2);
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = '\0';
    ok = reader >= 3 && sys3(SYS_READ, reader, (u64)buffer, 2) == 2 &&
         equal((const char*)buffer, "XY", 2);
    report("pipe2-dup", ok);
    if (!ok) all_ok = 0;

    const i64 wrote = sys3(SYS_WRITE, fds[1], (u64)fill, sizeof(fill));
    report("pipe2-partial-write", wrote > 0 && wrote < (i64)sizeof(fill));
    report("pipe2-full-eagain", sys3(SYS_WRITE, fds[1], (u64)fill, 1) == -EAGAIN);

    sys3(SYS_CLOSE, fds[1], 0, 0);
    /* Drain the ring; only then does a pipe with no writers report EOF. */
    i64 count;
    do {
        count = sys3(SYS_READ, reader, (u64)buffer, sizeof(buffer));
    } while (count > 0);
    report("pipe2-eof", count == 0);
    sys3(SYS_CLOSE, reader, 0, 0);

    report("pipe2-badflags", sys3(SYS_PIPE2, (u64)fds, 4, 0) == -EINVAL);
    return all_ok;
}

/* BusyBox vi waits for keys with poll(0).  The Linux dispatcher used to return
 * -ENOSYS for syscall 7, which made vi print "poll: Function not implemented"
 * and never sleep. */
static int test_poll(void) {
    struct PollFd item;
    int all_ok = 1;
    int ok;

    const i64 fd = sys3(SYS_OPEN, (u64)"/README.txt", O_RDONLY, 0);
    item.fd = (int)fd;
    item.events = POLLIN;
    item.revents = 0x7fff;
    ok = fd >= 3 && sys3(SYS_POLL, (u64)&item, 1, 0) == 1 &&
         (item.revents & POLLIN) != 0;
    report("poll-regular-file", ok);
    if (!ok) all_ok = 0;
    if (fd >= 3) sys3(SYS_CLOSE, (u64)fd, 0, 0);

    item.fd = -1;
    item.events = POLLIN;
    item.revents = 0;
    ok = sys3(SYS_POLL, (u64)&item, 1, 0) == 1 && item.revents == POLLNVAL;
    report("poll-bad-fd", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_POLL, 0, 1, 0) == -EFAULT;
    report("poll-badptr", ok);
    if (!ok) all_ok = 0;

    static u32 pipe_fds[2];
    if (sys3(SYS_PIPE2, (u64)pipe_fds, O_NONBLOCK, 0) != 0) {
        report("poll-pipe-setup", 0);
        return 0;
    }
    report("poll-pipe-setup", 1);
    item.fd = (int)pipe_fds[0];
    item.events = POLLIN;
    item.revents = 0x7fff;
    ok = sys3(SYS_POLL, (u64)&item, 1, 0) == 0 && item.revents == 0;
    report("poll-empty-timeout-zero", ok);
    if (!ok) all_ok = 0;

    sys3(SYS_WRITE, pipe_fds[1], (u64)"P", 1);
    item.revents = 0;
    ok = sys3(SYS_POLL, (u64)&item, 1, 0) == 1 &&
         (item.revents & POLLIN) != 0;
    report("poll-pipe-ready", ok);
    if (!ok) all_ok = 0;

    sys3(SYS_CLOSE, pipe_fds[0], 0, 0);
    sys3(SYS_CLOSE, pipe_fds[1], 0, 0);
    return all_ok;
}

/* BusyBox vi commits a file with write() followed by ftruncate().  Missing
 * syscall 77 logged an unsupported-syscall warning and left stale bytes when
 * the new file was shorter than the old one. */
static int test_ftruncate(void) {
    static unsigned char buffer[16];
    int all_ok = 1;
    int ok;

    const i64 fd = sys3(SYS_OPEN, (u64)"/mnt/ftruncate-test",
                        O_RDWR | O_CREAT | O_TRUNC, 0644);
    ok = fd >= 3;
    report("ftruncate-open", ok);
    if (!ok) return 0;

    ok = sys3(SYS_WRITE, (u64)fd, (u64)"abcdef", 6) == 6 &&
         sys3(SYS_FTRUNCATE, (u64)fd, 3, 0) == 0 &&
         sys3(SYS_LSEEK, (u64)fd, 0, 0) == 0;
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = 0x7f;
    ok = ok && sys3(SYS_READ, (u64)fd, (u64)buffer, sizeof(buffer)) == 3 &&
         equal((const char*)buffer, "abc", 3) && buffer[3] == 0x7f;
    report("ftruncate-shrink", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_FTRUNCATE, (u64)fd, 5, 0) == 0 &&
         sys3(SYS_LSEEK, (u64)fd, 0, 0) == 0;
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = 0x7f;
    ok = ok && sys3(SYS_READ, (u64)fd, (u64)buffer, sizeof(buffer)) == 5 &&
         equal((const char*)buffer, "abc", 3) && buffer[3] == 0 &&
         buffer[4] == 0 && buffer[5] == 0x7f;
    report("ftruncate-grow", ok);
    if (!ok) all_ok = 0;

    report("ftruncate-badfd",
           sys3(SYS_FTRUNCATE, (u64)-1, 0, 0) == -EBADF);

    const i64 rofd = sys3(SYS_OPEN, (u64)"/README.txt", O_RDONLY, 0);
    report("ftruncate-readonly",
           rofd >= 3 && sys3(SYS_FTRUNCATE, (u64)rofd, 0, 0) == -EINVAL);
    if (rofd >= 3) sys3(SYS_CLOSE, (u64)rofd, 0, 0);

    sys3(SYS_CLOSE, (u64)fd, 0, 0);
    sys3(SYS_UNLINK, (u64)"/mnt/ftruncate-test", 0, 0);
    return all_ok;
}

/* Static glibc (and the in-guest GNU as) calls getcwd during startup.  The
 * Linux dispatcher must return errno values from the same VFS cwd as the
 * native syscall instead of -ENOSYS. */
static int test_getcwd(void) {
    char buffer[8];
    for (u64 i = 0; i < sizeof(buffer); ++i) buffer[i] = 'x';
    const i64 length = sys2(SYS_GETCWD, (u64)buffer, sizeof(buffer));
    int ok = length == 1 && buffer[0] == '/' && buffer[1] == '\0' &&
             buffer[2] == 'x';
    report("getcwd-basic", ok);
    int all_ok = ok;

    buffer[0] = 'x';
    ok = sys2(SYS_GETCWD, (u64)buffer, 1) == -ERANGE && buffer[0] == 'x';
    report("getcwd-small-buffer", ok);
    if (!ok) all_ok = 0;

    ok = sys2(SYS_GETCWD, 0, sizeof(buffer)) == -EFAULT;
    report("getcwd-badptr", ok);
    if (!ok) all_ok = 0;

    ok = sys2(SYS_GETCWD, (u64)buffer, 0) == -EINVAL;
    report("getcwd-zero-size", ok);
    if (!ok) all_ok = 0;
    return all_ok;
}

/* BusyBox ash calls getcwd(79), getppid(110) and prctl(157) before it can run
 * any command.  They used to be -ENOSYS, so `busybox sh` printed syscall
 * warnings and could not execute even builtins. */
static int test_shell_syscalls(void) {
    static char buffer[16];
    static char name[16];
    int all_ok = 1;
    int ok;

    ok = sys3(SYS_GETCWD64, (u64)buffer, sizeof(buffer), 0) == 1 &&
         equal(buffer, "/", 2);
    report("getcwd64-basic", ok);
    if (!ok) all_ok = 0;

    ok = sys3(SYS_GETPPID, 0, 0, 0) == sys3(SYS_GETPID, 0, 0, 0);
    report("getppid-parent", ok);
    if (!ok) all_ok = 0;

    for (u64 i = 0; i < sizeof(name); ++i) name[i] = 'z';
    ok = sys4(SYS_PRCTL, 15, (u64)"shell-probe", 0, 0) == 0 &&
         sys4(SYS_PRCTL, 16, (u64)name, 0, 0) == 0 &&
         equal(name, "shell-probe", 11) && name[15] == '\0';
    report("prctl-name-roundtrip", ok);
    if (!ok) all_ok = 0;

    report("prctl-unknown-option",
           sys4(SYS_PRCTL, 0x7fffffff, 0, 0, 0) == -EINVAL);
    return all_ok;
}

/* With the kernel in the higher half, anonymous mappings come from the upper
 * part of the canonical low half (~126 TiB).  Check that mmap returns an
 * address there and that both ends of a mapping are really usable. */
static int test_high_mmap(void) {
    const u64 length = 8 * 1024 * 1024;
    const i64 address = syscall6(SYS_MMAP, 0, length, 3, 0x22, (u64)-1, 0);
    int ok = address >= 0 && (u64)address >= 0x0000004000000000ull;
    report("mmap-upper-half-address", ok);
    if (!ok) return 0;

    volatile u64* first = (volatile u64*)(u64)address;
    volatile u64* last = (volatile u64*)((u64)address + length - 8);
    *first = 0x123456789abcdef0ull;
    *last = 0xfedcba9876543210ull;
    ok = *first == 0x123456789abcdef0ull && *last == 0xfedcba9876543210ull;
    report("mmap-upper-half-access", ok);
    const int unmapped = sys3(SYS_MUNMAP, (u64)address, length, 0) == 0;
    report("munmap-upper-half", unmapped);
    return ok && unmapped;
}

/* tty::write passes stdout through log::write(); that used to call
 * console::puts() and scan for a NUL, so a non-terminated user buffer could
 * fault at the unmapped page just above the initial stack. */
static int test_write(void) {
    static const char raw[] = {'r', 'a', 'w', '-', 'n', 'o', 'n', 'u', 'l', '\n'};
    const i64 written = sys3(SYS_WRITE, 1, (u64)raw, sizeof(raw));
    const int ok = written == (i64)sizeof(raw);
    report("write-non-nul-buffer", ok);
    return ok;
}

__attribute__((noreturn)) void _start(void) {
    int ok = test_getrandom();
    ok &= test_openat();
    ok &= test_procfs();
    ok &= test_fs_ops();
    ok &= test_fd_ops();
    ok &= test_pipe();
    ok &= test_poll();
    ok &= test_ftruncate();
    ok &= test_getcwd();
    ok &= test_shell_syscalls();
    ok &= test_high_mmap();
    ok &= test_write();
    print(ok ? "abi-hardening-ok\n" : "abi-hardening-FAIL\n");
    sys3(SYS_EXIT_GROUP, ok ? 0 : 1, 0, 0);
    __builtin_unreachable();
}

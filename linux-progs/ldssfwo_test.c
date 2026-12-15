/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/*
 * LSSFWO regression test for LDSSFWO (Linux Drivers Sub-System For WnkaOS).
 *
 * The first port is the drivers/char/mem.c subset: /dev/null and /dev/zero
 * with Linux file_operations semantics.  This program checks the four
 * LDSSFWO_* discovery syscalls plus normal Linux open/read/write/lseek/ioctl/
 * close on the two parallel /dev/ldssfwo* nodes.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#define SYS_LDSSFWO_INFO  1100
#define SYS_LDSSFWO_LIST  1101
#define SYS_LDSSFWO_OPEN  1102
#define SYS_LDSSFWO_IOCTL 1103

#define EFAULT 14
#define ENODEV 19
#define ENOTTY 25

#define LDSSFWO_NAME_MAX 32

struct LdssfwoInfo {
    uint32_t version;
    uint32_t driver_count;
    uint32_t max_drivers;
    uint32_t flags;
};

struct LdssfwoDriverInfo {
    char name[LDSSFWO_NAME_MAX];
    uint16_t major;
    uint16_t minor;
    uint16_t flags;
    uint16_t reserved;
    uint64_t capabilities;
};

_Static_assert(sizeof(struct LdssfwoInfo) == 16, "LDSSFWO info ABI changed");
_Static_assert(sizeof(struct LdssfwoDriverInfo) == 48,
               "LDSSFWO driver ABI changed");

static int failures;

static void report(const char* name, int ok) {
    printf("%s: %s\n", name, ok ? "ok" : "FAIL");
    if (!ok) ++failures;
}

static const struct LdssfwoDriverInfo* find_driver(
        const struct LdssfwoDriverInfo* list, int count, const char* name) {
    for (int i = 0; i < count; ++i) {
        if (strcmp(list[i].name, name) == 0) return &list[i];
    }
    return NULL;
}

int main(void) {
    struct LdssfwoInfo info;
    memset(&info, 0xa5, sizeof(info));
    errno = 0;
    long result = syscall(SYS_LDSSFWO_INFO, &info);
    report("ldssfwo-info-abi",
           result == 0 && info.version == 1 && info.driver_count >= 2 &&
           info.max_drivers >= 2);

    errno = 0;
    report("ldssfwo-info-badptr",
           syscall(SYS_LDSSFWO_INFO, (void*)0x1000) == -1 &&
           errno == EFAULT);

    struct LdssfwoDriverInfo list[4];
    memset(list, 0, sizeof(list));
    const int count = (int)syscall(SYS_LDSSFWO_LIST, list, 4);
    const struct LdssfwoDriverInfo* null_info =
        find_driver(list, count, "ldssfwo_null");
    const struct LdssfwoDriverInfo* zero_info =
        find_driver(list, count, "ldssfwo_zero");
    report("ldssfwo-list-drivers",
           count >= 2 && null_info != NULL && zero_info != NULL &&
           null_info->major == 1 && null_info->minor == 3 &&
           zero_info->major == 1 && zero_info->minor == 5 &&
           (null_info->capabilities & 0xb) == 0xb &&
           (zero_info->capabilities & 0xb) == 0xb);

    errno = 0;
    report("ldssfwo-open-badname",
           syscall(SYS_LDSSFWO_OPEN, "ldssfwo_missing", O_RDWR) == -1 &&
           errno == ENODEV);

    const int null_fd = open("/dev/ldssfwo0", O_RDWR);
    report("ldssfwo-dev-null-open", null_fd >= 0);
    if (null_fd >= 0) {
        const char text[] = "LDSSFWO-NULL-DISCARD";
        const ssize_t written = write(null_fd, text, sizeof(text));
        char buffer[16];
        memset(buffer, 0x5a, sizeof(buffer));
        const ssize_t read_bytes = read(null_fd, buffer, sizeof(buffer));
        report("ldssfwo-null-write-discard",
               written == (ssize_t)sizeof(text));
        report("ldssfwo-null-read-eof", read_bytes == 0);
        report("ldssfwo-null-lseek", lseek(null_fd, 99, SEEK_SET) == 0);
        errno = 0;
        report("ldssfwo-null-ioctl",
               ioctl(null_fd, 0x1234) == -1 && errno == ENOTTY);
        report("ldssfwo-null-close", close(null_fd) == 0);
    }

    const int zero_fd = (int)syscall(SYS_LDSSFWO_OPEN, "ldssfwo_zero", O_RDWR);
    report("ldssfwo-sys-open-zero", zero_fd >= 0);
    if (zero_fd >= 0) {
        unsigned char buffer[16];
        memset(buffer, 0xaa, sizeof(buffer));
        const ssize_t read_bytes = read(zero_fd, buffer, sizeof(buffer));
        int all_zero = 1;
        for (size_t i = 0; i < sizeof(buffer); ++i) {
            if (buffer[i] != 0) all_zero = 0;
        }
        report("ldssfwo-zero-read", read_bytes == 16 && all_zero);

        const char text[] = "discard-me";
        report("ldssfwo-zero-write-discard",
               write(zero_fd, text, sizeof(text)) == (ssize_t)sizeof(text));
        report("ldssfwo-zero-lseek", lseek(zero_fd, 7, SEEK_SET) == 7);
        errno = 0;
        report("ldssfwo-zero-ioctl",
               syscall(SYS_LDSSFWO_IOCTL, zero_fd, 0x1234, 0) == -1 &&
               errno == ENOTTY);
        report("ldssfwo-zero-close", close(zero_fd) == 0);
    }

    errno = 0;
    report("ldssfwo-close-badfd", close(1000) == -1 && errno == EBADF);

    printf("LDSSFWO-OK null=%d zero=%d\n", null_fd, zero_fd);
    return failures == 0 ? 0 : 1;
}

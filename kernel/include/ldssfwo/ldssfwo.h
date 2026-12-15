/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// LDSSFWO = Linux Drivers Sub-System For WnkaOS.
//
// This is a kernel-side driver framework with Linux-style `file_operations`
// semantics.  It is deliberately separate from KmodD (the WKMOD boot-module
// loader) and from LSSFWO (the glibc syscall ABI).  A registered LDSSFWO
// driver can be reached through the normal Linux open/read/write/ioctl/
// lseek/close syscalls via /dev, plus the explicit LDSSFWO_* syscalls for
// discovery and opening a driver by name.
namespace ldssfwo {

constexpr u32 ABI_VERSION = 1;
constexpr usize DRIVER_NAME_MAX = 32;
constexpr usize MAX_DRIVERS = 8;
constexpr usize MAX_FILES = 32;
constexpr const char* DEFAULT_DEVICE_PATH = "/dev/ldssfwo0";
constexpr const char* ZERO_DEVICE_PATH = "/dev/ldssfwo1";
constexpr const char* NULL_DRIVER_NAME = "ldssfwo_null";
constexpr const char* ZERO_DRIVER_NAME = "ldssfwo_zero";
constexpr const char* RTC_DEVICE_PATH = "/dev/ldssfwo2";
constexpr const char* FB_DEVICE_PATH = "/dev/fb0";
constexpr const char* RTC_DRIVER_NAME = "ldssfwo_rtc";
constexpr const char* FB_DRIVER_NAME = "ldssfwo_fb0";

// Linux errno values used by the driver framework.  Positive values are
// never returned by a driver operation; success is zero or a byte count.
constexpr int EIO = 5;
constexpr int EBADF = 9;
constexpr int ENOMEM = 12;
constexpr int EFAULT = 14;
constexpr int ENODEV = 19;
constexpr int EINVAL = 22;
constexpr int ENOTTY = 25;
constexpr int ESPIPE = 29;
constexpr int ENOSYS = 38;

// Linux _IOC encoding: dir<<30 | size<<16 | type<<8 | nr.
constexpr u64 IOC_NRBITS = 8;
constexpr u64 IOC_TYPEBITS = 8;
constexpr u64 IOC_SIZEBITS = 14;
constexpr u64 IOC_NRSHIFT = 0;
constexpr u64 IOC_TYPESHIFT = IOC_NRSHIFT + IOC_NRBITS;
constexpr u64 IOC_SIZESHIFT = IOC_TYPESHIFT + IOC_TYPEBITS;
constexpr u64 IOC_DIRSHIFT = IOC_SIZESHIFT + IOC_SIZEBITS;
constexpr u64 IOC_NONE = 0;
constexpr u64 IOC_WRITE = 1;
constexpr u64 IOC_READ = 2;

constexpr u64 ioc(u64 direction, u64 type, u64 nr, u64 size) {
    return (direction << IOC_DIRSHIFT) | (size << IOC_SIZESHIFT) |
           (type << IOC_TYPESHIFT) | (nr << IOC_NRSHIFT);
}
constexpr u64 ioc_none(u64 type, u64 nr) { return ioc(IOC_NONE, type, nr, 0); }
constexpr u64 ioc_read(u64 type, u64 nr, u64 size) {
    return ioc(IOC_READ, type, nr, size);
}
constexpr u64 ioc_write(u64 type, u64 nr, u64 size) {
    return ioc(IOC_WRITE, type, nr, size);
}
constexpr u64 ioc_size(u64 request) {
    return (request >> IOC_SIZESHIFT) & ((1ull << IOC_SIZEBITS) - 1);
}

// An open file owned by an LDSSFWO driver.  The syscall layer stores one of
// these in the OpenFile description, so dup()/dup2() share `offset` and
// close() releases it exactly once through the close hook.
struct File {
    const struct Driver* driver;
    void* private_data;
    u64 offset;
    int flags;
};

// Linux-like file_operations.  Every callback returns 0, a byte count, or a
// negative errno.  Optional callbacks report -ENOSYS/-ENOTTY when absent.
struct FileOperations {
    int (*open)(File* file);
    int (*release)(File* file);
    i64 (*read)(File* file, u8* buffer, usize length);
    i64 (*write)(File* file, const u8* buffer, usize length);
    i64 (*ioctl)(File* file, u64 request, u64 argument);
    i64 (*lseek)(File* file, i64 offset, int whence);
    i64 (*mmap)(File* file, u64 address, usize length, u64 offset, u64* out);
};

constexpr u32 DRIVER_FLAG_CHAR = 1u << 0;
constexpr u32 DRIVER_FLAG_SEEKABLE = 1u << 1;
constexpr u32 DRIVER_FLAG_MMAP = 1u << 2;

struct Driver {
    char name[DRIVER_NAME_MAX];
    u16 major;
    u16 minor;
    u32 flags;
    u32 reserved;
    const FileOperations* ops;
};

// ABI structs copied to user memory by the LDSSFWO_* discovery syscalls.
// Fixed-width fields keep the kernel and glibc layouts identical.
struct Info {
    u32 version;
    u32 driver_count;
    u32 max_drivers;
    u32 flags;
};

struct DriverInfo {
    char name[DRIVER_NAME_MAX];
    u16 major;
    u16 minor;
    u16 flags;
    u16 reserved;
    u64 capabilities;
};

// Registers the built-in drivers and publishes their /dev nodes.  Called once
// during kernel initialisation, before the shell.
void init();

bool register_driver(const Driver& driver);
usize driver_count();
Info info();
usize list(DriverInfo* entries, usize capacity);

// All operations validate that `file` is still an allocated LDSSFWO file.
i64 open(const char* name, int flags, File** out);
i64 close(File* file);
i64 read(File* file, u8* buffer, usize length);
i64 write(File* file, const u8* buffer, usize length);
i64 ioctl(File* file, u64 request, u64 argument);
i64 lseek(File* file, i64 offset, int whence);
i64 map(File* file, u64 address, usize length, u64 offset, u64* out);

// Used by the close hook in the fd table.  close() errors are ignored there;
// user-visible close() calls use the i64 form above.
void close_hook(void* file);

} // namespace ldssfwo

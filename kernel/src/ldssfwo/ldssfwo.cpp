/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "ldssfwo/ldssfwo.h"
#include "core/string.h"
#include "fs/vfs.h"

// Implemented in the driver translation units below.  Keeping registration
// explicit avoids relying on static constructors during early kernel boot.
namespace ldssfwo {
bool register_mem_drivers();
bool register_rtc_driver();
bool register_fb_driver();
}

namespace ldssfwo {
namespace {

Driver g_drivers[MAX_DRIVERS];
usize g_driver_count = 0;

File g_files[MAX_FILES];
bool g_file_used[MAX_FILES];

usize bounded_length(const char* text, usize capacity) {
    usize length = 0;
    while (length < capacity && text[length] != '\0') ++length;
    return length;
}

bool valid_file(const File* file) {
    if (file == nullptr) return false;
    for (const File& candidate : g_files) {
        if (&candidate == file) return g_file_used[&candidate - g_files];
    }
    return false;
}

File* allocate_file() {
    for (usize i = 0; i < MAX_FILES; ++i) {
        if (g_file_used[i]) continue;
        g_file_used[i] = true;
        memset(&g_files[i], 0, sizeof(g_files[i]));
        return &g_files[i];
    }
    return nullptr;
}

u64 capabilities_of(const Driver& driver) {
    u64 capabilities = 0;
    if (driver.ops != nullptr) {
        if (driver.ops->read != nullptr) capabilities |= 1ull << 0;
        if (driver.ops->write != nullptr) capabilities |= 1ull << 1;
        if (driver.ops->ioctl != nullptr) capabilities |= 1ull << 2;
        if (driver.ops->lseek != nullptr) capabilities |= 1ull << 3;
        if (driver.ops->mmap != nullptr) capabilities |= 1ull << 4;
    }
    return capabilities;
}

// The VFS node exists for listing and stat().  The syscall layer opens it
// through ldssfwo::open() instead of using these stub callbacks, because an
// LDSSFWO file needs per-descriptor state.
i64 unused_read(vfs::Node*, u8*, usize) { return -ENODEV; }
i64 unused_write(vfs::Node*, const u8*, usize) { return -ENODEV; }
i64 unused_ioctl(vfs::Node*, u64, u64) { return -ENOTTY; }
const vfs::DeviceOps g_device_ops{unused_read, unused_write, unused_ioctl};

} // namespace

bool register_driver(const Driver& driver) {
    if (driver.name[0] == '\0' || driver.ops == nullptr) return false;
    if (bounded_length(driver.name, DRIVER_NAME_MAX) >= DRIVER_NAME_MAX) {
        return false;
    }

    for (usize i = 0; i < g_driver_count; ++i) {
        if (strcmp(g_drivers[i].name, driver.name) == 0) {
            g_drivers[i] = driver;
            return true;
        }
    }
    if (g_driver_count >= MAX_DRIVERS) return false;
    g_drivers[g_driver_count++] = driver;
    return true;
}

usize driver_count() { return g_driver_count; }

Info info() {
    Info result;
    result.version = ABI_VERSION;
    result.driver_count = static_cast<u32>(g_driver_count);
    result.max_drivers = static_cast<u32>(MAX_DRIVERS);
    result.flags = 0;
    return result;
}

usize list(DriverInfo* entries, usize capacity) {
    if (entries == nullptr) return 0;
    const usize count = capacity < g_driver_count ? capacity : g_driver_count;
    for (usize i = 0; i < count; ++i) {
        const Driver& source = g_drivers[i];
        DriverInfo& entry = entries[i];
        memset(&entry, 0, sizeof(entry));
        const usize length = bounded_length(source.name, DRIVER_NAME_MAX - 1);
        memcpy(entry.name, source.name, length + 1);
        entry.major = source.major;
        entry.minor = source.minor;
        entry.flags = static_cast<u16>(source.flags);
        entry.capabilities = capabilities_of(source);
    }
    return count;
}

i64 open(const char* name, int flags, File** out) {
    if (name == nullptr || out == nullptr) return -EFAULT;
    *out = nullptr;
    if ((flags & 3) > 2 || (flags & ~(3 | 0x800)) != 0) return -EINVAL;

    const Driver* driver = nullptr;
    for (usize i = 0; i < g_driver_count; ++i) {
        if (strcmp(g_drivers[i].name, name) == 0) {
            driver = &g_drivers[i];
            break;
        }
    }
    if (driver == nullptr) return -ENODEV;

    File* file = allocate_file();
    if (file == nullptr) return -ENOMEM;
    file->driver = driver;
    file->flags = flags;
    if (driver->ops->open != nullptr) {
        const int result = driver->ops->open(file);
        if (result != 0) {
            file->driver = nullptr;
            file->private_data = nullptr;
            file->offset = 0;
            file->flags = 0;
            for (usize i = 0; i < MAX_FILES; ++i) {
                if (&g_files[i] == file) g_file_used[i] = false;
            }
            return result < 0 ? result : -EIO;
        }
    }
    *out = file;
    return 0;
}

i64 close(File* file) {
    if (!valid_file(file)) return -EBADF;
    const Driver* driver = file->driver;
    int result = 0;
    if (driver != nullptr && driver->ops->release != nullptr) {
        result = driver->ops->release(file);
    }
    memset(file, 0, sizeof(*file));
    for (usize i = 0; i < MAX_FILES; ++i) {
        if (&g_files[i] == file) g_file_used[i] = false;
    }
    return result < 0 ? result : 0;
}

i64 read(File* file, u8* buffer, usize length) {
    if (!valid_file(file)) return -EBADF;
    if (file->driver->ops->read == nullptr) return -ENOSYS;
    return file->driver->ops->read(file, buffer, length);
}

i64 write(File* file, const u8* buffer, usize length) {
    if (!valid_file(file)) return -EBADF;
    if (file->driver->ops->write == nullptr) return -ENOSYS;
    return file->driver->ops->write(file, buffer, length);
}

i64 ioctl(File* file, u64 request, u64 argument) {
    if (!valid_file(file)) return -EBADF;
    if (file->driver->ops->ioctl == nullptr) return -ENOTTY;
    return file->driver->ops->ioctl(file, request, argument);
}

i64 lseek(File* file, i64 offset, int whence) {
    if (!valid_file(file)) return -EBADF;
    if (file->driver->ops->lseek == nullptr) return -ENOSYS;
    return file->driver->ops->lseek(file, offset, whence);
}

i64 map(File* file, u64 address, usize length, u64 offset, u64* out) {
    if (!valid_file(file)) return -EBADF;
    if (file->driver->ops->mmap == nullptr) return -ENOSYS;
    return file->driver->ops->mmap(file, address, length, offset, out);
}

void close_hook(void* file) { (void)close(static_cast<File*>(file)); }

void init() {
    register_mem_drivers();
    register_rtc_driver();
    register_fb_driver();
    // These definitions survive root switches just like the existing shims.
    vfs::add_device(DEFAULT_DEVICE_PATH, g_device_ops);
    vfs::add_device(ZERO_DEVICE_PATH, g_device_ops);
    vfs::add_device(RTC_DEVICE_PATH, g_device_ops);
    vfs::add_device(FB_DEVICE_PATH, g_device_ops);
}

} // namespace ldssfwo

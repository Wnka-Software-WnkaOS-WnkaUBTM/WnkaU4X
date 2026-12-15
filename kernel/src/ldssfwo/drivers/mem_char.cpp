/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "ldssfwo/ldssfwo.h"
#include "core/string.h"

namespace ldssfwo {
namespace {

// Subset of Linux drivers/char/mem.c: /dev/null and /dev/zero.  This keeps
// Linux file_operations semantics and major/minor numbers but uses the native
// WKernelU4X kernel API.  A null File state is intentional: neither device has
// per-open state, just like the Linux implementations.
i64 null_read(File*, u8*, usize) { return 0; }

i64 null_write(File*, const u8*, usize length) {
    return static_cast<i64>(length);
}

i64 null_ioctl(File*, u64, u64) { return -ENOTTY; }

i64 null_lseek(File*, i64, int whence) {
    switch (whence) {
        case 0: // SEEK_SET
        case 1: // SEEK_CUR
        case 2: // SEEK_END
            return 0;
        default:
            return -EINVAL;
    }
}

i64 zero_read(File*, u8* buffer, usize length) {
    if (buffer == nullptr) return -EFAULT;
    memset(buffer, 0, length);
    return static_cast<i64>(length);
}

i64 zero_write(File*, const u8*, usize length) {
    return static_cast<i64>(length);
}

i64 zero_ioctl(File*, u64, u64) { return -ENOTTY; }

i64 zero_lseek(File* file, i64 offset, int whence) {
    i64 base = 0;
    switch (whence) {
        case 0: base = 0; break;                              // SEEK_SET
        case 1: base = static_cast<i64>(file->offset); break; // SEEK_CUR
        case 2: return 0;                                     // SEEK_END
        default: return -EINVAL;
    }
    const i64 result = base + offset;
    if (result < 0) return -EINVAL;
    file->offset = static_cast<u64>(result);
    return result;
}

// Linux open/release are no-ops for both devices.  Returning NULL is not an
// error here: the LDSSFWO core only passes private_data back to the callbacks.
int device_open(File* file) {
    file->private_data = nullptr;
    return 0;
}
int device_release(File*) { return 0; }

const FileOperations null_ops{device_open, device_release, null_read,
                              null_write, null_ioctl, null_lseek, nullptr};
const FileOperations zero_ops{device_open, device_release, zero_read,
                              zero_write, zero_ioctl, zero_lseek, nullptr};

const Driver null_driver{"ldssfwo_null", 1, 3, DRIVER_FLAG_CHAR, 0, &null_ops};
const Driver zero_driver{"ldssfwo_zero", 1, 5,
                         DRIVER_FLAG_CHAR | DRIVER_FLAG_SEEKABLE, 0, &zero_ops};

} // namespace

bool register_mem_drivers() {
    return register_driver(null_driver) && register_driver(zero_driver);
}

} // namespace ldssfwo

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "ldssfwo/ldssfwo.h"
#include "arch/paging.h"
#include "core/string.h"
#include "gfx/framebuffer.h"
#include "user/user.h"

namespace ldssfwo {
namespace {

// Linux UAPI layouts from <linux/fb.h>.  They are reproduced here so the
// kernel side stays free of Linux headers while preserving the glibc ABI.
struct FbBitfield {
    u32 offset;
    u32 length;
    u32 msb_right;
};

struct FbVarScreeninfo {
    u32 xres, yres, xres_virtual, yres_virtual, xoffset, yoffset;
    u32 bits_per_pixel, grayscale;
    FbBitfield red, green, blue, transp;
    u32 nonstd, activate, height, width, accel_flags;
    u32 pixclock, left_margin, right_margin, upper_margin, lower_margin;
    u32 hsync_len, vsync_len, sync, vmode, rotate, colorspace;
    u32 reserved[4];
};
static_assert(sizeof(FbVarScreeninfo) == 160);

struct FbFixScreeninfo {
    char id[16];
    u64 smem_start;
    u32 smem_len, type, type_aux, visual;
    u16 xpanstep, ypanstep, ywrapstep;
    u32 line_length;
    u64 mmio_start;
    u32 mmio_len, accel;
    u16 capabilities;
    u16 reserved[2];
};
static_assert(sizeof(FbFixScreeninfo) == 80);

constexpr u64 FBIOGET_VSCREENINFO = 0x4600;
constexpr u64 FBIOPUT_VSCREENINFO = 0x4601;
constexpr u64 FBIOGET_FSCREENINFO = 0x4602;
constexpr u64 FBIOBLANK = 0x4611;
constexpr u32 FB_TYPE_PACKED_PIXELS = 0;
constexpr u32 FB_VISUAL_TRUECOLOR = 2;
constexpr u64 PAGE_MASK_U64 = ~static_cast<u64>(4095);

int device_open(File* file) {
    if (!gfx::framebuffer::available()) return -ENODEV;
    file->private_data = nullptr;
    return 0;
}
int device_release(File*) { return 0; }

bool fb_range(u64 offset, usize length, u64 size) {
    return offset <= size && static_cast<u64>(length) <= size - offset;
}

i64 device_read(File* file, u8* buffer, usize length) {
    if (buffer == nullptr || !gfx::framebuffer::available()) return -EFAULT;
    const auto info = gfx::framebuffer::info();
    if (file->offset >= info.size_bytes) return 0;

    // Linux framebuffer reads stop at the end of the screen instead of
    // failing when the requested count crosses it.
    const u64 remaining = info.size_bytes - file->offset;
    const usize count = static_cast<usize>(length < remaining ? length : remaining);
    if (count == 0) return 0;

    const u64 address = info.phys_base + file->offset;
    if (!paging::is_mapped(address) ||
        !paging::is_mapped(address + count - 1)) {
        return -ENODEV;
    }
    memcpy(buffer, reinterpret_cast<const void*>(address), count);
    file->offset += count;
    return static_cast<i64>(count);
}

i64 device_write(File* file, const u8* buffer, usize length) {
    if (buffer == nullptr || !gfx::framebuffer::available()) return -EFAULT;
    const auto info = gfx::framebuffer::info();
    if (file->offset >= info.size_bytes) return 0;

    const u64 remaining = info.size_bytes - file->offset;
    const usize count = static_cast<usize>(length < remaining ? length : remaining);
    if (count == 0) return 0;

    const u64 address = info.phys_base + file->offset;
    if (!paging::is_mapped(address) ||
        !paging::is_mapped(address + count - 1)) {
        return -ENODEV;
    }
    memcpy(reinterpret_cast<void*>(address), buffer, count);
    file->offset += count;
    return static_cast<i64>(count);
}

i64 device_lseek(File* file, i64 offset, int whence) {
    if (!gfx::framebuffer::available()) return -ENODEV;
    const i64 size = static_cast<i64>(gfx::framebuffer::info().size_bytes);

    i64 base = 0;
    switch (whence) {
        case 0: base = 0; break;                              // SEEK_SET
        case 1: base = static_cast<i64>(file->offset); break; // SEEK_CUR
        case 2: base = size; break;                           // SEEK_END
        default: return -EINVAL;
    }
    const i64 result = base + offset;
    if (result < 0 || result > size) return -EINVAL;
    file->offset = static_cast<u64>(result);
    return result;
}

void fill_var(FbVarScreeninfo& var) {
    const auto info = gfx::framebuffer::info();
    memset(&var, 0, sizeof(var));
    var.xres = info.width;
    var.yres = info.height;
    var.xres_virtual = info.stride;
    var.yres_virtual = info.height;
    var.bits_per_pixel = 32;

    // UEFI pixel formats 0/1 are the two 32-bit BGRA/RGBA byte orders.
    const bool bgr = info.pixel_format == 1;
    var.red.offset = bgr ? 0 : 16;
    var.green.offset = 8;
    var.blue.offset = bgr ? 16 : 0;
    var.red.length = 8;
    var.green.length = 8;
    var.blue.length = 8;
    var.transp.offset = 24;
    var.transp.length = 8;
}

void fill_fix(FbFixScreeninfo& fix) {
    const auto info = gfx::framebuffer::info();
    memset(&fix, 0, sizeof(fix));
    memcpy(fix.id, "WNKA-U4X FB", 11);
    fix.smem_start = info.phys_base;
    fix.smem_len = static_cast<u32>(info.size_bytes);
    fix.type = FB_TYPE_PACKED_PIXELS;
    fix.visual = FB_VISUAL_TRUECOLOR;
    fix.line_length = info.stride * 4;
}

i64 device_ioctl(File*, u64 request, u64 argument) {
    if (!gfx::framebuffer::available()) return -ENODEV;
    switch (request) {
        case FBIOGET_VSCREENINFO: {
            if (!user::valid_user_range(argument, sizeof(FbVarScreeninfo))) {
                return -EFAULT;
            }
            FbVarScreeninfo var;
            fill_var(var);
            memcpy(reinterpret_cast<void*>(argument), &var, sizeof(var));
            return 0;
        }
        case FBIOGET_FSCREENINFO: {
            if (!user::valid_user_range(argument, sizeof(FbFixScreeninfo))) {
                return -EFAULT;
            }
            FbFixScreeninfo fix;
            fill_fix(fix);
            memcpy(reinterpret_cast<void*>(argument), &fix, sizeof(fix));
            return 0;
        }
        case FBIOPUT_VSCREENINFO:
            return -EINVAL; // GOP geometry is fixed after handoff.
        case FBIOBLANK:
            return 0;       // No blanking state on the console-owned FB.
        default:
            return -ENOTTY;
    }
}

// Linux mmap() on /dev/fb0 returns a mapping of the framebuffer.  The kernel
// already owns a WC mapping and user::map_framebuffer() installs a stable
// user mapping in the current process page tables.
i64 device_map(File*, u64 address, usize length, u64 offset, u64* out) {
    if (out == nullptr) return -EFAULT;
    if (address != 0 || (offset & ~PAGE_MASK_U64) != 0) return -EINVAL;
    if (!gfx::framebuffer::available()) return -ENODEV;
    const auto info = gfx::framebuffer::info();
    if (!fb_range(offset, length, info.size_bytes)) return -EINVAL;

    u64 mapped = 0;
    if (!user::map_framebuffer(mapped)) return -ENODEV;
    *out = mapped + offset;
    return static_cast<i64>(*out);
}

const FileOperations fb_ops{device_open, device_release, device_read,
                            device_write, device_ioctl, device_lseek,
                            device_map};
const Driver fb_driver{"ldssfwo_fb0", 29, 0,
                       DRIVER_FLAG_CHAR | DRIVER_FLAG_SEEKABLE |
                           DRIVER_FLAG_MMAP,
                       0, &fb_ops};

} // namespace

bool register_fb_driver() { return register_driver(fb_driver); }

} // namespace ldssfwo

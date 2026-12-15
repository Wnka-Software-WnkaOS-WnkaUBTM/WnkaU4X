/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Raw-syscall regression test for the LSSFWO framebuffer ABI.
 *
 * SYS_FB_INFO (1000) reports the GOP geometry the console already owns, and
 * SYS_FB_MAP (1001) maps that physical memory into the caller's address space.
 * This program runs without libc so it checks the kernel ABI itself: invalid
 * pointers, metadata consistency, a stable mapping address and a real
 * write/read/restore cycle on the bottom-right pixel.
 *
 * Build: gcc -static -nostdlib -no-pie -ffreestanding -fno-builtin
 *             -fno-stack-protector -mstackrealign -Wl,-e,_start ...
 */
typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;

#define SYS_WRITE      1
#define SYS_EXIT_GROUP 231
#define SYS_FB_INFO    1000
#define SYS_FB_MAP     1001

#define EFAULT 14
#define ENODEV 19

struct FbInfo {
    u64 phys_base;
    u32 width;
    u32 height;
    u32 stride;
    u32 pixel_format;
    u64 size_bytes;
};
_Static_assert(sizeof(struct FbInfo) == 32, "LSSFWO FB ABI layout changed");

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

static void print(const char* text) {
    u64 length = 0;
    while (text[length] != '\0') ++length;
    sys3(SYS_WRITE, 1, (u64)text, length);
}

static void report(const char* name, int ok) {
    print(name);
    print(ok ? ": ok\n" : ": FAIL\n");
}

static u32 fb_read(u32* address) {
    u32 value;
    asm volatile("movl (%1), %0" : "=r"(value) : "r"(address) : "memory");
    return value;
}

static void fb_write(u32* address, u32 value) {
    asm volatile("movl %1, (%0)" : : "r"(address), "r"(value) : "memory");
}

__attribute__((noreturn)) void _start(void) {
    struct FbInfo info;
    for (u64 i = 0; i < sizeof(info); ++i) ((unsigned char*)&info)[i] = 0xa5;

    const i64 info_result = sys2(SYS_FB_INFO, (u64)&info, 0);
    const int metadata_ok =
        info_result == 0 && info.phys_base != 0 && info.width >= 640 &&
        info.height >= 400 && info.stride >= info.width &&
        info.pixel_format != 3 && info.size_bytes != 0 &&
        info.size_bytes == (u64)info.stride * info.height * 4;
    report("fb-info-metadata", metadata_ok);

    report("fb-info-badptr", sys2(SYS_FB_INFO, 0x1000, 0) == -ENODEV);

    if (!metadata_ok) {
        print("FBTEST-FAIL\n");
        sys3(SYS_EXIT_GROUP, 1, 0, 0);
        __builtin_unreachable();
    }

    u64 mapped = 0;
    const i64 map_result = sys2(SYS_FB_MAP, (u64)&mapped, 0);
    const int map_ok = map_result > 0 && mapped != 0 &&
                       (u64)map_result == mapped && (mapped & 3) == 0;
    report("fb-map-out", map_ok);

    u64 mapped_again = 0;
    report("fb-map-idempotent",
           sys2(SYS_FB_MAP, (u64)&mapped_again, 0) == (i64)mapped &&
           mapped_again == mapped);
    report("fb-map-badptr", sys2(SYS_FB_MAP, 0x1000, 0) == -EFAULT);

    int pixel_ok = 0;
    if (map_ok) {
        const u64 last = (u64)info.stride * (info.height - 1) + info.width - 1;
        if (last * 4 + 4 <= info.size_bytes) {
            u32* pixel = (u32*)(mapped + last * 4);
            const u32 original = fb_read(pixel);
            fb_write(pixel, 0x11223344u);
            const u32 written = fb_read(pixel);
            fb_write(pixel, original);
            const u32 restored = fb_read(pixel);
            pixel_ok = written == 0x11223344u && restored == original;
        }
    }
    report("fb-map-pixel-write", pixel_ok);

    const int ok = metadata_ok && map_ok && pixel_ok;
    print(ok ? "FBTEST-OK\n" : "FBTEST-FAIL\n");
    sys3(SYS_EXIT_GROUP, ok ? 0 : 1, 0, 0);
    __builtin_unreachable();
}

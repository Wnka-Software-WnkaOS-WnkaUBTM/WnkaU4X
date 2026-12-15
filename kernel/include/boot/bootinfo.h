/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace wnk {

// ABI shared with bootloader/src/main.rs.
constexpr u64 BOOTINFO_MAGIC   = 0x574E4B41424F4F54ULL; // "WNKABOOT"
constexpr u32 BOOTINFO_VERSION = 6;

constexpr u32 FLAG_FB_VALID          = 1u << 0;
constexpr u32 FLAG_UBTM_GFX          = 1u << 1;
constexpr u32 FLAG_KERNEL_OWNS_VIDEO = 1u << 2;
constexpr u32 FLAG_CMDLINE           = 1u << 3;

constexpr u32 PIXEL_RGB     = 0;
constexpr u32 PIXEL_BGR     = 1;
constexpr u32 PIXEL_UNKNOWN = 2;

constexpr u32 EFI_CONVENTIONAL_MEMORY = 7;

#pragma pack(push, 8)

struct FramebufferInfo {
    u64 base_address;
    u64 width;
    u64 height;
    u64 pixels_per_scan_line;
    u32 pixel_format;
    u32 _pad;
};
static_assert(sizeof(FramebufferInfo) == 40);

struct ModuleInfo {
    u64 address;
    u64 size;
    const u8* name_ptr;
    usize name_len;
    u32 kind;
    u32 flags;
};
static_assert(sizeof(ModuleInfo) == 40);

struct CpuHardwareInfo {
    u8 vendor[16];
    u8 brand[48];
    u64 features;
    u64 total_ram_mb;
};
static_assert(sizeof(CpuHardwareInfo) == 80);

struct BootStats {
    u64 tsc_start;
    u64 tsc_end;
    u8 boot_device_type;
    u8 _pad[3];
};
static_assert(sizeof(BootStats) == 24);

struct BootInfo {
    u64 magic;
    u32 version;
    u32 flags;
    FramebufferInfo framebuffer;
    const u8* memory_map;
    usize memory_map_size;
    usize descriptor_size;
    u64 rsdp;
    const void* boot_services;
    const ModuleInfo* modules;
    usize module_count;
    const u8* cmdline;
    usize cmdline_len;
    u32 monitor_hz;
    u32 _reserved;
    const CpuHardwareInfo* cpu_hw;
    const BootStats* stats;
    u64 initrd_addr;
    u64 initrd_size;
    // v4: optional second archive (installer), exposed at /installer.
    u64 initrd2_addr;
    u64 initrd2_size;
    // v5: SMBIOS entry point (physical, 0 when not reported) and an EDID blob
    // captured by the bootloader from the UEFI EDID protocol.
    u64 smbios_entry;
    u64 smbios_len;
    u32 edid_size;
    u8 edid[256];
    // v6: WnkaBTIN v4 SMP handoff block (physical address and byte size).
    u64 btin_addr;
    u64 btin_size;
};
static_assert(sizeof(BootInfo) == 480);

// Bootloaders older than this kernel may pass a shorter structure.  Copy only
// the bytes actually present: reading v5 EDID bytes from a v4 block used to
// walk past the bootloader's allocation.
constexpr usize bootinfo_size(u32 version) {
    if (version >= 6) return sizeof(BootInfo);
    if (version == 5) return __builtin_offsetof(BootInfo, btin_addr);
    if (version == 4) return __builtin_offsetof(BootInfo, smbios_entry);
    return 0;
}

// UEFI EFI_MEMORY_DESCRIPTOR; uefi-rs 0.28 encodes MemoryType as u32.
struct MemoryDescriptor {
    u32 ty;
    u32 _pad;
    u64 phys_start;
    u64 virt_start;
    u64 page_count;
    u64 att;
};
static_assert(sizeof(MemoryDescriptor) == 40);

#pragma pack(pop)

inline bool bootinfo_valid(const BootInfo* bi) {
    // v4 is still accepted for older bootloaders.  Newer fields are read
    // only when the reported version is high enough to contain them.
    return bi != nullptr && bi->magic == BOOTINFO_MAGIC &&
           bi->version >= 4 && bi->version <= BOOTINFO_VERSION;
}

} // namespace wnk

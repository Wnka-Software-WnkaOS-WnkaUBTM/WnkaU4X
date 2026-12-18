/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/sse.h"
#include "acpi/acpi.h"
#include "drivers/smbios.h"
#include "lvm/wnkalvm.h"
#include "drivers/apic.h"
#include "drivers/ioapic.h"
#include "drivers/thermal.h"
#include "drivers/edid.h"
#include "drivers/watchdog.h"
#include "drivers/usb.h"
#include "drivers/usb_transfer.h"
#include "sys/input.h"
#include "drivers/usb_xhci.h"
#include "drivers/usb_ehci.h"
#include "drivers/mouse.h"
#include "sysdev/sysdev.h"
#include "boot/bootinfo.h"
#include "smp/smp.h"
#include "console/console.h"
#include "arch/io.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "core/bootsplash.h"
#include "core/config.h"

#include "core/startup.h"
#include "core/users.h"
#include "mm/mm.h"
#include "arch/paging.h"
#include "console/serial.h"
#include "dev/devices.h"
#include "drivers/ahci.h"
#include "shell/shell.h"
#include "task/task.h"
#include "core/string.h"
#include "core/types.h"
#include "device/block.h"
#include "device/device.h"
#include "device/driver.h"
#include "device/pci.h"
#include "fs/initrd.h"
#include "fs/procfs.h"
#include "fs/vfs.h"
#include "ldssfwo/ldssfwo.h"
#include "module/kmodd.h"
#include "user/syscall.h"
#include "user/user.h"

extern "C" void (*__init_array_start[])();
extern "C" void (*__init_array_end[])();
// Set by the early trampoline when firmware had CR4.LA57 (5-level paging)
// enabled before the kernel switched to its own 4-level tables.
extern "C" u8 boot_la57_seen;

namespace {

wnk::BootInfo g_boot_info;
wnk::CpuHardwareInfo g_cpu_hw;
wnk::BootStats g_stats;

void run_static_constructors() {
    for (auto** p = __init_array_start; p != __init_array_end; ++p) {
        (*p)();
    }
}

void print_fixed(const u8* data, usize length) {
    if (data == nullptr) return;
    usize n = 0;
    while (n < length && data[n] != '\0') ++n;
    // One write keeps the log timestamp at the start of the field instead of
    // prepending it to every character.
    log::write(reinterpret_cast<const char*>(data), n);
}

struct InitrdContext {
    const char* prefix;
};

// The archive stores guest executables once under bin/ (so it stays below the
// bootloader's payload limit).  The historical root paths such as
// /linux-hello are aliases of the same read-only image data, not copies.
// Aliases are installed only after the whole archive is in the VFS: bin/tcc
// must not shadow the /tcc directory that holds TinyCC's runtime files.
struct RootAlias {
    char name[128];
    usize size;
    const u8* data;
};
RootAlias g_root_aliases[64];
usize g_root_alias_count = 0;

void queue_bin_root_alias(const char* name, usize size, const u8* data) {
    if (strncmp(name, "bin/", 4) != 0) return;
    const char* leaf = name + 4;
    const usize length = strlen(leaf);
    if (length == 0 || length >= sizeof(g_root_aliases[0].name) ||
        strchr(leaf, '/') != nullptr ||
        g_root_alias_count >= sizeof(g_root_aliases) / sizeof(g_root_aliases[0])) {
        return;
    }
    RootAlias& alias = g_root_aliases[g_root_alias_count++];
    memcpy(alias.name, leaf, length + 1);
    alias.size = size;
    alias.data = data;
}

void install_root_aliases() {
    for (usize i = 0; i < g_root_alias_count; ++i) {
        const RootAlias& alias = g_root_aliases[i];
        char path[160];
        const usize length = strlen(alias.name);
        path[0] = '/';
        memcpy(path + 1, alias.name, length + 1);
        if (vfs::resolve(path) == nullptr) {
            vfs::add_file(path, alias.size, alias.data);
        }
    }
    g_root_alias_count = 0;
}

static const char* normalize_tar_name(const char* name) {
    if (name == nullptr) return "";
    while (name[0] == '.' && (name[1] == '/' || name[1] == '\0')) {
        if (name[1] == '\0') return "";
        name += 2;
        while (*name == '/') ++name;
    }
    while (*name == '/') ++name;
    return name;
}

bool add_initrd_file(const initrd::FileEntry& file, void* context) {
    auto* ctx = static_cast<InitrdContext*>(context);
    const char* prefix = ctx != nullptr && ctx->prefix != nullptr ? ctx->prefix : "";
    const char* name = normalize_tar_name(file.name);
    if (name[0] == '\0') return true;
    if (prefix[0] == '\0') {
        if (file.is_directory) {
            vfs::create_directory(name);
        } else {
            vfs::add_file(name, file.size, file.data);
            queue_bin_root_alias(name, file.size, file.data);
        }
        return true;
    }

    char path[512];
    const usize prefix_len = strlen(prefix);
    const usize name_len = strlen(name);
    if (prefix_len + name_len + 1 > sizeof(path)) return true;
    memcpy(path, prefix, prefix_len);
    memcpy(path + prefix_len, name, name_len + 1);
    if (file.is_directory) vfs::create_directory(path);
    else vfs::add_file(path, file.size, file.data);
    return true;
}

void print_boot_info() {
    const wnk::BootInfo& bi = g_boot_info;

    log::printf("\n");
    log::printf("============================================\n");
    log::printf(" WKernelU4X kernel\n");
    log::printf("============================================\n");
    log::printf("BootInfo        : %p (v%u)\n", static_cast<const void*>(&bi), bi.version);
    log::printf("Paging          : own PML4 at 0x%llx, %llu 2 MiB pages\n",
                static_cast<unsigned long long>(paging::cr3()),
                static_cast<unsigned long long>(paging::mapped_large_pages()));
    log::printf("Flags           : 0x%08x%s%s%s%s\n", bi.flags,
                 (bi.flags & wnk::FLAG_FB_VALID) ? " fb" : "",
                 (bi.flags & wnk::FLAG_UBTM_GFX) ? " gfx" : "",
                 (bi.flags & wnk::FLAG_KERNEL_OWNS_VIDEO) ? " own-video" : "",
                 (bi.flags & wnk::FLAG_CMDLINE) ? " cmdline" : "");
    log::printf("RSDP            : 0x%llx\n", static_cast<unsigned long long>(bi.rsdp));
    log::printf("Memory map      : %p, %llu bytes, %llu bytes/entry\n",
                static_cast<const void*>(bi.memory_map),
                static_cast<unsigned long long>(bi.memory_map_size),
                static_cast<unsigned long long>(bi.descriptor_size));
    log::printf("Modules         : %llu\n", static_cast<unsigned long long>(bi.module_count));
    if (bi.cmdline != nullptr) {
        log::printf("Cmdline         : ");
        print_fixed(bi.cmdline, bi.cmdline_len);
        log::printf("\n");
    }
    if (bi.cpu_hw != nullptr) {
        log::printf("CPU vendor      : ");
        print_fixed(g_cpu_hw.vendor, sizeof(g_cpu_hw.vendor));
        log::printf("\nCPU brand       : ");
        print_fixed(g_cpu_hw.brand, sizeof(g_cpu_hw.brand));
        log::printf("\nRAM (convent.)  : %llu MiB\n",
                    static_cast<unsigned long long>(g_cpu_hw.total_ram_mb));
    }
    if (bi.stats != nullptr) {
        log::printf("TSC boot delta  : %llu cycles\n",
                    static_cast<unsigned long long>(g_stats.tsc_end - g_stats.tsc_start));
    }
    log::printf("SMP             : %s, %u online CPU(s)\n",
                smp::available() ? "enabled" : "single-core",
                smp::online_cpus());
    if ((bi.flags & wnk::FLAG_FB_VALID) != 0) {
        log::printf("Framebuffer     : %llux%llu, stride %llu, format %u, at 0x%llx\n",
                    static_cast<unsigned long long>(bi.framebuffer.width),
                    static_cast<unsigned long long>(bi.framebuffer.height),
                    static_cast<unsigned long long>(bi.framebuffer.pixels_per_scan_line),
                    bi.framebuffer.pixel_format,
                    static_cast<unsigned long long>(bi.framebuffer.base_address));
    }
    log::printf("\n");
}

} // namespace

namespace kernel {

const wnk::BootInfo& bootinfo() { return g_boot_info; }
const wnk::CpuHardwareInfo* cpu_hardware() { return &g_cpu_hw; }
const wnk::BootStats* boot_stats() { return &g_stats; }

} // namespace kernel

extern "C" WNK_NORETURN void _kernel_entry(wnk::BootInfo* raw) {
    serial::init();
    run_static_constructors();
    // Enable SSE state saving before anything can execute SSE instructions
    // (the graphics copy/fill helpers depend on it).
    sse::init();
    // Uptime stamps in boot logs (PIT-based; starts at 0 until timer init).
    log::timestamp(true);

    if (raw == nullptr || !wnk::bootinfo_valid(raw)) {
        serial::puts("[kernel] invalid BootInfo pointer or magic/version\n");
        for (;;) cpu_halt();
    }

    // A v4/v5 bootloader hands over a shorter structure; copy only the bytes
    // its version actually contains so later fields stay deterministically 0.
    const usize copy_size = wnk::bootinfo_size(raw->version);
    memcpy(&g_boot_info, raw, copy_size < sizeof(g_boot_info) ? copy_size
                                                              : sizeof(g_boot_info));
    if (g_boot_info.cpu_hw != nullptr) {
        memcpy(&g_cpu_hw, g_boot_info.cpu_hw, sizeof(g_cpu_hw));
        g_boot_info.cpu_hw = &g_cpu_hw;
    }
    if (g_boot_info.stats != nullptr) {
        memcpy(&g_stats, g_boot_info.stats, sizeof(g_stats));
        g_boot_info.stats = &g_stats;
    }

    // Install kernel page tables before using the framebuffer or BootInfo pointers.
    paging::init(g_boot_info);

    if ((g_boot_info.flags & wnk::FLAG_FB_VALID) != 0) {
        console::init(g_boot_info.framebuffer);
        log::init();
    }
    // Establish the session before any filesystem access: the default level
    // must be root, not the zero-initialised "lite-user".
    users::initialize();
    if (boot_la57_seen != 0) {
        log::printf("[paging] firmware 5-level paging detected; switched to 4-level tables\n");
    }

    // Bring up the interrupt machinery before the boot logs so uptime
    // stamps advance while the rest of the kernel initializes.
    log::printf("[kernel] GDT/IDT setup...\n");
    gdt::init();
    syscall::init_gate();
    idt::init();
    pic::remap();
    timer::init(100);
    keyboard::init();
    task::init();
    user::init();
    syscall::init_tables();
    interrupts_enable();
    mouse::init();

    print_boot_info();

    phys::init(g_boot_info);
    paging::enable_dynamic_tables();
    heap::init();
    // Shadow framebuffer for the console: cached RAM drawing, dirty-row
    // blits to the real framebuffer.  The compositor is gone; the console
    // owns the framebuffer directly until userspace graphics lands.
    console::enable_shadow();

    // ACPI tables are needed by power management, APIC and device discovery.
    acpi::init();
    smbios::detect();
    apic::detect();
    ioapic::init();
    // APs have been parked in long mode by WnkaUBTM since before
    // ExitBootServices.  Release them only now that paging, GDT, IDT and the
    // BSP LAPIC are ready; the startup barrier is bounded by a timeout.
    smp::init(g_boot_info);
    task::smp_selftest();
    thermal::detect();
    edid::detect();
    watchdog::init();

    // Device subsystem: registry, PCI enumeration, driver probing. Runs
    // after the heap/phys init so later drivers can allocate memory.
    device::init();
    lvm::init();
    drivers::init();
    block::init();
    usb::transfers_init();
    input::init();
    ahci::register_driver();
    usb::uhci::register_driver();
    usb::ehci::register_driver();
    usb::xhci::register_driver();
    log::printf("[kernel] scanning PCI bus...\n");
    const usize pci_count = pci::scan();
    const usize attached = drivers::probe_all();
    log::printf("[kernel] %llu PCI device(s), %llu driver(s) attached\n",
                static_cast<unsigned long long>(pci_count),
                static_cast<unsigned long long>(attached));

    // Trust the initrd only if the kernel page tables map the whole range;
    // stale loaders can leave garbage here.
    auto initrd_range_valid = [](u64 addr, u64 size) {
        const u64 end = addr + size;
        return addr != 0 && size != 0 && end > addr &&
               paging::is_mapped(addr) && paging::is_mapped(end - 1);
    };
    const u64 initrd_addr = g_boot_info.initrd_addr;
    const u64 initrd_size = g_boot_info.initrd_size;
    const bool initrd_valid = initrd_range_valid(initrd_addr, initrd_size);
    if (initrd_valid) {
        initrd::init(reinterpret_cast<const u8*>(initrd_addr), initrd_size);
    } else {
        if (initrd_addr != 0 || initrd_size != 0) {
            log::printf("[kernel] ignoring invalid initrd at 0x%llx (%llu bytes)\n",
                        static_cast<unsigned long long>(initrd_addr),
                        static_cast<unsigned long long>(initrd_size));
        }
        initrd::init(nullptr, 0);
    }

    const u64 initrd2_addr = g_boot_info.initrd2_addr;
    const u64 initrd2_size = g_boot_info.initrd2_size;
    const bool initrd2_valid = initrd_range_valid(initrd2_addr, initrd2_size);
    if (initrd2_valid) {
        initrd::init_extra(reinterpret_cast<const u8*>(initrd2_addr),
                           initrd2_size);
        log::printf("[kernel] installer payload at 0x%llx (%llu bytes)\n",
                    static_cast<unsigned long long>(initrd2_addr),
                    static_cast<unsigned long long>(initrd2_size));
    } else {
        if (initrd2_addr != 0 || initrd2_size != 0) {
            log::printf("[kernel] ignoring invalid initrd2 at 0x%llx (%llu bytes)\n",
                        static_cast<unsigned long long>(initrd2_addr),
                        static_cast<unsigned long long>(initrd2_size));
        }
        initrd::init_extra(nullptr, 0);
    }

    // Populate the VFS from the initrd.
    vfs::init();
    if (initrd_valid) {
        InitrdContext root_context{""};
        initrd::for_each(add_initrd_file, &root_context);
        install_root_aliases();
    }
    if (initrd2_valid) {
        // The installation payload is mounted as /install_files so the
        // installer can stream its files directly from bootloader memory.
        InitrdContext installer_context{"install_files/"};
        initrd::for_each_extra(add_initrd_file, &installer_context);
    }

    // Boot splash / startup logging (config: /cfg/sys/bootsp.cfg).
    if (config::read_bool("/cfg/sys/bootsp.cfg", "logs", false)) {
        log::capture(true);
        log::printf("[bootsp] startup log capture enabled\n");
    }
    bootsplash::show();

    // Standard layout shared by the ram-disk and disk roots.
    vfs::create_standard_layout();
    // Registers /proc/version and /proc/uptime before the first switch_root:
    // the definitions are then recreated for any later root as well.
    procfs::init();
    devices::init();
    // LDSSFWO publishes Linux-style character drivers as separate /dev nodes.
    // It stays independent of the existing device shims and of KmodD.
    ldssfwo::init();
    // Creates /sys/dev/rd0 and /sys/dev/sda0 in the initial root.
    vfs::switch_root(vfs::default_root());

    // Unified device registry; files under /sys/dev are generated from it.
    sysdev::init();
    sysdev::publish();

    // KmodD consumes WnkaUBTM's BootInfo modules after the registry exists, so
    // a module may register a driver without bypassing sysdev validation.
    kmodd::init(g_boot_info);

    log::printf("[kernel] %llu MiB of physical memory managed, heap ready\n",
                static_cast<unsigned long long>(phys::total_pages() * 4 / 1024));
    log::printf("[kernel] enabling interrupts\n");
    // The shell prints its own interactive output without boot stamps.
    log::timestamp(false);

    // If this disk is an installed WnkaOS system, switch root to DATA p2.
    // On live install media this is skipped and the ramdisk remains root.
    const bool live_media = vfs::resolve("/install_files/payload") != nullptr ||
                            vfs::resolve("/install_files") != nullptr;
    if (!live_media) {
        startup::adopt_installed_root();
        // Mount or accept the persistent account store, then cache the active-user
        // config before authentication (non-root sessions may not read /sys/users).
        users::mount_store();
        users::load_boot_config();
    } else {
        log::printf("[startup] live media: disk/users passthrough disabled\n");
    }

    /*

    volatile int a = 1;
    volatile int b = 0;
    volatile int c = a / b; // Force a divide-by-zero exception to test the handler.
    (void)c;
        */

    // Finish bootsplash and flush startup log capture.
    bootsplash::finish();
    if (log::capture_enabled()) {
        log::printf("[bootsp] flushing startup log to /log/sys/log.log\n");
        if (!log::flush_capture("/log/sys/log.log")) {
            log::printf("[bootsp] failed to write /log/sys/log.log\n");
        }
        log::capture(false);
    }

    shell::run();
}

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "shell/shell.h"
#include "lvm/wnkalvm.h"
#include "vmm/vmx.h"
#include "user/syscall.h"
#include "arch/arch.h"
#include "console/console.h"
#include "core/diskops.h"
#include "arch/io.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "task/task.h"
#include "mm/mm.h"
#include "console/serial.h"
#include "core/string.h"
#include "device/device.h"
#include "device/driver.h"
#include "device/pci.h"
#include "device/msi.h"
#include "device/msix.h"
#include "device/irq.h"
#include "mm/dma.h"
#include "drivers/usb.h"
#include "drivers/usb_hid.h"
#include "sys/input.h"
#include "drivers/usb_hid_report.h"
#include "drivers/usb_xhci.h"
#include "drivers/usb_ehci.h"
#include "drivers/ahci.h"
#include "drivers/apic.h"
#include "drivers/random.h"
#include "drivers/smbios.h"
#include "drivers/ioapic.h"
#include "drivers/thermal.h"
#include "drivers/edid.h"
#include "drivers/watchdog.h"
#include "sysdev/sysdev.h"
#include "drivers/cpu.h"
#include "drivers/rtc.h"
#include "fs/fat32.h"
#include "fs/initrd.h"
#include "fs/vfs.h"
#include "core/installer.h"
#include "module/kmodd.h"
#include "core/config.h"
#include "core/panic.h"
#include "core/users.h"
#include "user/user.h"
#include "device/block.h"
#include "editor/editor.h"

namespace {

constexpr usize MAX_LINE = 256;
char g_line[MAX_LINE];
usize g_length = 0;

// Exit status of the last command; the shell uses it for '&&'.
int g_last_status = 0;
void set_status(int code) { g_last_status = code; }

void print_fixed(const u8* data, usize length) {
    if (data == nullptr) return;
    usize n = 0;
    while (n < length && data[n] != '\0') ++n;
    // One write keeps the log timestamp at the start of the field instead of
    // prepending it to every character.
    log::write(reinterpret_cast<const char*>(data), n);
}

u64 memory_map_entries() {
    const auto& bi = kernel::bootinfo();
    if (bi.descriptor_size == 0) return 0;
    return bi.memory_map_size / bi.descriptor_size;
}

const wnk::MemoryDescriptor* memory_map_entry(u64 index) {
    const auto& bi = kernel::bootinfo();
    return reinterpret_cast<const wnk::MemoryDescriptor*>(
        bi.memory_map + index * bi.descriptor_size);
}

void prompt() {
    const users::Session& s = users::session();
    if (s.authenticated) {
        char prefix[160];
        const char* shell_tmpl = users::has_boot_config() ? users::configured_shell() : nullptr;
        // If the logged-in user is not the configured active user, use default
        // prefix rules for that user's level.
        if (users::has_boot_config() &&
            strcmp(s.name, users::configured_user()) == 0) {
            users::format_prompt(s.name, s.level, shell_tmpl, prefix, sizeof(prefix));
        } else {
            users::format_prompt(s.name, s.level, "", prefix, sizeof(prefix));
        }
        log::printf("%s> ", prefix);
        return;
    }
    log::printf("wnka:");
    vfs::print_cwd();
    log::printf("> ");
}

char* skip_spaces(char* p) {
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

void split_word(char*& p, char*& word);
void user_run(char* args);

bool parse_u64(const char*& p, u64& value) {
    p = skip_spaces(const_cast<char*>(p));
    u64 base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }

    u64 result = 0;
    bool any = false;
    for (;;) {
        int digit;
        if (*p >= '0' && *p <= '9') digit = *p - '0';
        else if (base == 16 && *p >= 'a' && *p <= 'f') digit = *p - 'a' + 10;
        else if (base == 16 && *p >= 'A' && *p <= 'F') digit = *p - 'A' + 10;
        else break;
        if (static_cast<u64>(digit) >= base) break;
        result = result * base + static_cast<u64>(digit);
        any = true;
        ++p;
    }
    if (!any) return false;
    value = result;
    return true;
}

int read_char() {
    int input = keyboard::getchar();
    if (input < 0) input = serial::try_getc();
    return input;
}

// Reads one line without touching the command buffer used by the shell loop.
void read_confirmation(char* buffer, usize capacity) {
    usize length = 0;
    // Make the question visible before we start waiting for the answer.
    console::flush();
    for (;;) {
        int input = read_char();
        if (input < 0) {
            console::flush();
            asm volatile("hlt" : : : "memory");
            continue;
        }

        char c = static_cast<char>(input);
        if (c == '\r' || c == '\n') {
            log::printf("\n");
            break;
        }
        if (c == '\b' || static_cast<u8>(c) == 0x7F) {
            if (length > 0) {
                --length;
                log::printf("\b \b");
            }
        } else if (static_cast<u8>(c) == 0x03) { // Ctrl+C
            length = 0;
            log::printf("^C\n");
            break;
        } else if (c >= ' ' && c <= '~') {
            if (length + 1 < capacity) {
                buffer[length++] = c;
                log::printf("%c", c);
            }
        }
    }
    buffer[length] = '\0';
}

void command_help(char* args) {
    (void)args;
    log::printf(
        "Commands:\n"
        "  help              show this help\n"
        "  info              boot information and CPU details\n"
        "  cpu               CPU vendor/brand/features\n"
        "  smbios            SMBIOS system information\n"
        "  ioapic [test]     I/O APIC table / real IRQ delivery test\n"
        "  msi [test]        PCI MSI capability list / MSI delivery test\n"
        "  msix [test]       PCI MSI-X capability list / MSI-X delivery test\n"
        "  irq [test]        PCI IRQ mode selection (MSI-X/MSI/INTx fallback)\n"
        "  dma [test]        common DMA allocation constraints test\n"
        "  usb [enum]        USB host controllers and enumerated devices\n"
        "  hid [poll]        USB HID boot protocol init / poll reports\n"
        "  usbdiag           UHCI frame/TD diagnostics\n"
        "  xhci [ports|test] xHCI state / port dump / capability self-test\n"
        "  ehci [reset N]    EHCI controller state / port reset\n"
        "  hidreport         HID Report Descriptor parser self-test\n"
        "  inputtest         unified input queue self-test\n"
        "  usb diag          UHCI frame/TD diagnostics\n"
        "  thermal           ACPI thermal zones (limited AML subset)\n"
        "  edid              monitor EDID from UEFI\n"
        "  watchdog [cmd]    software watchdog (enable|disable|status|...)\n"
        "  dev [cmd]         /sys/dev device and driver registry\n"
        "  random [n]        hardware RNG (RDRAND/RDSEED) with fallback\n"
        "  apic              Local APIC info and calibrated timer rate\n"
        "  color [fg] [bg]   ANSI colours (e.g. color 31 42; empty resets)\n"
        "  cpuid             detailed CPUID features and family/model\n"
        "  date / time       CMOS real-time clock\n"
        "  led <name> <0|1>  keyboard LEDs (num|caps|scroll)\n"
        "  mem               physical and heap allocator statistics\n"
        "  mmap              dump the UEFI memory map\n"
        "  mods              list raw modules passed by the bootloader\n"
        "  kmod [cmd]        KmodD: status|list|info|load|unload <name>\n"
        "  acpi              ACPI RSDP address\n"
        "  uptime            PIT tick counter\n"
        "  alloc [n]         allocate n physical pages\n"
        "  free <addr> [n]   release n physical pages\n"
        "  selftest          exercise the heap and physical allocator\n"
        "  echo <text>       print text\n"
        "  clear             clear the screen\n"
        "  reboot [--force]  reset the machine (waits for disk ops)\n"
        "  halt              stop the CPU\n"
        "  ls [path]         list directory contents\n"
        "  cd <path>         change directory\n"
        "  pwd               print current directory\n"
        "  cat <path>        display file contents\n"
        "  stat <path>       show path type and size\n"
        "  touch <path>      create an empty file\n"
        "  mkdir <path>      create a directory\n"
        "  write <path> <t>  replace file contents with text\n"
        "  append <path> <t> append text to a file\n"
        "  cp [-r] <s> <d>   copy a file or directory (RamFS/FAT32)\n"
        "  mv <src> <dst>    move or rename a file or directory\n"
        "  rm <path>         remove a file\n"
        "  rm -r <path>      remove an empty directory\n"
        "  rm -rf <path>     remove recursively (asks for confirmation)\n"
        "  run <path> [args] execute a user program (ring 3)\n"
        "  <name> [args]     execute /bin/<name> by PATH (e.g. linux-hello)\n"
        "  tcc-test          compile /tcc-test.c and run the resulting ELF\n"
        "  tcc-libc-test      compile /tcc-libc-test.c with /tcc/libc.a and run it\n"
         "  tcc-wblibc-test    compile /tcc-wblibc-test.c with WBLibC and run it\n"
        "  vi <path>         BusyBox vi editor (aliases: edit, nano)\n"
        "  wedit <path>      built-in console editor (legacy fallback)\n"
        "  sh <script>       run a WSH script (alias: source)\n"
        "  install <disk> [-y] [-n N] [-u lvl:name:pass] [-a name]\n"
        "                        install WnkaOS (GPT: ESP + data)\n"
        "  spawn             start two demo tasks (preemptive scheduling)\n"
        "  tasks / ps        show the task table\n"
        "  kill <pid>        request cooperative termination of a task\n"
        "  kill -a           terminate all background tasks\n"
        "  wait <pid>        wait for a task to finish\n"
        "  prio <pid> [lvl]  show/set task priority (idle|low|normal|high|rt)\n"
        "  &  &&  ;          background / conditional / sequential commands\n"
        "  history           list recent commands (Up/Down to recall)\n"
        "  shellcfg          show /cfg/sys/shell/shell.conf\n"
        "  config [cmd]      list/show/get/set system config files\n"
        "  pci               list PCI devices\n"
        "  devices [alg]     device registry: hash|linear|bench\n"
        "  disk [cmd]        info; select <sdaN>; read/write <lba>\n"
        "  root rd|sda|sdaN   switch root: ram-disk or FAT32 disk/partition\n"
        "  mkfs [-n N|-p N] [-y] [-l]  format disk/partition (see help text)\n"
        "  mount [dev] [dir] mount FAT32; dir -> mount point (/mnt/p2)\n"
        "  umount [dir]      detach the mounted FAT32 volume\n"
        "  sync              flush FAT32 metadata/buffers to disk\n"
        "  lsblk             list the disk and its partitions\n"
        "  df                volume usage: clusters and MiB used/free\n"
        "  uptime            PIT tick counter\n"
        "  poweroff [--force] ACPI/QEMU soft power-off (waits for disk ops)\n");
}

void command_info(char* args) {
    (void)args;
    const auto& bi = kernel::bootinfo();
    const auto* cpu = kernel::cpu_hardware();
    const auto* stats = kernel::boot_stats();

    log::printf("BootInfo          : %p (magic 0x%llx, version %u)\n",
                static_cast<const void*>(&bi),
                static_cast<unsigned long long>(bi.magic), bi.version);
    log::printf("Flags             : 0x%08x\n", bi.flags);
    log::printf("RSDP              : 0x%llx\n", static_cast<unsigned long long>(bi.rsdp));
    log::printf("Memory map        : %llu entries (%llu bytes)\n",
                static_cast<unsigned long long>(memory_map_entries()),
                static_cast<unsigned long long>(bi.memory_map_size));
    log::printf("Modules           : %llu\n", static_cast<unsigned long long>(bi.module_count));
    log::printf("Cmdline           : ");
    if (bi.cmdline != nullptr && bi.cmdline_len != 0) print_fixed(bi.cmdline, bi.cmdline_len);
    else log::printf("(none)");
    log::printf("\n");

    if (cpu != nullptr) {
        log::printf("CPU vendor        : ");
        print_fixed(cpu->vendor, sizeof(cpu->vendor));
        log::printf("\nCPU brand         : ");
        print_fixed(cpu->brand, sizeof(cpu->brand));
        log::printf("\nCPU features      : 0x%llx\n", static_cast<unsigned long long>(cpu->features));
        log::printf("Conventional RAM  : %llu MiB\n", static_cast<unsigned long long>(cpu->total_ram_mb));
    }

    if (stats != nullptr) {
        log::printf("TSC boot delta    : %llu cycles\n",
                    static_cast<unsigned long long>(stats->tsc_end - stats->tsc_start));
    }

    if ((bi.flags & wnk::FLAG_FB_VALID) != 0) {
        log::printf("Framebuffer       : %llux%llu, stride %llu, format %u\n",
                    static_cast<unsigned long long>(bi.framebuffer.width),
                    static_cast<unsigned long long>(bi.framebuffer.height),
                    static_cast<unsigned long long>(bi.framebuffer.pixels_per_scan_line),
                    bi.framebuffer.pixel_format);
        log::printf("Framebuffer base  : 0x%llx\n",
                    static_cast<unsigned long long>(bi.framebuffer.base_address));
    } else {
        log::printf("Framebuffer       : not provided\n");
    }
}

void command_cpu(char* args) {
    (void)args;
    const auto* cpu = kernel::cpu_hardware();
    if (cpu == nullptr) {
        log::printf("No CPU information from the bootloader.\n");
        return;
    }
    log::printf("Vendor  : ");
    print_fixed(cpu->vendor, sizeof(cpu->vendor));
    log::printf("\nBrand   : ");
    print_fixed(cpu->brand, sizeof(cpu->brand));
    log::printf("\nFeatures: 0x%llx\n", static_cast<unsigned long long>(cpu->features));
    log::printf("RAM     : %llu MiB conventional\n",
                static_cast<unsigned long long>(cpu->total_ram_mb));
}

void command_mem(char* args) {
    (void)args;
    usize total = phys::total_pages();
    usize used = phys::used_pages();
    usize free = phys::free_pages();
    auto hs = heap::stats();

    log::printf("Physical pages: total %llu, used %llu, free %llu\n",
                static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(used),
                static_cast<unsigned long long>(free));
    log::printf("Physical MiB  : total %llu, used %llu, free %llu\n",
                static_cast<unsigned long long>(total * 4 / 1024),
                static_cast<unsigned long long>(used * 4 / 1024),
                static_cast<unsigned long long>(free * 4 / 1024));
    log::printf("Kernel heap   : total %llu bytes, used %llu, free %llu\n",
                static_cast<unsigned long long>(hs.total),
                static_cast<unsigned long long>(hs.used),
                static_cast<unsigned long long>(hs.free));
}

void command_mmap(char* args) {
    (void)args;
    u64 entries = memory_map_entries();
    if (entries == 0 || kernel::bootinfo().memory_map == nullptr) {
        log::printf("No memory map available.\n");
        return;
    }

    log::printf("Memory map: %llu entries, %llu bytes each\n",
                static_cast<unsigned long long>(entries),
                static_cast<unsigned long long>(kernel::bootinfo().descriptor_size));
    u64 limit = entries < 24 ? entries : 24;
    for (u64 i = 0; i < limit; ++i) {
        const auto* d = memory_map_entry(i);
        log::printf(" [%02llu] %-18s 0x%010llx %8llu pages\n",
                    static_cast<unsigned long long>(i),
                    phys::type_name(d->ty),
                    static_cast<unsigned long long>(d->phys_start),
                    static_cast<unsigned long long>(d->page_count));
    }
    if (entries > limit) log::printf(" ... %llu more entries\n",
                                     static_cast<unsigned long long>(entries - limit));
}

void command_modules(char* args) {
    (void)args;
    const auto& bi = kernel::bootinfo();
    if (bi.modules == nullptr || bi.module_count == 0) {
        log::printf("No modules.\n");
        return;
    }
    for (usize i = 0; i < bi.module_count; ++i) {
        const auto& m = bi.modules[i];
        log::printf(" [%llu] name=", static_cast<unsigned long long>(i));
        print_fixed(m.name_ptr, m.name_len);
        log::printf(" addr=0x%llx size=%llu kind=%u\n",
                    static_cast<unsigned long long>(m.address),
                    static_cast<unsigned long long>(m.size),
                    m.kind);
    }
}

void command_acpi(char* args) {
    (void)args;
    const auto& bi = kernel::bootinfo();
    if (bi.rsdp == 0) {
        log::printf("No ACPI RSDP was provided.\n");
        return;
    }
    log::printf("RSDP: 0x%llx\n", static_cast<unsigned long long>(bi.rsdp));
}

void command_uptime(char* args) {
    (void)args;
    u64 ticks = timer::ticks();
    u32 hz = timer::frequency();
    u64 seconds = ticks / hz;
    u64 millis = (ticks % hz) * 1000 / hz;
    log::printf("Uptime: %llu.%03llu s (%llu ticks at %u Hz)\n",
                static_cast<unsigned long long>(seconds),
                static_cast<unsigned long long>(millis),
                static_cast<unsigned long long>(ticks), hz);
}

void command_date(char* args) {
    (void)args;
    rtc::DateTime now;
    if (!rtc::read(now)) {
        log::printf("date: RTC is not set or not present\n");
        set_status(1);
        return;
    }
    log::printf("%04u-%02u-%02u\n", static_cast<unsigned>(now.year),
                static_cast<unsigned>(now.month),
                static_cast<unsigned>(now.day));
    set_status(0);
}

void command_time(char* args) {
    (void)args;
    rtc::DateTime now;
    if (!rtc::read(now)) {
        log::printf("time: RTC is not set or not present\n");
        set_status(1);
        return;
    }
    log::printf("%02u:%02u:%02u\n", static_cast<unsigned>(now.hour),
                static_cast<unsigned>(now.minute),
                static_cast<unsigned>(now.second));
    set_status(0);
}

void command_led(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("usage: led <num|caps|scroll> <0|1>\n");
        set_status(1);
        return;
    }
    char* name = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
    if (*p != '\0') *p++ = '\0';
    const char* value_text = skip_spaces(p);
    u64 value = 0;
    if (*value_text == '\0' || !parse_u64(value_text, value) || value > 1) {
        log::printf("led: expected 0 or 1\n");
        set_status(1);
        return;
    }
    const bool num = keyboard::num_lock_on();
    const bool caps = keyboard::caps_lock_on();
    const bool scroll = keyboard::scroll_lock_on();
    if (strcmp(name, "num") == 0) keyboard::set_leds(value != 0, caps, scroll);
    else if (strcmp(name, "caps") == 0) keyboard::set_leds(num, value != 0, scroll);
    else if (strcmp(name, "scroll") == 0) keyboard::set_leds(num, caps, value != 0);
    else {
        log::printf("led: unknown indicator '%s'\n", name);
        set_status(1);
        return;
    }
    log::printf("LED state: num=%u caps=%u scroll=%u\n",
                keyboard::num_lock_on() ? 1 : 0,
                keyboard::caps_lock_on() ? 1 : 0,
                keyboard::scroll_lock_on() ? 1 : 0);
    set_status(0);
}

void command_smbios(char* args) {
    (void)args;
    smbios::print();
    set_status(smbios::info().present ? 0 : 1);
}

void command_ioapic(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(ioapic::irq_delivery_test() ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: ioapic [test]\n");
        set_status(1);
        return;
    }
    ioapic::print();
    set_status(ioapic::count() != 0 ? 0 : 1);
}

void command_msi(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(msi::selftest() ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: msi [test]\n");
        set_status(1);
        return;
    }

    usize found = 0;
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* dev = device::at(i);
        if (dev == nullptr || dev->bus != device::BusType::PCI) continue;
        msi::Info info;
        if (!msi::detect(dev->bus_num, dev->slot, dev->func, info)) continue;
        if (!info.present) continue;
        log::printf("  %s cap=0x%02x %s mask=%s messages=%u/%u\n",
                    dev->name, static_cast<unsigned>(info.cap),
                    info.address64 ? "addr64" : "addr32",
                    info.per_vector_mask ? "yes" : "no",
                    static_cast<unsigned>(info.messages_enabled),
                    static_cast<unsigned>(info.messages_supported));
        ++found;
    }
    log::printf("MSI: %u capable PCI function(s)\n",
                static_cast<unsigned>(found));
    set_status(found != 0 ? 0 : 1);
}

void command_msix(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(msix::selftest() ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: msix [test]\n");
        set_status(1);
        return;
    }

    usize found = 0;
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* dev = device::at(i);
        if (dev == nullptr || dev->bus != device::BusType::PCI) continue;
        msix::Info info;
        if (!msix::detect(dev->bus_num, dev->slot, dev->func, info)) continue;
        if (!info.present) continue;
        log::printf("  %s cap=0x%02x entries=%u table=BIR%u+0x%llx "
                    "pba=BIR%u+0x%llx%s\n",
                    dev->name, static_cast<unsigned>(info.cap),
                    static_cast<unsigned>(info.table_size), info.table_bir,
                    static_cast<unsigned long long>(info.table_offset),
                    info.pba_bir,
                    static_cast<unsigned long long>(info.pba_offset),
                    info.enabled ? " enabled" : "");
        ++found;
    }
    log::printf("MSI-X: %u capable PCI function(s)\n",
                static_cast<unsigned>(found));
    set_status(found != 0 ? 0 : 1);
}

void command_irq(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(pci_irq::selftest() ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: irq [test]\n");
        set_status(1);
        return;
    }
    log::printf("IRQ modes: MSI-X -> MSI -> INTx fallback\n");
    set_status(0);
}

void command_dma(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(dma::selftest() ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: dma [test]\n");
        set_status(1);
        return;
    }
    log::printf("DMA: UHCI align=16, OHCI align=256, EHCI align=32; "
                "all limited to 32-bit physical addresses\n");
    set_status(0);
}

void command_usb(char* args) {
    char* p = skip_spaces(args);
    usb::Controller* hc = usb::active_controller();
    if (hc == nullptr) {
        log::printf("usb: no host controller\n");
        set_status(1);
        return;
    }
    if (strcmp(p, "enum") == 0) {
        const usize found = usb::enumerate(*hc);
        set_status(found != 0 ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: usb [enum]\n");
        set_status(1);
        return;
    }
    if (hc->type == usb::Controller::Type::XHCI) {
        log::printf("usb: xHCI at MMIO 0x%llx, ports=%u, running=%s\n",
                    static_cast<unsigned long long>(hc->mmio_phys),
                    static_cast<unsigned>(usb::xhci::port_count()),
                    hc->running ? "yes" : "no");
        for (u8 i = 0; i < usb::xhci::port_count(); ++i) {
            log::printf("  port %u: connected=%s enabled=%s speed=%s\n", i,
                        usb::xhci::port_connected(i) ? "yes" : "no",
                        usb::xhci::port_enabled(i) ? "yes" : "no",
                        usb::xhci::port_speed_label(i));
        }
    } else if (hc->type == usb::Controller::Type::EHCI) {
        log::printf("usb: EHCI at MMIO 0x%llx, ports=%u, running=%s\n",
                    static_cast<unsigned long long>(hc->mmio_phys),
                    static_cast<unsigned>(usb::ehci::port_count()),
                    hc->running ? "yes" : "no");
        for (u8 i = 0; i < usb::ehci::port_count(); ++i) {
            log::printf("  port %u: connected=%s enabled=%s speed=%s\n", i,
                        usb::ehci::port_connected(i) ? "yes" : "no",
                        usb::ehci::port_enabled(i) ? "yes" : "no",
                        usb::ehci::speed_name(usb::ehci::port_speed(i)));
        }
    } else {
        log::printf("usb: UHCI at I/O 0x%x, ports=%u, running=%s\n",
                    hc->io_base, static_cast<unsigned>(usb::uhci::port_count()),
                    hc->running ? "yes" : "no");
        for (u8 i = 0; i < usb::uhci::port_count(); ++i) {
            log::printf("  port %u: connected=%s enabled=%s\n", i,
                        usb::uhci::port_connected(i) ? "yes" : "no",
                        usb::uhci::port_enabled(i) ? "yes" : "no");
        }
    }
    for (usize i = 0; i < usb::device_count(); ++i) {
        const usb::Device* dev = usb::device_at(i);
        log::printf("  device %u: %04x:%04x addr=%u\n",
                    static_cast<unsigned>(i),
                    dev->vendor, dev->product, dev->address);
    }
    set_status(0);
}

void command_xhci(char* args) {
    char* p = skip_spaces(args);
    if (strcmp(p, "test") == 0) {
        set_status(usb::xhci::selftest() ? 0 : 1);
        return;
    }
    if (strcmp(p, "ports") == 0) {
        usb::xhci::dump_ports();
        set_status(usb::xhci::controller() != nullptr ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: xhci [ports|test]\n");
        set_status(1);
        return;
    }
    usb::xhci::print();
    set_status(usb::xhci::controller() != nullptr ? 0 : 1);
}

void command_ehci(char* args) {
    char* p = skip_spaces(args);
    if (strncmp(p, "reset", 5) == 0 && (p[5] == '\0' || p[5] == ' ')) {
        p = skip_spaces(p + 5);
        u32 port = 0;
        if (*p < '0' || *p > '9') {
            log::printf("usage: ehci [reset N]\n");
            set_status(1);
            return;
        }
        while (*p >= '0' && *p <= '9') {
            port = port * 10u + static_cast<u32>(*p - '0');
            ++p;
        }
        if (port >= usb::ehci::port_count()) {
            log::printf("ehci: port %u out of range\n", static_cast<unsigned>(port));
            set_status(1);
            return;
        }
        const bool ok = usb::ehci::reset_port(static_cast<u8>(port));
        usb::ehci::dump_ports();
        set_status(ok ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: ehci [reset N]\n");
        set_status(1);
        return;
    }
    usb::ehci::print();
    set_status(usb::ehci::controller() != nullptr ? 0 : 1);
}

void command_hidreport(char* args) {
    (void)args;
    set_status(hid_report::selftest() ? 0 : 1);
}

void command_inputtest(char* args) {
    (void)args;
    set_status(input::selftest() ? 0 : 1);
}

void command_usb_diag(char* args) {
    (void)args;
    usb::uhci::dump_diagnostics();
    set_status(usb::uhci::controller() != nullptr ? 0 : 1);
}

// Polls every enumerated device once and feeds fresh reports to the input
// subsystem. Returns the number of reports received.
usize hid_drain(usb::Controller& hc, bool log_reports) {
    usize received = 0;
    for (usize i = 0; i < usb::device_count(); ++i) {
        const usb::Device* device = usb::device_at(i);
        if (device == nullptr) continue;
        usb::hid::Report report;
        if (!usb::hid::poll(hc, const_cast<usb::Device&>(*device), report)) {
            continue;
        }
        ++received;
        if (report.protocol == 1) {
            usb::hid::inject_keyboard(report);
        } else {
            usb::hid::inject_mouse(report);
        }
        input::dispatch();
        if (log_reports) {
            log::printf("[hid] report %u len=%u:", static_cast<unsigned>(i),
                        report.length);
            for (u8 j = 0; j < report.length; ++j) {
                log::printf(" %02x", report.bytes[j]);
            }
            log::printf("\n");
        }
    }
    return received;
}

void command_hid(char* args) {
    char* p = skip_spaces(args);
    usb::Controller* hc = usb::active_controller();
    if (hc == nullptr) {
        log::printf("hid: no host controller\n");
        set_status(1);
        return;
    }
    if (usb::device_count() == 0) usb::enumerate(*hc);
    static usb::hid::Report reports[4];
    static u8 report_count = 0;

    // `hid watch [ms]` polls for a window without returning to the shell, so
    // a report cannot be consumed by the normal getchar() auto-poll. Useful
    // to validate interrupt transfers on real hardware.
    if (strncmp(p, "watch", 5) == 0 && (p[5] == '\0' || p[5] == ' ')) {
        u64 milliseconds = 3000;
        const char* q = skip_spaces(p + 5);
        u64 parsed = 0;
        if (*q != '\0' && parse_u64(q, parsed) && parsed != 0) {
            milliseconds = parsed;
        }
        const u64 hz = timer::frequency();
        const u64 deadline = timer::ticks() +
            (hz == 0 ? 1 : hz) * milliseconds / 1000 + 1;
        usize total = 0;
        while (timer::ticks() < deadline) {
            total += hid_drain(*hc, true);
            asm volatile("pause");
        }
        log::printf("[hid] watch: %u report(s)\n",
                    static_cast<unsigned>(total));
        set_status(total != 0 ? 0 : 1);
        return;
    }

    if (strcmp(p, "poll") == 0) {
        const usize received = hid_drain(*hc, true);
        if (received == 0 && report_count == 0) {
            log::printf("hid: no initialized device (run 'hid' first)\n");
            set_status(1);
            return;
        }
        set_status(received != 0 ? 0 : 1);
        return;
    }
    if (*p != '\0') {
        log::printf("usage: hid [poll|watch [ms]]\n");
        set_status(1);
        return;
    }
    report_count = 0;
    for (usize i = 0; i < usb::device_count() && report_count < 4; ++i) {
        usb::Device* dev = const_cast<usb::Device*>(usb::device_at(i));
        if (dev == nullptr) continue;
        if (usb::hid::init(*hc, *dev, reports[report_count])) ++report_count;
    }
    log::printf("[hid] %u boot device(s) initialized\n", report_count);
    set_status(report_count != 0 ? 0 : 1);
}

void command_thermal(char* args) {
    (void)args;
    thermal::print();
    set_status(thermal::zone_count() != 0 ? 0 : 1);
}

void command_edid(char* args) {
    (void)args;
    edid::print();
    set_status(edid::info().present ? 0 : 1);
}

void command_watchdog(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        watchdog::print();
        set_status(0);
        return;
    }
    char* command = nullptr;
    char* value_text = nullptr;
    split_word(p, command);
    value_text = skip_spaces(p);
    if (strcmp(command, "enable") == 0) {
        watchdog::enable();
    } else if (strcmp(command, "disable") == 0) {
        watchdog::disable();
    } else if (strcmp(command, "status") == 0) {
        watchdog::print();
    } else if (strcmp(command, "timeout") == 0) {
        const char* q = value_text;
        u64 milliseconds = 0;
        if (!parse_u64(q, milliseconds) || milliseconds == 0) {
            log::printf("usage: watchdog timeout <ms>\n");
            set_status(1);
            return;
        }
        watchdog::set_timeout(static_cast<u32>(milliseconds));
        log::printf("watchdog: timeout=%u ms\n", watchdog::info().timeout_ms);
    } else if (strcmp(command, "mode") == 0) {
        if (strcmp(value_text, "monitor") == 0) {
            watchdog::set_mode(watchdog::Mode::Monitor);
        } else if (strcmp(value_text, "panic") == 0) {
            watchdog::set_mode(watchdog::Mode::Panic);
        } else {
            log::printf("usage: watchdog mode monitor|panic\n");
            set_status(1);
            return;
        }
        log::printf("watchdog: mode=%s\n",
                    watchdog::info().mode == watchdog::Mode::Monitor
                        ? "monitor" : "panic");
    } else if (strcmp(command, "test") == 0) {
        set_status(watchdog::self_test() ? 0 : 1);
    } else if (strcmp(command, "hang") == 0) {
        u32 timeout_ms = 200;
        if (*value_text != '\0') {
            const char* q = value_text;
            u64 value = 0;
            if (!parse_u64(q, value) || value == 0) {
                log::printf("usage: watchdog hang [timeout_ms]\n");
                set_status(1);
                return;
            }
            timeout_ms = static_cast<u32>(value);
        }
        task::Pid pid = -1;
        set_status(watchdog::start_hang_test(timeout_ms, pid) >= 0 ? 0 : 1);
    } else if (strcmp(command, "stophang") == 0) {
        watchdog::stop_hang_test();
        set_status(0);
    } else if (strcmp(command, "panic-test") == 0) {
        set_status(watchdog::panic_mode_test() ? 0 : 1);
    } else if (strcmp(command, "panic-fire") == 0) {
        watchdog::panic_fire();
        set_status(0);
    } else {
        log::printf("usage: watchdog [enable|disable|status|timeout <ms>|mode <m>|test|hang [ms]|stophang|panic-test|panic-fire]\n");
        set_status(1);
    }
}

void command_dev(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0' || strcmp(p, "list") == 0) {
        sysdev::print_devices();
        set_status(0);
        return;
    }
    char* subcommand = nullptr;
    char* value_text = nullptr;
    split_word(p, subcommand);
    value_text = skip_spaces(p);
    if (strcmp(subcommand, "info") == 0) {
        const sysdev::Device* device = sysdev::find_device(value_text);
        if (device == nullptr) {
            log::printf("dev: no device '%s'\n", value_text);
            set_status(1);
            return;
        }
        log::printf("id=%u name=%s type=%s state=%s\n", device->id,
                    device->name, sysdev::type_name(device->type),
                    sysdev::state_name(device->state));
        log::printf("vendor=%s (0x%04x) device_id=0x%04x hwid=%s\n",
                    device->vendor, device->vendor_id, device->device_id,
                    device->hwid);
        log::printf("bus=%s class=%s driver=%s parent=%s\n", device->bus,
                    device->class_name,
                    device->driver[0] != '\0' ? device->driver : "(none)",
                    device->parent >= 0
                        ? sysdev::device_at(static_cast<usize>(device->parent))->name
                        : "(none)");
        set_status(0);
    } else if (strcmp(subcommand, "drivers") == 0) {
        sysdev::print_drivers();
        set_status(0);
    } else if (strcmp(subcommand, "buses") == 0) {
        sysdev::print_buses();
        set_status(0);
    } else if (strcmp(subcommand, "classes") == 0) {
        sysdev::print_classes();
        set_status(0);
    } else if (strcmp(subcommand, "tree") == 0) {
        sysdev::print_tree();
        set_status(0);
    } else if (strcmp(subcommand, "rescan") == 0) {
        const usize added = sysdev::rescan();
        sysdev::publish();
        log::printf("dev: rescan added %u device(s), total %u\n",
                    static_cast<unsigned>(added),
                    static_cast<unsigned>(sysdev::device_count()));
        set_status(0);
    } else if (strcmp(subcommand, "bind") == 0) {
        char* driver_name = nullptr;
        char* device_name = nullptr;
        split_word(value_text, driver_name);
        device_name = skip_spaces(value_text);
        set_status(sysdev::bind(driver_name, device_name) ? 0 : 1);
    } else if (strcmp(subcommand, "unbind") == 0) {
        set_status(sysdev::unbind(value_text) ? 0 : 1);
    } else if (strcmp(subcommand, "remove") == 0) {
        set_status(sysdev::remove(value_text) ? 0 : 1);
    } else if (strcmp(subcommand, "state") == 0) {
        char* device_name = nullptr;
        char* state_name = nullptr;
        split_word(value_text, device_name);
        state_name = skip_spaces(value_text);
        sysdev::State state = sysdev::State::Discovered;
        bool known = true;
        if (strcmp(state_name, "registered") == 0) state = sysdev::State::Registered;
        else if (strcmp(state_name, "initialized") == 0) state = sysdev::State::Initialized;
        else if (strcmp(state_name, "active") == 0) state = sysdev::State::Active;
        else if (strcmp(state_name, "suspended") == 0) state = sysdev::State::Suspended;
        else if (strcmp(state_name, "failed") == 0) state = sysdev::State::Failed;
        else if (strcmp(state_name, "removed") == 0) state = sysdev::State::Removed;
        else known = false;
        if (!known || !sysdev::set_state(device_name, state)) {
            log::printf("dev: invalid state transition for '%s'\n", device_name);
            set_status(1);
        } else {
            log::printf("dev: %s -> %s\n", device_name, state_name);
            set_status(0);
        }
    } else {
        log::printf("usage: dev [list|info <name>|drivers|buses|classes|tree|rescan|bind <drv> <dev>|unbind <dev>|remove <dev>|state <dev> <state>]\n");
        set_status(1);
    }
}

void command_kmod(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0' || strcmp(p, "status") == 0) {
        log::printf("KmodD daemon pid %d: %llu module(s), %llu loaded, %llu pending\n",
                    kmodd::daemon_pid(),
                    static_cast<unsigned long long>(kmodd::count()),
                    static_cast<unsigned long long>(kmodd::loaded_count()),
                    static_cast<unsigned long long>(kmodd::pending_count()));
        set_status(0);
        return;
    }

    char* subcommand = nullptr;
    split_word(p, subcommand);
    char* value = skip_spaces(p);
    if (subcommand == nullptr) {
        subcommand = const_cast<char*>("status");
    }

    if (strcmp(subcommand, "list") == 0) {
        log::printf("ID  NAME             SIZE   STATE     RESULT\n");
        for (usize i = 0; i < kmodd::count(); ++i) {
            char name[32] = {};
            char state[16] = {};
            u64 size = 0;
            i64 result = 0;
            if (!kmodd::describe(i, name, sizeof(name), state, sizeof(state),
                                 &size, &result)) {
                continue;
            }
            log::printf("%-3llu %-16s %-6llu %-9s %lld\n",
                        static_cast<unsigned long long>(i), name,
                        static_cast<unsigned long long>(size), state,
                        static_cast<long long>(result));
        }
        set_status(0);
    } else if (strcmp(subcommand, "info") == 0) {
        const usize index = kmodd::find(value);
        char text[256] = {};
        usize written = 0;
        if (index >= kmodd::count() ||
            !kmodd::module_info(index, text, sizeof(text), &written)) {
            log::printf("kmod: no info for '%s'\n", value);
            set_status(1);
            return;
        }
        log::printf("%s", text);
        set_status(0);
    } else if (strcmp(subcommand, "load") == 0 ||
               strcmp(subcommand, "unload") == 0) {
        const bool loading = strcmp(subcommand, "load") == 0;
        const usize index = kmodd::find(value);
        if (index >= kmodd::count()) {
            log::printf("kmod: no module '%s'\n", value);
            set_status(1);
            return;
        }
        set_status((loading ? kmodd::load(index) : kmodd::unload(index)) ? 0 : 1);
    } else {
        log::printf("usage: kmod [status|list|info <name>|load <name>|unload <name>]\n");
        set_status(1);
    }
}

void command_random(char* args) {
    char* p = skip_spaces(args);
    u64 count = 1;
    if (*p != '\0') {
        const char* q = p;
        if (!parse_u64(q, count) || count == 0 || count > 32) {
            log::printf("usage: random [1..32]\n");
            set_status(1);
            return;
        }
    }
    log::printf("source: %s\n", random::source());
    const char* secure = random::secure_source();
    log::printf("secure: %s\n",
                secure != nullptr ? secure : "unavailable (no hardware entropy)");
    for (u64 i = 0; i < count; ++i) {
        u64 value = 0;
        random::next(value);
        log::printf("0x%016llx\n", static_cast<unsigned long long>(value));
    }
    set_status(0);
}

void command_apic(char* args) {
    (void)args;
    apic::print();
    set_status(apic::present() ? 0 : 1);
}

void command_color(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("\033[0mcolor: reset to defaults\n");
        console::reset_colors();
        set_status(0);
        return;
    }
    const char* q = p;
    u64 fg = 0;
    if (!parse_u64(q, fg)) {
        log::printf("usage: color [<fg> <bg>]   (ANSI codes 30-37/90-97, 40-47/100-107)\n");
        set_status(1);
        return;
    }
    p = skip_spaces(const_cast<char*>(q));
    const bool has_bg = *p != '\0';
    u64 bg = 0;
    const char* bg_text = p;
    if (has_bg && !parse_u64(bg_text, bg)) {
        log::printf("color: bad background code\n");
        set_status(1);
        return;
    }
    if (fg > 107 || (has_bg && bg > 107)) {
        log::printf("color: codes must be <= 107\n");
        set_status(1);
        return;
    }
    if (has_bg) {
        log::printf("\033[%llu;%llumcolor: fg=%llu bg=%llu\n",
                    static_cast<unsigned long long>(fg),
                    static_cast<unsigned long long>(bg),
                    static_cast<unsigned long long>(fg),
                    static_cast<unsigned long long>(bg));
    } else {
        log::printf("\033[%llumcolor: fg=%llu\n",
                    static_cast<unsigned long long>(fg),
                    static_cast<unsigned long long>(fg));
    }
    set_status(0);
}

void command_cpuid(char* args) {
    (void)args;
    cpu::print();
    set_status(0);
}

static void wait_for_disk_ops(const char* action) {
    if (!diskops::active()) return;
    log::printf("%s...\n", action);
    log::printf("Please wait while operations involving the disk or its files are completed, and processes are finished.\n");
    console::flush();
    u32 last_percent = 0xFFFFFFFFu;
    while (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        if (s.percent != last_percent) {
            last_percent = s.percent;
            log::printf("\r  %s: %u%% (%llu/%llu)   ",
                        s.name != nullptr ? s.name : "disk",
                        static_cast<unsigned>(s.percent),
                        static_cast<unsigned long long>(s.done),
                        static_cast<unsigned long long>(s.total));
            console::flush();
        }
        usb::hid::poll_input();
        cpu_halt();
    }
    log::printf("\r  completed: 100%%                              \n");
    console::flush();
}

void command_poweroff(char* args) {
    char* p = skip_spaces(args);
    const bool force = (strcmp(p, "--force") == 0 || strcmp(p, "-f") == 0);
    if (diskops::active() && !force) {
        diskops::request_shutdown(false);
        wait_for_disk_ops("Shutdown");
    } else if (diskops::active() && force) {
        const diskops::State s = diskops::snapshot();
        log::printf("WARNING: forcing poweroff during active disk operation (%s, %u%%)!\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        log::printf("WARNING: filesystem may be corrupted.\n");
    }
    log::printf("Shutdown...\n");
    log::printf("Syncing disks...\n");
    console::flush();
    (void)fat32::sync_all();
    log::printf("poweroff: shutting down...\n");
    console::flush();
    poweroff();
}

void command_alloc(char* args) {
    u64 count = 1;
    const char* p = args;
    if (*p != '\0' && !parse_u64(p, count)) {
        log::printf("usage: alloc [page-count]\n");
        return;
    }
    if (count == 0 || count > 4096) {
        log::printf("page count must be between 1 and 4096\n");
        return;
    }
    u64 address = phys::alloc_pages(static_cast<usize>(count));
    if (address == 0) {
        log::printf("allocation failed: not enough contiguous memory\n");
        return;
    }
    log::printf("allocated %llu page(s) at 0x%llx\n",
                static_cast<unsigned long long>(count),
                static_cast<unsigned long long>(address));
    log::printf("free pages now: %llu\n", static_cast<unsigned long long>(phys::free_pages()));
}

void command_free(char* args) {
    const char* p = args;
    u64 address = 0;
    if (!parse_u64(p, address)) {
        log::printf("usage: free <address> [page-count]\n");
        return;
    }
    u64 count = 1;
    if (*p != '\0' && !parse_u64(p, count)) {
        log::printf("usage: free <address> [page-count]\n");
        return;
    }
    if (address == 0 || (address & 0xFFF) != 0 || count == 0) {
        log::printf("address must be page aligned and count must be non-zero\n");
        return;
    }
    usize released = phys::free_pages(address, static_cast<usize>(count));
    if (released == 0) {
        log::printf("no allocated pages at 0x%llx\n",
                    static_cast<unsigned long long>(address));
        return;
    }
    log::printf("released %llu page(s) at 0x%llx\n",
                static_cast<unsigned long long>(released),
                static_cast<unsigned long long>(address));
    log::printf("free pages now: %llu\n", static_cast<unsigned long long>(phys::free_pages()));
}

void command_selftest(char* args) {
    (void)args;
    bool ok = true;

    constexpr usize heap_size = 1234;
    auto* memory = static_cast<u8*>(heap::kmalloc(heap_size));
    if (memory == nullptr) {
        log::printf("[selftest] heap allocation failed\n");
        ok = false;
    } else {
        for (usize i = 0; i < heap_size; ++i) memory[i] = static_cast<u8>(i * 31 + 7);
        for (usize i = 0; i < heap_size; ++i) {
            if (memory[i] != static_cast<u8>(i * 31 + 7)) { ok = false; break; }
        }
        heap::kfree(memory);
        log::printf("[selftest] heap: %s\n", ok ? "ok" : "pattern mismatch");
    }

    constexpr usize page_count = 8;
    u64 pages = phys::alloc_pages(page_count);
    if (pages == 0) {
        log::printf("[selftest] physical allocation failed\n");
        ok = false;
    } else {
        auto* bytes = reinterpret_cast<u8*>(pages);
        usize total = page_count * 4096;
        for (usize i = 0; i < total; ++i) bytes[i] = static_cast<u8>(i * 13 + 3);
        bool pattern_ok = true;
        for (usize i = 0; i < total; ++i) {
            if (bytes[i] != static_cast<u8>(i * 13 + 3)) { pattern_ok = false; break; }
        }
        if (!pattern_ok) ok = false;
        log::printf("[selftest] physical pages at 0x%llx: %s\n",
                    static_cast<unsigned long long>(pages),
                    pattern_ok ? "ok" : "pattern mismatch");
        phys::free_pages(pages, page_count);
    }

    log::printf("[selftest] %s\n", ok ? "PASS" : "FAIL");
}

struct Command {
    const char* name;
    void (*func)(char* args);
};

void command_lvm(char* args) {
    char* sub = skip_spaces(args);
    if (strcmp(sub, "selftest") == 0) {
        if (lvm::selftest()) {
            log::printf("WNKA-LVM SELFTEST PASS\n");
        } else {
            log::printf("WNKA-LVM SELFTEST FAIL\n");
            set_status(1);
        }
        return;
    }
    if (strcmp(sub, "info") == 0 || *sub == '\0') {
        log::printf("WnkaLVM %u: vendor=%04x device=%04x backend=%s\n",
                    lvm::VERSION, (unsigned)lvm::VENDOR_ID,
                    (unsigned)lvm::DEVICE_ID,
                    lvm::available() ? "ready" : "stopped");
        return;
    }
    log::printf("usage: lvm info|selftest\n");
    set_status(1);
}

void command_vmm(char* args) {
    char* sub = skip_spaces(args);
    if (strcmp(sub, "info") == 0 || *sub == '\0') {
        log::printf("WnkaVMM intel-vmx=%s\n",
                    vmm::available() ? "available" : "unavailable");
        return;
    }
    if (strcmp(sub, "selftest") == 0) {
        interrupts_disable();
        const bool ok = vmm::selftest();
        interrupts_enable();
        if (ok) {
            log::printf("WNKA-VMX SELFTEST PASS\n");
        } else {
            log::printf("WNKA-VMX SELFTEST FAIL\n");
            set_status(1);
        }
        return;
    }
    log::printf("usage: vmm info|selftest\n");
    set_status(1);
}

void command_echo(char* args) {
    log::printf("%s\n", args);
}

void command_clear(char* args) {
    (void)args;
    console::clear();
}

// The kernel's built-in editor is kept as a fallback under `wedit`; the
// regular editor names now run BusyBox vi from /bin.
void command_wedit(char* args) {
    char* path = skip_spaces(args);
    if (*path == '\0') {
        log::printf("usage: wedit <path>\n");
        set_status(1);
        return;
    }
    const bool saved = editor::run(path);
    set_status(saved ? 0 : 1);
}

void command_edit(char* args) {
    // Give vi a clean screen: leftover shell output would otherwise be treated
    // as editor rows until its first full redraw.
    console::clear();
    static constexpr char CLEAR_SEQUENCE[] = "\033[2J\033[H";
    log::write(CLEAR_SEQUENCE, sizeof(CLEAR_SEQUENCE) - 1);
    char invocation[MAX_LINE];
    const char prefix[] = "/bin/busybox vi";
    strncpy(invocation, prefix, sizeof(invocation) - 1);
    usize length = strlen(invocation);

    char* options = skip_spaces(args);
    if (*options != '\0') {
        if (length + 1 >= sizeof(invocation)) {
            log::printf("vi: command line too long\n");
            set_status(1);
            return;
        }
        invocation[length++] = ' ';
        const usize capacity = sizeof(invocation) - length - 1;
        strncpy(invocation + length, options, capacity);
        length += strlen(options);
        if (length >= sizeof(invocation)) length = sizeof(invocation) - 1;
    }
    invocation[length] = '\0';
    user_run(invocation);
}

void command_reboot(char* args) {
    char* p = skip_spaces(args);
    const bool force = (strcmp(p, "--force") == 0 || strcmp(p, "-f") == 0);
    if (diskops::active() && !force) {
        diskops::request_shutdown(true);
        wait_for_disk_ops("Restart");
    } else if (diskops::active() && force) {
        const diskops::State s = diskops::snapshot();
        log::printf("WARNING: forcing reboot during active disk operation (%s, %u%%)!\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        log::printf("WARNING: filesystem may be corrupted.\n");
    }
    log::printf("Restart...\n");
    log::printf("Syncing disks...\n");
    console::flush();
    (void)fat32::sync_all();
    console::flush();
    ::reboot();
}

void command_halt(char* args) {
    (void)args;
    ::halt_forever();
}

void command_ls(char* args) {
    vfs::list(*args == '\0' ? "." : args);
}

void user_run(char* args) {
    if (*args == '\0') {
        log::printf("usage: run <path>\n");
        set_status(1);
        return;
    }

    int exit_status;
    if (!user::exec(args, exit_status)) {
        log::printf("run: failed to execute '%s'\n", args);
        set_status(1);
        return;
    }

    log::printf("exited with status %d\n", exit_status);
    set_status(exit_status == 0 ? 0 : 1);
}

// Compile the bundled C demo with the in-guest TinyCC and then execute the
// generated static ELF through the same user::exec path as `run /...`.
void command_tcc_test(char* args) {
    (void)args;
    char compile[] =
        "/bin/tcc -nostdlib -static -Wl,-e,_start -o /mnt/tcc-test /tcc-test.c";
    user_run(compile);
    if (g_last_status != 0) return;

    char execute[] = "/mnt/tcc-test";
    user_run(execute);
}

// Same demo, but linked against the minimal static libc in /tcc/libc.a: no
// -nostdlib and no raw syscall helpers in the source.
void command_tcc_libc_test(char* args) {
    (void)args;
    char compile[] = "/bin/tcc -static -o /mnt/tcc-libc-test /tcc-libc-test.c";
    user_run(compile);
    if (g_last_status != 0) return;

    char execute[] = "/mnt/tcc-libc-test";
    user_run(execute);
}

// Compile a native C program with guest TinyCC against WBLibC instead of
// /tcc/libc.a.  crt0.o and libwblibc.a are published in /wblibc by the
// WBLibC build; TCC has no -T option, so the weak BSS symbols in crt0 resolve
// to zero and the kernel's zeroed pages are sufficient.
void command_tcc_wblibc_test(char* args) {
    (void)args;
    char compile[] =
        "/bin/tcc -nostdlib -static -Wl,-e,_start -I/wblibc/include "
        "-o /mnt/tcc-wblibc /tcc-wblibc-test.c /wblibc/crt0.o "
        "/wblibc/libwblibc.a";
    user_run(compile);
    if (g_last_status != 0) return;

    char execute[] = "/mnt/tcc-wblibc";
    user_run(execute);
}

// --- Preemptive multitasking demo ---------------------------------------

void demo_task_a() {
    for (int i = 0; i < 8; ++i) {
        if (task::kill_pending()) {
            log::printf("[task A] killed\n");
            task::exit(1);
        }
        log::printf("[task A] step %d\n", i);
        for (volatile u64 d = 0; d < 3000000; d = d + 1) {
        }
    }
    task::exit(0);
}

void demo_task_b() {
    for (int i = 0; i < 8; ++i) {
        if (task::kill_pending()) {
            log::printf("[task B] killed\n");
            task::exit(1);
        }
        log::printf("[task B] step %d\n", i);
        for (volatile u64 d = 0; d < 3000000; d = d + 1) {
        }
    }
    task::exit(0);
}

void command_spawn(char* args) {
    (void)args;
    // The two demo tasks run at different priority levels so `tasks` shows
    // the hierarchy: A is High, B is Low (it ages up to avoid starvation).
    task::Task* a = task::create(demo_task_a, task::Priority::High);
    task::Task* b = task::create(demo_task_b, task::Priority::Low);
    if (a != nullptr && b != nullptr) {
        log::printf("spawned tasks %d (high) and %d (low)\n", a->pid, b->pid);
    } else {
        log::printf("spawn: no free task slots\n");
        if (a != nullptr) a->state = task::TaskState::Unused;
        if (b != nullptr) b->state = task::TaskState::Unused;
    }
}

void command_tasks(char* args) {
    (void)args;
    log::printf("pid  state    priority(eff) cpu exit\n");
    for (usize i = 0; i < task::count(); ++i) {
        const task::Task* t = task::at(i);
        if (t == nullptr || t->state == task::TaskState::Unused) continue;
        const char* state = "unused";
        switch (t->state) {
            case task::TaskState::Reserved: state = "reserved"; break;
            case task::TaskState::Ready:    state = "ready";    break;
            case task::TaskState::Running:  state = "running";  break;
            case task::TaskState::Zombie:   state = "zombie";   break;
            case task::TaskState::Sleeping: state = "sleep";    break;
            default: break;
        }
        log::printf("%-4d %-8s %-8s (%u) %-3d %d\n", t->pid, state,
                    task::priority_name(t->priority),
                    static_cast<unsigned>(t->effective_priority),
                    t->last_cpu, t->exit_code);
    }
}

void command_prio(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("Priority levels: 0 idle, 1 low, 2 normal, 3 high, "
                    "4 realtime\n");
        log::printf("Usage: prio <pid> [level]   (level optional to query)\n");
        return;
    }

    const char* q = p;
    u64 raw_pid = 0;
    if (!parse_u64(q, raw_pid)) {
        log::printf("prio: bad pid '%s'\n", p);
        return;
    }
    task::Task* t = task::find(static_cast<task::Pid>(raw_pid));
    if (t == nullptr) {
        log::printf("prio: no task %llu\n",
                    static_cast<unsigned long long>(raw_pid));
        return;
    }

    char* level = skip_spaces(const_cast<char*>(q));
    if (*level == '\0') {
        log::printf("task %d: priority=%s effective=%u wait=%u\n", t->pid,
                    task::priority_name(t->priority),
                    static_cast<unsigned>(t->effective_priority),
                    static_cast<unsigned>(t->wait_ticks));
        return;
    }

    task::Priority parsed;
    if (!task::parse_priority(level, parsed)) {
        log::printf("prio: unknown level '%s' (idle|low|normal|high|rt)\n",
                    level);
        return;
    }
    task::set_priority(t->pid, parsed);
    log::printf("task %d: priority -> %s\n", t->pid,
                task::priority_name(parsed));
}

void command_kill(char* args) {
    char* p = skip_spaces(args);
    bool force_all = false;
    if (strncmp(p, "-a", 2) == 0 && (p[2] == '\0' || p[2] == ' ')) {
        force_all = true;
        p = skip_spaces(p + 2);
    }
    if (force_all) {
        task::kill_all();
        // A task inside user::exec() cannot check the cooperative flag while
        // it runs in ring 3, so also terminate any active user program.
        if (user::active()) user::terminate(-15);
        log::printf("kill: termination requested for all background tasks\n");
        set_status(0);
        return;
    }
    if (*p == '\0') {
        log::printf("usage: kill <pid> | kill -a\n");
        set_status(1);
        return;
    }
    const char* q = p;
    u64 raw_pid = 0;
    if (!parse_u64(q, raw_pid)) {
        log::printf("kill: bad pid '%s'\n", p);
        set_status(1);
        return;
    }
    if (raw_pid == 0) {
        log::printf("kill: the shell (pid 0) cannot be killed\n");
        set_status(1);
        return;
    }
    if (!task::kill(static_cast<task::Pid>(raw_pid))) {
        log::printf("kill: no such task %llu\n",
                    static_cast<unsigned long long>(raw_pid));
        set_status(1);
        return;
    }
    // If the target task is currently executing a ring-3 program, the
    // cooperative flag cannot be observed there; unwind it via user::terminate.
    if (user::active()) user::terminate(-15);
    log::printf("kill: termination requested for task %llu\n",
                static_cast<unsigned long long>(raw_pid));
    set_status(0);
}

void command_wait(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("usage: wait <pid>\n");
        set_status(1);
        return;
    }
    const char* q = p;
    u64 raw_pid = 0;
    if (!parse_u64(q, raw_pid)) {
        log::printf("wait: bad pid '%s'\n", p);
        set_status(1);
        return;
    }
    const task::Pid pid = static_cast<task::Pid>(raw_pid);
    if (pid == 0) {
        log::printf("wait: cannot wait for the shell\n");
        set_status(1);
        return;
    }
    while (task::alive(pid)) {
        task::sleep_ticks(1);
    }
    task::Task* t = task::find(pid);
    log::printf("wait: task %d finished (exit %d)\n", pid,
                t != nullptr ? t->exit_code : 0);
    set_status(0);
}

void command_ps(char* args) {
    (void)args;
    log::printf("PID  STATE    PRIO(eff)  CPU  EXIT  NAME\n");
    for (usize i = 0; i < task::count(); ++i) {
        const task::Task* t = task::at(i);
        if (t == nullptr || t->state == task::TaskState::Unused) continue;
        const char* state = "?";
        switch (t->state) {
            case task::TaskState::Reserved: state = "reserved"; break;
            case task::TaskState::Ready:    state = "ready";    break;
            case task::TaskState::Running:  state = "running";  break;
            case task::TaskState::Zombie:   state = "zombie";   break;
            case task::TaskState::Sleeping: state = "sleep";    break;
            default: break;
        }
        const char* name = i == 0 ? "shell" : "task";
        log::printf("%-4d %-8s %-4s (%u)   %-3d  %-5d %s\n", t->pid, state,
                    task::priority_name(t->priority),
                    static_cast<unsigned>(t->effective_priority),
                    t->last_cpu, t->exit_code, name);
    }
    set_status(0);
}

void split_word(char*& p, char*& word) {
    p = skip_spaces(p);
    word = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
    if (*p != '\0') *p++ = '\0';
}

void command_config(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        config::list();
        log::printf("Usage: config list | show <path> | get <path> <key> | "
                    "set <path> <key> <value> | bool <path> <key>\n");
        return;
    }

    char* sub = nullptr;
    split_word(p, sub);
    if (strcmp(sub, "list") == 0) {
        config::list();
        return;
    }

    char* path = nullptr;
    split_word(p, path);
    if (*path == '\0') {
        log::printf("config: missing path\n");
        return;
    }

    if (strcmp(sub, "show") == 0) {
        vfs::Node* node = vfs::resolve(path);
        if (node == nullptr || node->type != vfs::NodeType::File) {
            log::printf("config: '%s' not found\n", path);
            return;
        }
        const char* data = reinterpret_cast<const char*>(node->data);
        if (data == nullptr && node->size != 0) {
            log::printf("config: cannot read '%s'\n", path);
            return;
        }
        log::printf("--- %s ---\n", path);
        if (node->size != 0) log::write(data, node->size);
        if (node->size == 0 || data[node->size - 1] != '\n') log::printf("\n");
        return;
    }

    char* key = nullptr;
    split_word(p, key);
    if (*key == '\0') {
        log::printf("config: missing key\n");
        return;
    }

    if (strcmp(sub, "get") == 0) {
        char value[96];
        if (config::read_value(path, key, value, sizeof(value))) {
            log::printf("%s: %s=%s\n", path, key, value);
        } else {
            log::printf("%s: no key '%s'\n", path, key);
        }
        return;
    }

    if (strcmp(sub, "bool") == 0) {
        const bool value = config::read_bool(path, key, false);
        log::printf("%s: %s=%d\n", path, key, value ? 1 : 0);
        return;
    }

    if (strcmp(sub, "set") == 0) {
        char* value = skip_spaces(p);
        if (*value == '\0') {
            log::printf("config: missing value\n");
            return;
        }
        if (config::write_value(path, key, value)) {
            log::printf("%s: %s=%s (RAM only)\n", path, key, value);
        } else {
            log::printf("config: cannot write '%s'\n", path);
        }
        return;
    }

    log::printf("config: unknown command '%s'\n", sub);
    log::printf("Usage: config list | show <path> | get <path> <key> | "
                "set <path> <key> <value> | bool <path> <key>\n");
}

void command_pci(char* args) {
    (void)args;
    log::printf("bus:dev.func vendor:device class        pci-class bar0        "
                "bar4        irq\n");
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* d = device::at(i);
        if (d == nullptr || d->bus != device::BusType::PCI) continue;
        const u32 class_reg =
            pci::read_config(d->bus_num, d->slot, d->func, 8);
        const u32 bar4 =
            pci::read_config(d->bus_num, d->slot, d->func, 0x20);
        log::printf("%-11s %04x:%04x class=%-10s %02x:%02x:%02x bar0=0x%08x "
                    "bar4=0x%08x irq=%u\n",
                    d->name,
                    static_cast<unsigned>(d->vendor_id),
                    static_cast<unsigned>(d->device_id),
                    device::class_name(d->cls),
                    static_cast<unsigned>((class_reg >> 24) & 0xFF),
                    static_cast<unsigned>((class_reg >> 16) & 0xFF),
                    static_cast<unsigned>((class_reg >> 8) & 0xFF),
                    static_cast<unsigned>(d->bar[0]),
                    static_cast<unsigned>(bar4),
                    static_cast<unsigned>(d->irq));
    }
    log::printf("%llu PCI device(s)\n", static_cast<unsigned long long>(device::count()));
}

void command_devices(char* args) {
    (void)args;

    if (args != nullptr && strcmp(args, "hash") == 0) {
        device::set_algorithm(device::LookupAlgorithm::Hash);
        log::printf("Lookup algorithm: hash\n");
    } else if (args != nullptr && strcmp(args, "linear") == 0) {
        device::set_algorithm(device::LookupAlgorithm::Linear);
        log::printf("Lookup algorithm: linear\n");
    } else if (args != nullptr && strcmp(args, "bench") == 0) {
        // Compare probe counts of both algorithms on a fixed lookup.
        device::set_algorithm(device::LookupAlgorithm::Linear);
        device::find_by_name("pci0:2.0");
        const usize linear_probes = device::last_probe_count();
        device::set_algorithm(device::LookupAlgorithm::Hash);
        device::find_by_name("pci0:2.0");
        const usize hash_probes = device::last_probe_count();
        log::printf("find 'pci0:2.0': linear=%llu probe(s), hash=%llu probe(s)\n",
                    static_cast<unsigned long long>(linear_probes),
                    static_cast<unsigned long long>(hash_probes));
        return;
    }

    log::printf("name          class        vendor:device  driver\n");
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* d = device::at(i);
        if (d == nullptr) continue;
        log::printf("%-13s %-12s %04x:%04x      %s\n", d->name,
                    device::class_name(d->cls),
                    static_cast<unsigned>(d->vendor_id),
                    static_cast<unsigned>(d->device_id),
                    d->driver != nullptr ? d->driver->name : "(none)");
    }
    const char* algo_now = device::algorithm() == device::LookupAlgorithm::Hash ? "hash" : "linear";
    log::printf("%llu device(s), lookup=%s\n",
                static_cast<unsigned long long>(device::count()), algo_now);
}

// Shared: lists the partitions of the SATA disk (used by lsblk / mount).
void print_partitions(usize disk_index = 0) {
    fat32::PartitionInfo parts[32];
    u32 count = 0;
    if (disk_index >= block::count() ||
        !fat32::list_partitions(disk_index, parts, 32, &count)) {
        log::printf("lsblk: failed to read the partition table\n");
        return;
    }
    const block::BlockDevice* dev = block::at(disk_index);
    if (dev == nullptr) return;
    log::printf("%s: '%s' %llu sectors (%llu MiB)\n", dev->name, dev->name,
                static_cast<unsigned long long>(dev->sector_count),
                static_cast<unsigned long long>(
                    dev->sector_count * 512 / (1024 * 1024)));
    if (count == 0) {
        log::printf("  (no partition table — whole disk usable)\n");
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        const fat32::PartitionInfo& p = parts[i];
        const char* kind = p.gpt
                               ? (p.esp ? "GPT ESP"
                                        : (p.basic_data ? "GPT data" : "GPT"))
                               : "MBR";
        char type[8] = {0};
        if (!p.gpt) {
            type[0] = '0';
            type[1] = 'x';
            const u8 t = p.mbr_type >> 4;
            const u8 b = p.mbr_type & 0xF;
            type[2] = static_cast<char>(t < 10 ? '0' + t : 'A' + t - 10);
            type[3] = static_cast<char>(b < 10 ? '0' + b : 'A' + b - 10);
        }
        log::printf("  p%u: %s%-6s LBA %llu..%llu  (%llu MiB)\n",
                    i + 1, kind, p.gpt ? "" : type,
                    static_cast<unsigned long long>(p.start_lba),
                    static_cast<unsigned long long>(
                        p.start_lba + p.sectors - 1),
                    static_cast<unsigned long long>(p.sectors * 512 /
                                                    (1024 * 1024)));
    }
}

void command_lsblk(char* args) {
    (void)args;
    if (!ahci::present()) {
        log::printf("No SATA disk available.\n");
        return;
    }
    for (usize i = 0; i < block::count(); ++i) print_partitions(i);
}

// Parses one device token: "sda", "sda2", "p2", "/dev/sda2", "2".
// For "sda" (no number) *have_part stays false, meaning the whole disk.
bool parse_mount_device(const char* token, usize len, usize& disk_index,
                        u32& part, bool& have_part) {
    disk_index = 0;
    have_part = false;
    part = 0;
    if (len > 5 && strncmp(token, "/dev/", 5) == 0) {
        token += 5;
        len -= 5;
    }
    if (len == 0) return false;

    char name[32];
    if (len >= sizeof(name)) return false;
    memcpy(name, token, len);
    name[len] = '\0';

    const char* p = name;
    if ((p[0] == 's' || p[0] == 'S') &&
        (p[1] == 'd' || p[1] == 'D') &&
        p[2] >= 'a' && p[2] <= 'z') {
        disk_index = static_cast<usize>(p[2] - 'a');
        p += 3;
        if (*p == '\0') return disk_index < ahci::disk_count();
    } else if (p[0] == 'p' || p[0] == 'P') {
        ++p;
    }
    if (*p == '\0') return false;

    u64 value = 0;
    if (!parse_u64(p, value) || *p != '\0') return false;
    part = static_cast<u32>(value);
    have_part = true;
    return disk_index < ahci::disk_count();
}

void command_mount(char* args) {
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("mount: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    if (!ahci::present()) {
        log::printf("No SATA disk available.\n");
        return;
    }

    // Linux-style:
    //   mount sda2                 -> partition 2 becomes the VFS root
    //   mount /dev/sda2 /mnt/p2    -> partition 2 is mounted at /mnt/p2
    //   mount /mnt/p2              -> same, partition number from the path
    //   mount p2 /mnt/p2           -> same
    usize disk_index = 0;
    u32 part = 0;
    bool have_part = false;
    bool have_device = false;
    char target[256];
    usize target_len = 0;
    bool have_target = false;

    const char* p = args;
    while (p != nullptr && *p != '\0') {
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0') break;

        if (*p == '-') {
            if (p[1] == 'p' || p[1] == 'P') {
                p += 2;
                u64 v;
                if (!parse_u64(p, v)) {
                    log::printf("Usage: mount [pN|sdaN|/dev/sdaN] "
                                "[target] [-p N]\n");
                    return;
                }
                part = static_cast<u32>(v);
                have_part = true;
                continue;
            }
            if (p[1] == 't' || p[1] == 'T') {
                p += 2;
                while (*p == ' ' || *p == '\t') ++p;
                while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
                continue;
            }
            log::printf("Usage: mount [pN|sdaN|/dev/sdaN] [target] [-p N]\n");
            return;
        }

        const char* start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
        const usize len = static_cast<usize>(p - start);
        const bool is_dev_path =
            len > 5 && strncmp(start, "/dev/", 5) == 0;

        // An absolute path that is not /dev/... is the mount point.
        if (!is_dev_path &&
            (start[0] == '/' ||
             (len >= 3 && strncmp(start, "mnt", 3) == 0))) {
            if (have_target) {
                log::printf("mount: only one target directory is supported\n");
                return;
            }
            if (len + 1 > sizeof(target)) {
                log::printf("mount: target path is too long\n");
                return;
            }
            memcpy(target, start, len);
            target[len] = '\0';
            target_len = len;
            have_target = true;
            continue;
        }

        if (!parse_mount_device(start, len, disk_index, part, have_part)) {
            log::printf("mount: cannot parse device '%.*s'\n",
                        static_cast<int>(len), start);
            return;
        }
        have_device = true;
    }

    // mount /mnt/p2: take the partition number from the last path component,
    // but only when no device was given explicitly.
    if (have_target && !have_part && !have_device && target_len != 0) {
        const char* name = target;
        for (const char* q = target; *q != '\0'; ++q) {
            if (*q == '/') name = q + 1;
        }
        if (*name != '\0') {
            usize tmp_disk = 0;
            u32 tmp_part = 0;
            bool tmp_have = false;
            if (parse_mount_device(name, strlen(name), tmp_disk, tmp_part,
                                   tmp_have) &&
                tmp_have) {
                disk_index = tmp_disk;
                part = tmp_part;
                have_part = true;
            }
        }
    }

    if (have_target) {
        bool ok;
        if (have_part) {
            if (part == 0) {
                log::printf("mount: partition number must be 1..N\n");
                return;
            }
            ok = fat32::mount_partition_at(disk_index, part, target);
        } else {
            ok = fat32::mount_at(disk_index, target);
        }
        if (!ok) {
            log::printf("mount: failed to mount at '%s'. Partitions:\n",
                        target);
            print_partitions();
            return;
        }
        const block::BlockDevice* mounted_dev = block::at(disk_index);
        const char* mounted_name = mounted_dev == nullptr ? "disk" : mounted_dev->name;
        log::printf("Mounted %s%s at %s as FAT32.\n",
                    mounted_name, have_part ? "N" : "", target);
        if (have_part) {
            log::printf("  device: sda%u (p%u)\n",
                        static_cast<unsigned>(part),
                        static_cast<unsigned>(part));
        }
        return;
    }

    if (!have_part && !have_device) {
        if (fat32::mounted()) {
            log::printf("%llu FAT32 volume(s) mounted. Partitions:\n",
                        static_cast<unsigned long long>(fat32::mount_count()));
        } else {
            log::printf("Usage: mount [pN|sdaN] [target]\n");
        }
        print_partitions(disk_index);
        return;
    }

    if (!have_part) {
        // Whole disk / auto-detected first data volume.
        if (!fat32::mount(disk_index)) {
            log::printf("mount failed. Partitions:\n");
            print_partitions(disk_index);
            return;
        }
        vfs::print_cwd();
        log::printf("\n");
        log::printf("Mounted disk (whole-disk/auto volume) as FAT32.\n");
        return;
    }

    if (part == 0) {
        log::printf("mount: partition number must be 1..N\n");
        return;
    }
    if (!fat32::mount_partition(disk_index, part)) {
        log::printf("mount: sda%u failed.\n", static_cast<unsigned>(part));
        return;
    }
    vfs::print_cwd();
    log::printf("\n");
    log::printf("Mounted sda%u (p%u) as FAT32.\n",
                static_cast<unsigned>(part), static_cast<unsigned>(part));
}

void command_sync(char* args) {
    (void)args;
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("sync: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    log::printf("sync: flushing FAT32 volumes...\n");
    console::flush();
    const bool ok = fat32::sync_all();
    if (!ok) {
        log::printf("sync: some volumes could not be fully flushed.\n");
        return;
    }
    log::printf("sync: done.\n");
}

void command_umount(char* args) {
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("umount: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    char* target = skip_spaces(args);
    if (!fat32::mounted()) {
        log::printf("umount: nothing is mounted.\n");
        return;
    }
    (void)fat32::sync_all();
    if (*target != '\0') {
        if (!fat32::unmount_at(target)) {
            log::printf("umount: '%s' is not a directory mount.\n", target);
            return;
        }
        log::printf("umount: detached '%s'.\n", target);
    } else {
        if (!fat32::unmount()) {
            log::printf("umount: nothing was mounted.\n");
            return;
        }
        log::printf("umount: all FAT32 volumes detached.\n");
    }
    vfs::print_cwd();
    log::printf("\n");
}

void command_mkfs(char* args) {
    (void)args;
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("mkfs: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    if (!ahci::present()) {
        log::printf("No SATA disk available.\n");
        return;
    }
    // Arguments: "-n N" create N GPT partitions; "-p N" format partition N;
    // none: format the auto-detected volume (first partition / whole disk).
    u32 part = 0;
    u32 create = 0;
    bool have_part = false;
    bool have_create = false;
    bool assume_yes = false;
    bool layout_flag = false;
    const char* p = args;
    while (p != nullptr && *p != '\0') {
        while (*p == ' ') ++p;
        if (*p != '-') break;
        const char flag = p[1];
        if (flag == 'y' || flag == 'Y') {
            assume_yes = true;
            p += 2;
            continue;
        }
        if (flag == 'l' || flag == 'L') {
            layout_flag = true;
            p += 2;
            continue;
        }
        if (flag == 'n' || flag == 'N' || flag == 'p' || flag == 'P') {
            p += 2;
            u64 v;
            if (!parse_u64(p, v)) {
                log::printf("Usage: mkfs [-n <count> | -p <part>] "
                            "[-y] [-l]\n");
                return;
            }
            if (flag == 'n' || flag == 'N') {
                create = static_cast<u32>(v);
                have_create = true;
            } else {
                part = static_cast<u32>(v);
                have_part = true;
            }
            continue;
        }
        log::printf("Usage: mkfs [-n <count> | -p <part>] [-y] [-l]\n");
        return;
    }
    if (have_create && have_part) {
        log::printf("mkfs: -n and -p cannot be combined.\n");
        return;
    }

    bool make_layout = layout_flag;
    if (!assume_yes && !layout_flag) {
        log::printf("Create standard structure (/bin /sys /log /mnt)? (y/N): ");
        char answer[8];
        read_confirmation(answer, sizeof(answer));
        make_layout = strcmp(answer, "y") == 0 ||
                      strcmp(answer, "Y") == 0 ||
                      strcmp(answer, "yes") == 0 ||
                      strcmp(answer, "YES") == 0;
    }

    log::printf("WARNING: this will erase data!\n");
    bool ok;
    if (have_create) {
        ok = fat32::create_partitions(block::selected(), create, make_layout);
    } else if (have_part) {
        ok = fat32::format_partition(block::selected(), part);
    } else {
        ok = fat32::format(block::selected());
    }
    if (!ok) {
        log::printf("mkfs failed.\n");
        return;
    }
    if (make_layout && !have_create) {
        diskops::Guard layout_guard("mkfs-layout", 0);
        vfs::create_standard_layout();
    }
    if (make_layout) {
        log::printf("Standard structure created on the new volume.\n");
    }
    vfs::print_cwd();
    log::printf("\n");
    log::printf("Formatted and mounted FAT32.\n");

    if (diskops::shutdown_requested()) {
        const bool reboot = diskops::shutdown_is_reboot();
        diskops::clear_shutdown_request();
        log::printf("%s...\n", reboot ? "Restart" : "Shutdown");
        log::printf("Syncing disks...\n");
        console::flush();
        (void)fat32::sync_all();
        console::flush();
        if (reboot) {
            ::reboot();
        } else {
            poweroff();
        }
    }
}

u8 g_disk_buffer[512];

void command_root(char* args) {
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("root: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    if (args != nullptr && strcmp(args, "rd") == 0) {
        (void)fat32::sync_all();
        if (fat32::mounted()) {
            fat32::unmount(); // also switches to the default root
        } else {
            vfs::switch_root(vfs::default_root());
        }
        vfs::set_root_backed(false);
        log::printf("Root: ram-disk (initrd)\n");
        vfs::print_cwd();
        log::printf("\n");
        return;
    }
    if (args != nullptr && *args != '\0') {
        usize disk_index = 0;
        u32 part = 0;
        bool have_part = false;
        if (parse_mount_device(args, strlen(args), disk_index, part, have_part)) {
            if (!ahci::present()) {
                log::printf("No SATA disk available.\n");
                return;
            }
            (void)fat32::sync_all();
            const bool ok = (have_part && part != 0)
                                ? fat32::mount_partition(disk_index, part)
                                : fat32::mount(disk_index);
            if (!ok) {
                log::printf("fat32: mount failed.\n");
                return;
            }
            log::printf("Root: %s (FAT32 writable)\n", args);
            vfs::print_cwd();
            log::printf("\n");
            return;
        }
    }
    log::printf("Usage: root rd|sda|sdaN|pN\n");
}

void command_df(char* args) {
    (void)args;
    const usize mounts = fat32::mount_count();
    if (mounts == 0) {
        log::printf("No FAT32 volume mounted (use: root sda).\n");
        return;
    }
    log::printf("Filesystem      Mount          Size      Used      Free\n");
    for (usize i = 0; i < mounts; ++i) {
        fat32::VolumeStats info;
        char path[256];
        bool is_root = false;
        if (!fat32::mount_info(i, &info, path, sizeof(path), &is_root)) continue;

        fat32::VolumeStats stats;
        if (!fat32::stats_at(path, &stats)) {
            log::printf("%-15s %-12s (failed to read FAT)\n", "fat32", path);
            continue;
        }
        const u64 cluster_bytes = stats.bytes_per_cluster;
        const u64 total_mb = static_cast<u64>(stats.total_clusters) *
                             cluster_bytes / (1024 * 1024);
        const u64 free_mb = static_cast<u64>(stats.free_clusters) *
                            cluster_bytes / (1024 * 1024);
        const u64 used_mb = total_mb > free_mb ? total_mb - free_mb : 0;
        char label[32];
        if (is_root) {
            strcpy(label, "fat32 (root)");
        } else {
            strcpy(label, "fat32");
        }
        log::printf("%-15s %-12s %6lluMiB %6lluMiB %6lluMiB\n", label, path,
                    static_cast<unsigned long long>(total_mb),
                    static_cast<unsigned long long>(used_mb),
                    static_cast<unsigned long long>(free_mb));
    }
    log::printf("%llu volume(s) mounted.\n",
                static_cast<unsigned long long>(mounts));
}

void command_disk(char* args) {
    if (!ahci::present()) {
        log::printf("No SATA disk found.\n");
        return;
    }
    if (strncmp(args, "select", 6) == 0) {
        char* p = skip_spaces(args + 6);
        if (*p == '\0') {
            const block::BlockDevice* dev = block::at(block::selected());
            log::printf("Selected disk: %s (index %llu)\n",
                        dev != nullptr ? dev->name : "(none)",
                        static_cast<unsigned long long>(block::selected()));
            return;
        }
        usize index = block::count();
        if (p[0] == 's' && p[1] == 'd' && p[2] >= 'a' && p[2] <= 'z') {
            index = static_cast<usize>(p[2] - 'a');
        } else {
            const char* q = p;
            u64 value = 0;
            if (parse_u64(q, value)) index = static_cast<usize>(value);
        }
        if (!block::select(index)) {
            log::printf("disk select: no device '%s'\n", p);
            return;
        }
        const block::BlockDevice* dev = block::at(index);
        log::printf("Selected disk: %s (%llu MiB)\n",
                    dev != nullptr ? dev->name : "?",
                    static_cast<unsigned long long>(
                        dev != nullptr ? dev->sector_count * 512 / (1024 * 1024)
                                       : 0));
        return;
    }
    if (strncmp(args, "read", 4) == 0) {
        u64 lba = 0;
        const char* p = args + 4;
        while (*p == ' ') ++p;
        bool any = false;
        while (*p >= '0' && *p <= '9') {
            lba = lba * 10 + static_cast<u64>(*p - '0');
            ++p;
            any = true;
        }
        if (!any) {
            log::printf("Usage: disk read <lba>\n");
            return;
        }
        if (!block::read(lba, 1, g_disk_buffer)) {
            log::printf("disk: read at LBA %llu failed\n",
                        static_cast<unsigned long long>(lba));
            return;
        }
        log::printf("LBA %llu:\n", static_cast<unsigned long long>(lba));
        for (usize row = 0; row < 512; row += 16) {
            log::printf("%03llx ", static_cast<unsigned long long>(row));
            for (usize i = 0; i < 16; ++i) {
                log::printf("%02x ", static_cast<unsigned>(g_disk_buffer[row + i]));
            }
            log::printf(" ");
            for (usize i = 0; i < 16; ++i) {
                const char c = static_cast<char>(g_disk_buffer[row + i]);
                log::printf("%c", (c >= ' ' && c <= '~') ? c : '.');
            }
            log::printf("\n");
        }
        return;
    }
    if (strncmp(args, "write", 5) == 0) {
        // disk write <lba> <text>: writes the text into the sector's first
        // bytes and fills the rest with spaces so the change is visible.
        u64 lba = 0;
        const char* p = args + 5;
        while (*p == ' ') ++p;
        bool any = false;
        while (*p >= '0' && *p <= '9') {
            lba = lba * 10 + static_cast<u64>(*p - '0');
            ++p;
            any = true;
        }
        while (*p == ' ') ++p;
        if (!any || *p == '\0') {
            log::printf("Usage: disk write <lba> <text>\n");
            return;
        }
        memset(g_disk_buffer, ' ', sizeof(g_disk_buffer));
        const usize text_len = strlen(p);
        memcpy(g_disk_buffer, p, text_len < 512 ? text_len : 512);
        if (!block::write(lba, 1, g_disk_buffer)) {
            log::printf("disk: write at LBA %llu failed\n",
                        static_cast<unsigned long long>(lba));
            return;
        }
        // Verify by reading the sector back.
        memset(g_disk_buffer, 0, sizeof(g_disk_buffer));
        if (!block::read(lba, 1, g_disk_buffer)) {
            log::printf("disk: verify read at LBA %llu failed\n",
                        static_cast<unsigned long long>(lba));
            return;
        }
        bool match = text_len <= 512 &&
                     memcmp(g_disk_buffer, p, text_len) == 0;
        log::printf("disk: wrote %llu byte(s) at LBA %llu, verify %s\n",
                    static_cast<unsigned long long>(text_len),
                    static_cast<unsigned long long>(lba),
                    match ? "ok" : "MISMATCH");
        return;
    }

    const block::BlockDevice* selected = block::at(block::selected());
    if (selected == nullptr) {
        log::printf("No block disk selected.\n");
        return;
    }
    log::printf("SATA disk : '%s'\n", selected->name);
    log::printf("Sectors   : %llu\n",
                static_cast<unsigned long long>(selected->sector_count));
    log::printf("Size      : %llu MiB\n",
                static_cast<unsigned long long>(selected->sector_count * 512 / (1024 * 1024)));
    log::printf("Usage     : disk read <lba> | disk write <lba> <text>\n");
}

void command_cd(char* args) {
    if (!vfs::change_directory(args)) {
        log::printf("Directory '%s' not found.\n", *args == '\0' ? "/" : args);
        set_status(1);
    }
}

void command_pwd(char* args) {
    (void)args;
    vfs::print_cwd();
    log::printf("\n");
}

void command_cat(char* args) {
    if (*args == '\0') {
        log::printf("usage: cat <path>\n");
        set_status(1);
        return;
    }

    vfs::Node* node = vfs::resolve(args);
    if (node == nullptr) {
        log::printf("Path '%s' not found.\n", args);
        set_status(1);
        return;
    }
    if (node->type != vfs::NodeType::File) {
        log::printf("'%s' is a directory.\n", args);
        set_status(1);
        return;
    }
    // Dynamic files (for example /proc/modules) are generated lazily.  The
    // syscall path refreshes them at offset 0; the shell must do the same.
    if (vfs::is_dynamic(node) && !vfs::refresh_node(node)) {
        log::printf("cat: cannot refresh '%s'\n", args);
        set_status(1);
        return;
    }

    log::printf("%.*s", static_cast<int>(node->size), reinterpret_cast<const char*>(node->data));
    if (node->size == 0 || node->data[node->size - 1] != '\n') log::printf("\n");
}

void command_stat(char* args) {
    if (*args == '\0') {
        log::printf("usage: stat <path>\n");
        set_status(1);
        return;
    }
    vfs::Node* node = vfs::resolve(args);
    if (node == nullptr) {
        log::printf("Path '%s' not found.\n", args);
        set_status(1);
        return;
    }
    vfs::print_info(node);
}

bool split_path_and_text(char* args, char*& path, char*& text) {
    path = args;
    text = path;
    while (*text != '\0' && *text != ' ' && *text != '\t') ++text;
    if (*text != '\0') {
        *text++ = '\0';
        text = skip_spaces(text);
    }
    return *path != '\0';
}

void command_touch(char* args) {
    if (*args == '\0') {
        log::printf("usage: touch <path>\n");
        set_status(1);
        return;
    }
    vfs::Node* node = vfs::resolve(args);
    if (node != nullptr) {
        log::printf("'%s' already exists.\n", args);
        set_status(1);
        return;
    }
    if (!vfs::create_file(args)) {
        log::printf("Cannot create '%s'.\n", args);
        set_status(1);
        return;
    }
    log::printf("created '%s'\n", args);
}

void command_mkdir(char* args) {
    if (*args == '\0') {
        log::printf("usage: mkdir <path>\n");
        set_status(1);
        return;
    }
    vfs::Node* node = vfs::resolve(args);
    if (node != nullptr) {
        log::printf("'%s' already exists.\n", args);
        set_status(1);
        return;
    }
    if (!vfs::create_directory(args)) {
        log::printf("Cannot create directory '%s'.\n", args);
        set_status(1);
        return;
    }
    log::printf("created directory '%s'\n", args);
}

void write_command(char* args, bool append) {
    char* path = nullptr;
    char* text = nullptr;
    if (!split_path_and_text(args, path, text)) {
        log::printf("usage: %s <path> <text>\n", append ? "append" : "write");
        set_status(1);
        return;
    }
    if (!vfs::write_file(path, text, strlen(text), append)) {
        log::printf("Cannot write to '%s'.\n", path);
        set_status(1);
        return;
    }
    vfs::Node* node = vfs::resolve(path);
    const usize size = node != nullptr ? node->size : 0;
    log::printf("%s '%s' (%llu byte%s)\n", append ? "appended to" : "wrote", path,
                static_cast<unsigned long long>(size), size == 1 ? "" : "s");
}

void command_write(char* args) {
    write_command(args, false);
}

void command_append(char* args) {
    write_command(args, true);
}

// --- cp / mv ------------------------------------------------------------

bool split_two_args(char* args, char*& first, char*& second) {
    char* p = skip_spaces(args);
    first = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') ++p;
    if (*p != '\0') {
        *p++ = '\0';
        second = skip_spaces(p);
    } else {
        second = nullptr;
    }
    return *first != '\0' && second != nullptr && *second != '\0';
}

bool last_path_component(const char* path, char* out, usize capacity) {
    const char* base = path;
    const char* p = path;
    while (*p != '\0') {
        while (*p == '/') ++p;
        if (*p == '\0') break;
        base = p;
        while (*p != '\0' && *p != '/') ++p;
    }
    usize len = 0;
    while (base[len] != '\0' && base[len] != '/') ++len;
    if (len == 0 || len + 1 > capacity) return false;
    memcpy(out, base, len);
    out[len] = '\0';
    return true;
}

bool join_path(char* out, usize capacity, const char* dir, const char* name) {
    const usize dir_len = strlen(dir);
    const usize name_len = strlen(name);
    if (dir_len + 1 + name_len + 1 > capacity) return false;
    memcpy(out, dir, dir_len);
    usize pos = dir_len;
    if (pos == 0 || out[pos - 1] != '/') out[pos++] = '/';
    memcpy(out + pos, name, name_len + 1);
    return true;
}

// If `dst` is an existing directory, the source keeps its basename inside it.
bool destination_path(const char* src, const char* dst, char* out,
                      usize capacity) {
    vfs::Node* node = vfs::resolve(dst);
    if (node != nullptr && node->type == vfs::NodeType::Directory) {
        char name[vfs::NAME_CAPACITY];
        if (!last_path_component(src, name, sizeof(name))) return false;
        return join_path(out, capacity, dst, name);
    }
    const usize len = strlen(dst);
    if (len + 1 > capacity) return false;
    memcpy(out, dst, len + 1);
    return true;
}

bool node_is_within(const vfs::Node* node, const vfs::Node* ancestor) {
    for (const vfs::Node* current = node; current != nullptr;
         current = current->parent) {
        if (current == ancestor) return true;
    }
    return false;
}

bool copy_node(vfs::Node* src, const char* dst, bool recursive) {
    if (src->type == vfs::NodeType::File) {
        return vfs::write_file(dst, reinterpret_cast<const char*>(src->data),
                               src->size, false);
    }
    if (!recursive) return false;

    vfs::Node* target = vfs::resolve(dst);
    if (target == nullptr) {
        if (!vfs::create_directory(dst)) return false;
    } else if (target->type != vfs::NodeType::Directory ||
               node_is_within(target, src)) {
        return false;
    }

    for (vfs::Node* child = src->first_child; child != nullptr;
         child = child->next_sibling) {
        char child_path[512];
        if (!join_path(child_path, sizeof(child_path), dst, child->name)) {
            return false;
        }
        if (!copy_node(child, child_path, true)) return false;
    }
    return true;
}

void command_cp(char* args) {
    vfs::clear_error();
    bool recursive = false;
    char* p = skip_spaces(args);
    if ((strncmp(p, "-r", 2) == 0 || strncmp(p, "-R", 2) == 0) &&
        (p[2] == '\0' || p[2] == ' ' || p[2] == '\t')) {
        recursive = true;
        p = skip_spaces(p + 2);
    } else if (*p == '-') {
        log::printf("usage: cp [-r] <source> <destination>\n");
        set_status(1);
        return;
    }

    char* src_path = nullptr;
    char* dst_path = nullptr;
    if (!split_two_args(p, src_path, dst_path)) {
        log::printf("usage: cp [-r] <source> <destination>\n");
        set_status(1);
        return;
    }

    vfs::Node* src = vfs::resolve(src_path);
    if (src == nullptr) {
        log::printf("cp: '%s' not found (error 0x%02x: %s).\n", src_path,
                    error::NOENT, error::text(error::NOENT));
        set_status(1);
        return;
    }
    if (src->type == vfs::NodeType::Directory && !recursive) {
        log::printf("cp: '%s' is a directory (use cp -r) "
                    "(error 0x%02x: %s).\n",
                    src_path, error::ISDIR, error::text(error::ISDIR));
        set_status(1);
        return;
    }

    char dest[512];
    if (!destination_path(src_path, dst_path, dest, sizeof(dest))) {
        log::printf("cp: destination path is too long "
                    "(error 0x%02x: %s).\n",
                    error::NAMETOOLONG, error::text(error::NAMETOOLONG));
        set_status(1);
        return;
    }
    vfs::Node* existing = vfs::resolve(dest);
    if (existing == src || (src->type == vfs::NodeType::Directory &&
                            existing != nullptr &&
                            node_is_within(existing, src))) {
        log::printf("cp: cannot copy '%s' onto itself "
                    "(error 0x%02x: %s).\n",
                    src_path, error::INVAL, error::text(error::INVAL));
        set_status(1);
        return;
    }

    if (!copy_node(src, dest, recursive)) {
        u32 code = vfs::last_error();
        if (code == error::OK) code = error::IO;
        log::printf("cp: failed to copy '%s' to '%s' "
                    "(error 0x%02x: %s).\n",
                    src_path, dest, code, error::text(code));
        set_status(1);
        return;
    }
    log::printf("copied '%s' -> '%s'\n", src_path, dest);
}

void command_mv(char* args) {
    char* src_path = nullptr;
    char* dst_path = nullptr;
    if (!split_two_args(args, src_path, dst_path)) {
        log::printf("usage: mv <source> <destination>\n");
        set_status(1);
        return;
    }

    vfs::Node* src = vfs::resolve(src_path);
    if (src == nullptr) {
        log::printf("mv: '%s' not found.\n", src_path);
        set_status(1);
        return;
    }
    if (src->parent == nullptr) {
        log::printf("mv: cannot move the root directory.\n");
        set_status(1);
        return;
    }

    char dest[512];
    if (!destination_path(src_path, dst_path, dest, sizeof(dest))) {
        log::printf("mv: destination path is too long.\n");
        set_status(1);
        return;
    }
    vfs::Node* existing = vfs::resolve(dest);
    if (existing != nullptr && node_is_within(existing, src)) {
        log::printf("mv: cannot move '%s' into itself.\n", src_path);
        set_status(1);
        return;
    }
    if (existing == src) {
        log::printf("mv: '%s' and '%s' are the same file.\n", src_path, dest);
        set_status(1);
        return;
    }

    const bool is_directory = src->type == vfs::NodeType::Directory;
    if (!copy_node(src, dest, true)) {
        u32 code = vfs::last_error();
        if (code == error::OK) code = error::IO;
        log::printf("mv: failed to copy '%s' to '%s' "
                    "(error 0x%02x: %s).\n",
                    src_path, dest, code, error::text(code));
        set_status(1);
        return;
    }
    if (!vfs::remove_tree(src_path)) {
        const u32 code = vfs::last_error();
        log::printf("mv: copied, but could not remove '%s' "
                    "(error 0x%02x: %s).\n",
                    src_path, code, error::text(code));
        set_status(1);
        return;
    }
    log::printf("moved '%s' -> '%s'%s\n", src_path, dest,
                is_directory ? " (directory)" : "");
}

enum class RmMode {
    File,
    EmptyDirectory,
    Recursive,
};

bool is_option_end(const char* p) {
    return *p == '\0' || *p == ' ' || *p == '\t';
}

void command_rm(char* args) {
    RmMode mode = RmMode::File;
    char* path = args;

    if (strncmp(path, "-rf", 3) == 0 && is_option_end(path + 3)) {
        mode = RmMode::Recursive;
        path += 3;
    } else if (strncmp(path, "-r", 2) == 0 && is_option_end(path + 2)) {
        mode = RmMode::EmptyDirectory;
        path += 2;
    } else if (*path == '-') {
        log::printf("usage: rm [-r | -rf] <path>\n");
        return;
    }

    path = skip_spaces(path);
    if (*path == '\0') {
        log::printf("usage: rm [-r | -rf] <path>\n");
        return;
    }

    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr) {
        log::printf("Path '%s' not found.\n", path);
        return;
    }

    const bool is_root = node->parent == nullptr;
    const bool is_directory = node->type == vfs::NodeType::Directory;

    if (mode == RmMode::File) {
        if (is_directory) {
            log::printf("'%s' is a directory. Use 'rm -r' for empty or 'rm -rf' for non-empty.\n", path);
            return;
        }
        if (!vfs::remove_file(path)) {
            log::printf("Cannot remove '%s'.\n", path);
            return;
        }
        log::printf("removed '%s'\n", path);
        return;
    }

    if (mode == RmMode::EmptyDirectory) {
        if (!is_directory) {
            log::printf("'%s' is not a directory.\n", path);
            return;
        }
        if (is_root) {
            log::printf("Refusing to remove the root directory. Use 'rm -rf /' for the special confirmation.\n");
            return;
        }
        if (node->first_child != nullptr) {
            log::printf("Directory '%s' is not empty. Use 'rm -rf' to delete recursively.\n", path);
            return;
        }
        if (!vfs::remove_directory(path)) {
            log::printf("Cannot remove directory '%s'.\n", path);
            return;
        }
        log::printf("removed directory '%s'\n", path);
        return;
    }

    if (is_root) {
        log::printf("WARNING: You are about to delete the root directory! "
                    "This will destroy the entire RamFS. Type 'YES' to confirm: ");
        char answer[8];
        read_confirmation(answer, sizeof(answer));
        if (strcmp(answer, "YES") != 0) {
            log::printf("Cancelled.\n");
            return;
        }
        if (!vfs::clear_directory("/")) {
            log::printf("Cannot clear the root directory.\n");
            return;
        }
        vfs::change_directory("/");
        log::printf("Root directory removed. You are now in the void.\n");
        return;
    }

    if (is_directory && node->first_child != nullptr) {
        log::printf("Directory '%s' is not empty. Delete recursively? (y/N): ", path);
        char answer[8];
        read_confirmation(answer, sizeof(answer));
        if (strcmp(answer, "y") != 0 && strcmp(answer, "Y") != 0) {
            log::printf("Cancelled.\n");
            return;
        }
    }

    if (!vfs::remove_tree(path)) {
        log::printf("Cannot remove '%s'.\n", path);
        return;
    }
    log::printf("removed %s'%s'\n", is_directory ? "directory " : "", path);
}

// --- WSH script language -------------------------------------------------

// Scripts are plain text: one shell command per line, `#` comments,
// `set NAME value` variables, `$NAME` / `${NAME}` expansion and
// `source <file>` for nesting.  Every shell command is available.

constexpr usize SCRIPT_LINE_MAX = 512;
constexpr usize SCRIPT_VAR_COUNT = 32;
constexpr usize SCRIPT_NAME_MAX = 32;
constexpr usize SCRIPT_VALUE_MAX = 192;
constexpr usize SCRIPT_MAX_DEPTH = 8;

struct ScriptVar {
    bool used;
    char name[SCRIPT_NAME_MAX];
    char value[SCRIPT_VALUE_MAX];
};

ScriptVar g_script_vars[SCRIPT_VAR_COUNT];
usize g_script_depth = 0;
bool g_script_stop = false;

bool execute(char* line);

// --- Background jobs -----------------------------------------------------

void background_entry(void* arg) {
    char* text = static_cast<char*>(arg);
    const task::Pid pid = task::current()->pid;
    if (task::kill_pending()) {
        delete[] text;
        task::exit(1);
        return;
    }
    log::printf("[bg %d] %s\n", pid, text);
    g_last_status = 0;
    execute(text);
    const int status = task::kill_pending() ? 130 : g_last_status;
    log::printf("[bg %d] finished (status %d)\n", pid, status);
    delete[] text;
    task::exit(status);
}

bool start_background(char* command) {
    const usize len = strlen(command);
    char* copy = new char[len + 1];
    if (copy == nullptr) return false;
    memcpy(copy, command, len + 1);
    task::Task* t =
        task::create(background_entry, copy, task::Priority::Idle);
    if (t == nullptr) {
        delete[] copy;
        return false;
    }
    log::printf("[bg %d] started\n", t->pid);
    return true;
}

bool script_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

const char* script_get(const char* name) {
    for (usize i = 0; i < SCRIPT_VAR_COUNT; ++i) {
        if (g_script_vars[i].used && strcmp(g_script_vars[i].name, name) == 0) {
            return g_script_vars[i].value;
        }
    }
    return "";
}

void script_unset(const char* name) {
    for (usize i = 0; i < SCRIPT_VAR_COUNT; ++i) {
        if (g_script_vars[i].used && strcmp(g_script_vars[i].name, name) == 0) {
            g_script_vars[i].used = false;
        }
    }
}

void script_set(const char* name, const char* value) {
    if (*name == '\0') return;
    if (*value == '\0') {
        script_unset(name);
        return;
    }
    for (usize i = 0; i < SCRIPT_VAR_COUNT; ++i) {
        if (g_script_vars[i].used &&
            strcmp(g_script_vars[i].name, name) == 0) {
            usize len = strlen(value);
            if (len >= SCRIPT_VALUE_MAX) len = SCRIPT_VALUE_MAX - 1;
            memcpy(g_script_vars[i].value, value, len);
            g_script_vars[i].value[len] = '\0';
            return;
        }
    }
    for (usize i = 0; i < SCRIPT_VAR_COUNT; ++i) {
        if (g_script_vars[i].used) continue;
        usize name_len = strlen(name);
        if (name_len >= SCRIPT_NAME_MAX) name_len = SCRIPT_NAME_MAX - 1;
        usize value_len = strlen(value);
        if (value_len >= SCRIPT_VALUE_MAX) value_len = SCRIPT_VALUE_MAX - 1;
        memcpy(g_script_vars[i].name, name, name_len);
        g_script_vars[i].name[name_len] = '\0';
        memcpy(g_script_vars[i].value, value, value_len);
        g_script_vars[i].value[value_len] = '\0';
        g_script_vars[i].used = true;
        return;
    }
    log::printf("sh: too many variables (max %u)\n",
                static_cast<unsigned>(SCRIPT_VAR_COUNT));
}

void script_expand(const char* in, char* out, usize capacity) {
    usize o = 0;
    usize i = 0;
    while (in[i] != '\0' && o + 1 < capacity) {
        if (in[i] != '$') {
            out[o++] = in[i++];
            continue;
        }
        // "$$" is a literal dollar sign.
        if (in[i + 1] == '$') {
            out[o++] = '$';
            i += 2;
            continue;
        }
        char name[SCRIPT_NAME_MAX];
        usize n = 0;
        usize j = i + 1;
        if (in[j] == '{') {
            ++j;
            while (in[j] != '\0' && in[j] != '}' && n + 1 < sizeof(name)) {
                name[n++] = in[j++];
            }
            if (in[j] == '}') ++j;
        } else {
            while (script_name_char(in[j]) && n + 1 < sizeof(name)) {
                name[n++] = in[j++];
            }
        }
        if (n == 0) {
            out[o++] = '$';
            ++i;
            continue;
        }
        name[n] = '\0';
        const char* value = script_get(name);
        while (*value != '\0' && o + 1 < capacity) out[o++] = *value++;
        i = j;
    }
    out[o] = '\0';
}

void script_run_line(char* raw) {
    char line[SCRIPT_LINE_MAX];
    script_expand(raw, line, sizeof(line));

    char* p = skip_spaces(line);
    if (*p == '\0') return;

    // `set NAME value` / `unset NAME` are interpreter built-ins.
    if (strncmp(p, "set", 3) == 0 && (p[3] == '\0' || p[3] == ' ' ||
                                      p[3] == '\t')) {
        char* name = skip_spaces(p + 3);
        char* q = name;
        while (*q != '\0' && *q != ' ' && *q != '\t') ++q;
        if (*q != '\0') {
            *q++ = '\0';
            q = skip_spaces(q);
        }
        script_set(name, q);
        return;
    }
    if (strncmp(p, "unset", 5) == 0 && (p[5] == '\0' || p[5] == ' ' ||
                                        p[5] == '\t')) {
        char* name = skip_spaces(p + 5);
        char* q = name;
        while (*q != '\0' && *q != ' ' && *q != '\t') ++q;
        *q = '\0';
        script_unset(name);
        return;
    }
    if (strcmp(p, "return") == 0 || strcmp(p, "exit") == 0) {
        g_script_stop = true;
        return;
    }

    execute(p);
}

bool run_script(const char* path) {
    if (g_script_depth >= SCRIPT_MAX_DEPTH) {
        log::printf("sh: recursion limit reached at '%s'\n", path);
        return false;
    }
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File) {
        log::printf("sh: '%s' not found\n", path);
        return false;
    }
    const char* data = reinterpret_cast<const char*>(node->data);
    if (data == nullptr && node->size != 0) {
        log::printf("sh: cannot read '%s'\n", path);
        return false;
    }

    ++g_script_depth;
    char line[SCRIPT_LINE_MAX];
    usize len = 0;
    for (usize i = 0; i <= node->size; ++i) {
        const char c = i < node->size ? data[i] : '\n';
        if (c == '\n') {
            if (len != 0 && line[len - 1] == '\r') --len;
            line[len] = '\0';
            // Strip comments (no quoting in the script language).
            for (usize k = 0; k < len; ++k) {
                if (line[k] == '#') {
                    line[k] = '\0';
                    len = k;
                    break;
                }
            }
            if (line[0] != '\0') script_run_line(line);
            len = 0;
            if (g_script_stop) {
                g_script_stop = false;
                break;
            }
        } else if (len + 1 < sizeof(line)) {
            line[len++] = c;
        }
    }
    --g_script_depth;
    return true;
}

void command_source(char* args) {
    char* path = skip_spaces(args);
    if (*path == '\0') {
        log::printf("usage: sh <script> | source <script>\n");
        return;
    }
    run_script(path);
}

void install_progress(const char* phase, u32 percent, void* context) {
    (void)context;
    log::printf("[install] %3u%%  %s\n", static_cast<unsigned>(percent),
                phase);
    console::flush();
}

struct InstallAccount {
    char level[16];
    char name[users::NAME_CAPACITY];
    char password[users::PASSWORD_CAPACITY + 1];
    bool active;
};

bool parse_install_account(const char* spec, InstallAccount& out, char* error, usize error_cap) {
    out = InstallAccount{};
    if (spec == nullptr || *spec == '\0') {
        strncpy(error, "empty account spec", error_cap - 1);
        error[error_cap - 1] = '\0';
        return false;
    }
    // format: level:name:password
    const char* first = strchr(spec, ':');
    const char* second = first != nullptr ? strchr(first + 1, ':') : nullptr;
    if (first == nullptr || second == nullptr || strchr(second + 1, ':') != nullptr) {
        strncpy(error, "expected level:name:password", error_cap - 1);
        error[error_cap - 1] = '\0';
        return false;
    }
    const usize level_len = static_cast<usize>(first - spec);
    const usize name_len = static_cast<usize>(second - (first + 1));
    const usize pass_len = strlen(second + 1);
    if (level_len == 0 || level_len + 1 > sizeof(out.level) ||
        name_len == 0 || name_len + 1 > sizeof(out.name) ||
        pass_len == 0 || pass_len + 1 > sizeof(out.password)) {
        strncpy(error, "account field too long/empty", error_cap - 1);
        error[error_cap - 1] = '\0';
        return false;
    }
    memcpy(out.level, spec, level_len);
    out.level[level_len] = '\0';
    memcpy(out.name, first + 1, name_len);
    out.name[name_len] = '\0';
    memcpy(out.password, second + 1, pass_len);
    out.password[pass_len] = '\0';

    users::Level level = users::Level::User;
    if (!users::level_from_name(out.level, level)) {
        strncpy(error, "unknown level (use root|user|lite-user|wss)", error_cap - 1);
        error[error_cap - 1] = '\0';
        return false;
    }
    return true;
}

void command_install(char* args) {
    if (diskops::active()) {
        const diskops::State s = diskops::snapshot();
        log::printf("install: disk operation in progress (%s, %u%%). Please wait.\n",
                    s.name != nullptr ? s.name : "disk",
                    static_cast<unsigned>(s.percent));
        return;
    }
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("Usage: install <disk> [-y] [-n data-partitions] [-u level:name:password] [-a active-name]\n");
        log::printf("       install -exp-tuy   (experimental interactive installer)\n");
        log::printf("Example: install sda -y -u root:alice:rootpass123 -u user:bob:bobpass123 -a alice\n");
        log::printf("         install sda -y -n 2  (ESP + two data partitions)\n\n");
        print_partitions(block::selected());
        return;
    }

    char token[32];
    usize token_len = 0;
    while (*p != '\0' && *p != ' ' && *p != '\t' &&
           token_len + 1 < sizeof(token)) {
        token[token_len++] = *p++;
    }
    token[token_len] = '\0';

    // Experimental interactive installer (TUY): install -exp-tuy
    if (strcmp(token, "-exp-tuy") == 0 || strcmp(token, "--exp-tuy") == 0) {
        log::printf("=== WnkaOS experimental installer (TUY) ===\n");
        print_partitions(block::selected());
        log::printf("Select disk (e.g. sda): ");
        char diskbuf[32]; read_confirmation(diskbuf, sizeof(diskbuf));
        char* dp = skip_spaces(diskbuf);
        if (*dp == '\0') { log::printf("install: cancelled\n"); set_status(1); return; }
        char dname[32]; usize dn=0; while (*dp && *dp!=' ' && *dp!='\t' && dn+1<sizeof(dname)) dname[dn++]=*dp++; dname[dn]='\0';
        usize disk_index = 0; u32 part = 0; bool have_part=false;
        if (!parse_mount_device(dname, strlen(dname), disk_index, part, have_part) || have_part) {
            log::printf("install: unknown disk '%s'\n", dname); set_status(1); return;
        }
        char reason[96]; if (!installer::check_target(disk_index, reason, sizeof(reason))) { log::printf("install: %s\n", reason); set_status(1); return; }
        log::printf("Data partitions count [1]: ");
        char np[16]; read_confirmation(np, sizeof(np)); char* npp=skip_spaces(np);
        u32 data_partitions_tuy = 1; if (*npp) { const char* nppc=npp; u64 c=0; if (parse_u64(nppc,c) && c>=1 && c<=8) data_partitions_tuy=(u32)c; }
        InstallAccount accounts[8]; usize account_count=0; char active_name[users::NAME_CAPACITY]; active_name[0]='\0';
        log::printf("Create user now? (y/n): ");
        char yn[16]; read_confirmation(yn, sizeof(yn));
        if (yn[0]=='y' || yn[0]=='Y') {
            log::printf("Level (root/user) [user]: "); char lvl[16]; read_confirmation(lvl,sizeof(lvl)); char* lv=skip_spaces(lvl); if(*lv=='\0'){lvl[0]='u';lvl[1]='s';lvl[2]='e';lvl[3]='r';lvl[4]='\0'; lv=lvl;}
            log::printf("User name: "); char uname[32]; read_confirmation(uname,sizeof(uname)); char* un=skip_spaces(uname);
            log::printf("Password: "); char pw[64]; read_confirmation(pw,sizeof(pw)); char* pwv=skip_spaces(pw);
            char spec[160]; usize sl=0; const char* parts[3]={lv,un,pwv}; for(int pi=0;pi<3;++pi){ const char* s=parts[pi]; while(*s && sl+1<sizeof(spec)) spec[sl++]=*s++; if(pi<2 && sl+1<sizeof(spec)) spec[sl++]=':'; } spec[sl]='\0';
            char err[96]; err[0]='\0'; if (un[0] && pwv[0] && parse_install_account(spec, accounts[account_count], err, sizeof(err))) { accounts[account_count].active=true; ++account_count; memcpy(active_name, accounts[0].name, strlen(accounts[0].name)+1); }
            else { log::printf("install: user skipped (%s)\n", err[0]?err:"invalid"); }
        }
        const block::BlockDevice* dev = block::at(disk_index);
        const u64 size_mb = dev->sector_count * 512 / (1024 * 1024);
        log::printf("Target disk : %s (%llu MiB)\n", dev->name, (unsigned long long)size_mb);
        log::printf("WARNING: this will erase the target disk.\nType 'yes' to install: ");
        char confirm[16]; read_confirmation(confirm, sizeof(confirm));
        if (strcmp(confirm, "yes") != 0) { log::printf("install: aborted\n"); set_status(1); return; }
        installer::AccountSpec specs[8];
        for (usize i = 0; i < account_count; ++i) {
            specs[i].level = users::Level::User;
            users::level_from_name(accounts[i].level, specs[i].level);
            specs[i].name = accounts[i].name;
            specs[i].password = accounts[i].password;
            specs[i].active = accounts[i].active;
        }
        const bool ok = installer::install(disk_index, install_progress, nullptr, specs, account_count, data_partitions_tuy);
        for (usize i = 0; i < account_count; ++i) memset(accounts[i].password, 0, sizeof(accounts[i].password));
        if (!ok) { log::printf("install: failed (see log)\n"); set_status(1); return; }
        log::printf("install: complete. Reboot to start WnkaOS from %s.\n", dname); set_status(0); return;
    }

    bool assume_yes = false;
    u32 data_partitions = 1;
    InstallAccount accounts[8];
    usize account_count = 0;
    char active_name[users::NAME_CAPACITY];
    active_name[0] = '\0';

    for (;;) {
        p = skip_spaces(p);
        if (*p == '\0') break;
        if (p[0] == '-' && p[1] == 'y' &&
            (p[2] == '\0' || p[2] == ' ' || p[2] == '\t')) {
            assume_yes = true;
            p += 2;
            continue;
        }
        if (p[0] == '-' && p[1] == 'n') {
            const char* value = p + 2;
            while (*value == ' ' || *value == '\t') ++value;
            u64 count = 0;
            if (*value == '\0' || !parse_u64(value, count) || count == 0 ||
                count > 8) {
                log::printf("install: -n needs a data-partition count "
                            "between 1 and 8\n");
                set_status(1);
                return;
            }
            data_partitions = static_cast<u32>(count);
            while (*value != '\0' && *value != ' ' && *value != '\t') {
                ++value;
            }
            p = const_cast<char*>(value);
            continue;
        }
        if (p[0] == '-' && p[1] == 'u' && (p[2] == '\0' || p[2] == ' ' || p[2] == '\t')) {
            char* value = skip_spaces(p + 2);
            if (*value == '\0') {
                log::printf("install: -u needs level:name:password\n");
                set_status(1);
                return;
            }
            char spec[160];
            usize spec_len = 0;
            while (*value != '\0' && *value != ' ' && *value != '\t' && spec_len + 1 < sizeof(spec)) {
                spec[spec_len++] = *value++;
            }
            spec[spec_len] = '\0';
            if (*value != '\0' && *value != ' ' && *value != '\t') {
                log::printf("install: -u value too long\n");
                set_status(1);
                return;
            }
            if (account_count >= 8) {
                log::printf("install: too many accounts (max 8)\n");
                set_status(1);
                return;
            }
            char err[96];
            err[0] = '\0';
            if (!parse_install_account(spec, accounts[account_count], err, sizeof(err))) {
                log::printf("install: -u %s\n", err[0] != '\0' ? err : "invalid");
                set_status(1);
                return;
            }
            ++account_count;
            p = value;
            continue;
        }
        if (p[0] == '-' && p[1] == 'a' && (p[2] == '\0' || p[2] == ' ' || p[2] == '\t')) {
            char* value = skip_spaces(p + 2);
            if (*value == '\0') {
                log::printf("install: -a needs a user name\n");
                set_status(1);
                return;
            }
            usize n = 0;
            while (*value != '\0' && *value != ' ' && *value != '\t' && n + 1 < sizeof(active_name)) {
                active_name[n++] = *value++;
            }
            active_name[n] = '\0';
            p = value;
            continue;
        }
        log::printf("install: unknown option '%s'\n", p);
        set_status(1);
        return;
    }

    usize disk_index = 0;
    u32 part = 0;
    bool have_part = false;
    if (!parse_mount_device(token, strlen(token), disk_index, part,
                            have_part) ||
        have_part) {
        log::printf("install: unknown disk '%s' (use sda, sdb, ...)\n",
                    token);
        set_status(1);
        return;
    }

    char reason[96];
    if (!installer::check_target(disk_index, reason, sizeof(reason))) {
        log::printf("install: %s: %s\n", token, reason);
        set_status(1);
        return;
    }

    // Resolve active user.
    if (active_name[0] != '\0') {
        bool found = false;
        for (usize i = 0; i < account_count; ++i) {
            if (strcmp(accounts[i].name, active_name) == 0) {
                accounts[i].active = true;
                found = true;
            }
        }
        if (!found) {
            log::printf("install: active user '%s' was not created with -u\n", active_name);
            set_status(1);
            return;
        }
    } else if (account_count > 0) {
        accounts[0].active = true;
    }

    const block::BlockDevice* dev = block::at(disk_index);
    const u64 size_mb = dev->sector_count * 512 / (1024 * 1024);
    log::printf("Target disk : %s (%llu MiB)\n", dev->name,
                static_cast<unsigned long long>(size_mb));
    log::printf("Layout      : GPT, p1 ESP 128 MiB, %u DATA partition%s\n",
                static_cast<unsigned>(data_partitions),
                data_partitions == 1 ? "" : "s");
    if (account_count == 0) {
        log::printf("Accounts    : (none)\n");
    } else {
        for (usize i = 0; i < account_count; ++i) {
            log::printf("Account     : %s:%s%s\n", accounts[i].level, accounts[i].name,
                        accounts[i].active ? " (active)" : "");
        }
    }
    log::printf("WARNING: this will erase the target disk.\n");

    if (!assume_yes) {
        log::printf("Type 'yes' to install: ");
        char answer[16];
        read_confirmation(answer, sizeof(answer));
        if (strcmp(answer, "yes") != 0 && strcmp(answer, "YES") != 0) {
            log::printf("install: cancelled\n");
            set_status(1);
            return;
        }

        // Interactive account creation after confirmation.
        if (account_count == 0) {
            log::printf("Create accounts (level:name:password, empty line to finish):\n");
            for (;;) {
                if (account_count >= 8) {
                    log::printf("install: max 8 accounts reached\n");
                    break;
                }
                log::printf("account> ");
                char line[192];
                read_confirmation(line, sizeof(line));
                char* t = skip_spaces(line);
                // trim right
                usize len = strlen(t);
                while (len > 0 && (t[len - 1] == ' ' || t[len - 1] == '\t')) t[--len] = '\0';
                if (*t == '\0') break;
                char err[96];
                err[0] = '\0';
                if (!parse_install_account(t, accounts[account_count], err, sizeof(err))) {
                    log::printf("install: %s\n", err[0] != '\0' ? err : "invalid account");
                    continue;
                }
                ++account_count;
            }
            if (account_count == 0) {
                log::printf("install: warning: no accounts configured; system will boot without login\n");
            } else if (active_name[0] == '\0') {
                log::printf("Active user (empty = %s): ", accounts[0].name);
                char line[64];
                read_confirmation(line, sizeof(line));
                char* t = skip_spaces(line);
                usize len = strlen(t);
                while (len > 0 && (t[len - 1] == ' ' || t[len - 1] == '\t')) t[--len] = '\0';
                if (*t != '\0') {
                    strncpy(active_name, t, sizeof(active_name) - 1);
                    active_name[sizeof(active_name) - 1] = '\0';
                }
            }
            if (active_name[0] != '\0') {
                bool found = false;
                for (usize i = 0; i < account_count; ++i) {
                    accounts[i].active = (strcmp(accounts[i].name, active_name) == 0);
                    if (accounts[i].active) found = true;
                }
                if (!found) {
                    log::printf("install: active user '%s' not found; using first account\n", active_name);
                    accounts[0].active = true;
                }
            } else if (account_count > 0) {
                accounts[0].active = true;
            }
        }
    }

    installer::AccountSpec specs[8];
    for (usize i = 0; i < account_count; ++i) {
        specs[i].level = users::Level::User;
        users::level_from_name(accounts[i].level, specs[i].level);
        specs[i].name = accounts[i].name;
        specs[i].password = accounts[i].password;
        specs[i].active = accounts[i].active;
    }

    const bool ok = installer::install(disk_index, install_progress, nullptr,
                                       account_count > 0 ? specs : nullptr,
                                       account_count, data_partitions);
    if (!ok) {
        log::printf("install: FAILED\n");
        set_status(1);
        return;
    }
    log::printf("\nInstallation complete. Remove the installation media and "
                "reboot.\n");
    set_status(0);
}

// Declared here because the history/config helpers live below the command
// table (they are part of the interactive shell, not the dispatcher).
void command_history(char* args);
void command_shellcfg(char* args);
void command_users(char* args);
void command_useradd(char* args);
void command_whoami(char* args);
void command_login(char* args);
void command_logout(char* args);

const Command g_commands[] = {
    {"help", command_help},
    {"info", command_info},
    {"cpu", command_cpu},
    {"mem", command_mem},
    {"mmap", command_mmap},
    {"mods", command_modules},
    {"kmod", command_kmod},
    {"kmodd", command_kmod},
    {"acpi", command_acpi},
    {"uptime", command_uptime},
    {"date", command_date},
    {"time", command_time},
    {"led", command_led},
    {"smbios", command_smbios},
    {"ioapic", command_ioapic},
    {"msi", command_msi},
    {"msix", command_msix},
    {"irq", command_irq},
    {"dma", command_dma},
    {"usb", command_usb},
    {"usbdiag", command_usb_diag},
    {"xhci", command_xhci},
    {"ehci", command_ehci},
    {"hidreport", command_hidreport},
    {"inputtest", command_inputtest},
    {"hid", command_hid},
    {"thermal", command_thermal},
    {"edid", command_edid},
    {"watchdog", command_watchdog},
    {"dev", command_dev},
    {"random", command_random},
    {"apic", command_apic},
    {"color", command_color},
    {"cpuid", command_cpuid},
    {"poweroff", command_poweroff},
    {"alloc", command_alloc},
    {"free", command_free},
    {"selftest", command_selftest},
    {"echo", command_echo},
    {"clear", command_clear},
    {"reboot", command_reboot},
    {"halt", command_halt},
    {"ls", command_ls},
    {"cd", command_cd},
    {"pwd", command_pwd},
    {"cat", command_cat},
    {"stat", command_stat},
    {"touch", command_touch},
    {"mkdir", command_mkdir},
    {"write", command_write},
    {"append", command_append},
    {"cp", command_cp},
    {"mv", command_mv},
    {"rm", command_rm},
    {"run", user_run},
    {"tcc-test", command_tcc_test},
    {"tcc-libc-test", command_tcc_libc_test},
    {"tcc-wblibc-test", command_tcc_wblibc_test},
    {"sh", command_source},
    {"source", command_source},
    {"install", command_install},
    {"spawn", command_spawn},
    {"tasks", command_tasks},
    {"ps", command_ps},
    {"kill", command_kill},
    {"wait", command_wait},
    {"prio", command_prio},
    {"wedit", command_wedit},
    {"edit", command_edit},
    {"vi", command_edit},
    {"nano", command_edit},
    {"history", command_history},
    {"shellcfg", command_shellcfg},
    {"users", command_users},
    {"useradd", command_useradd},
    {"whoami", command_whoami},
    {"login", command_login},
    {"logout", command_logout},
    {"config", command_config},
    {"pci", command_pci},
    {"devices", command_devices},
    {"lvm", command_lvm},
    {"vmm", command_vmm},
    {"disk", command_disk},
    {"root", command_root},
    {"mkfs", command_mkfs},
    {"df", command_df},
    {"mount", command_mount},
    {"umount", command_umount},
    {"sync", command_sync},
    {"lsblk", command_lsblk},
};

usize g_command_count = sizeof(g_commands) / sizeof(g_commands[0]);

const Command* find_command(const char* name) {
    for (usize i = 0; i < g_command_count; i++) {
        if (strcmp(g_commands[i].name, name) == 0) {
            return &g_commands[i];
        }
    }
    return nullptr;
}

// Bare command names are searched in /bin, which mirrors the initrd's
// programs directory.  Builtins keep priority, so `ls` stays the native
// shell command while `linux-hello` and `tcc` run from the PATH.
bool resolve_path_command(const char* command, char* path, usize capacity) {
    if (command == nullptr || *command == '\0' ||
        strchr(command, '/') != nullptr) {
        return false;
    }

    static const char* const directories[] = {"/bin"};
    for (usize i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        const usize prefix = strlen(directories[i]);
        const usize name = strlen(command);
        if (prefix + 1 + name + 1 > capacity) continue;

        memcpy(path, directories[i], prefix);
        path[prefix] = '/';
        memcpy(path + prefix + 1, command, name + 1);

        vfs::Node* node = vfs::resolve(path);
        if (node != nullptr && node->type == vfs::NodeType::File) {
            return true;
        }
    }
    return false;
}

char* find_text(char* haystack, const char* needle) {
    if (haystack == nullptr || needle == nullptr || *needle == '\0') {
        return nullptr;
    }
    const usize length = strlen(needle);
    for (char* p = haystack; *p != '\0'; ++p) {
        if (strncmp(p, needle, length) == 0) return p;
    }
    return nullptr;
}

void trim_right(char* text) {
    usize length = strlen(text);
    while (length > 0 &&
           (text[length - 1] == ' ' || text[length - 1] == '\t')) {
        text[--length] = '\0';
    }
}

bool execute(char* line) {
    char* text = skip_spaces(line);
    trim_right(text);
    if (*text == '\0') {
        g_last_status = 0;
        return true;
    }
    const usize length = strlen(text);

    // A single trailing '&' runs the command in a background task.
    if (length > 0 && text[length - 1] == '&' &&
        !(length >= 2 && text[length - 2] == '&')) {
        text[length - 1] = '\0';
        trim_right(text);
        if (*text == '\0') {
            log::printf("sh: expected a command before '&'\n");
            g_last_status = 1;
            return false;
        }
        if (!start_background(text)) {
            log::printf("sh: no free task slot for background job\n");
            g_last_status = 1;
            return false;
        }
        g_last_status = 0;
        return true;
    }

    // '&&' runs the right side only when the left side succeeded.
    char* separator = find_text(text, "&&");
    if (separator != nullptr) {
        *separator = '\0';
        trim_right(text);
        if (!execute(text)) return false;
        return execute(skip_spaces(separator + 2));
    }

    // ';' always runs both commands in sequence.
    separator = strchr(text, ';');
    if (separator != nullptr) {
        *separator = '\0';
        trim_right(text);
        execute(text);
        return execute(skip_spaces(separator + 1));
    }

    char* command = text;
    char* args = command;
    while (*args != '\0' && *args != ' ' && *args != '\t') ++args;
    if (*args != '\0') {
        *args++ = '\0';
        args = skip_spaces(args);
    }

    g_last_status = 0;
    const Command* cmd_func = find_command(command);
    if (cmd_func) {
        cmd_func->func(args);
        return g_last_status == 0;
    }

    char invocation[MAX_LINE];
    if (resolve_path_command(command, invocation, sizeof(invocation))) {
        usize length = strlen(invocation);
        const usize args_length = strlen(args);
        if (length + 1 + args_length + 1 <= sizeof(invocation)) {
            invocation[length++] = ' ';
            memcpy(invocation + length, args, args_length + 1);
            user_run(invocation);
            return g_last_status == 0;
        }
        log::printf("sh: command line too long: %s\n", command);
        set_status(1);
        return false;
    }

    log::printf("unknown command: %s (try 'help')\n", command);
    set_status(1);
    return g_last_status == 0;
}

// --- Command history -----------------------------------------------------

constexpr usize HISTORY_MAX = 16;
char g_history[HISTORY_MAX][MAX_LINE];
usize g_history_count = 0;
usize g_history_next = 0;
usize g_history_pos = 0;

void history_add(const char* line) {
    if (line == nullptr || *line == '\0') return;
    if (g_history_count > 0) {
        const usize last =
            (g_history_next + HISTORY_MAX - 1) % HISTORY_MAX;
        if (strcmp(g_history[last], line) == 0) {
            g_history_pos = g_history_count;
            return;
        }
    }
    usize len = strlen(line);
    if (len >= MAX_LINE) len = MAX_LINE - 1;
    memcpy(g_history[g_history_next], line, len);
    g_history[g_history_next][len] = '\0';
    g_history_next = (g_history_next + 1) % HISTORY_MAX;
    if (g_history_count < HISTORY_MAX) ++g_history_count;
    g_history_pos = g_history_count;
}

// Replaces the line currently being edited on screen.
void replace_line(const char* text) {
    while (g_length > 0) {
        log::printf("\b \b");
        --g_length;
    }
    usize len = text != nullptr ? strlen(text) : 0;
    if (len >= MAX_LINE) len = MAX_LINE - 1;
    if (len > 0) memcpy(g_line, text, len);
    g_line[len] = '\0';
    g_length = len;
    for (usize i = 0; i < len; ++i) log::printf("%c", g_line[i]);
}

void history_previous() {
    if (g_history_count == 0) return;
    if (g_history_pos == 0) return;
    --g_history_pos;
    const usize index =
        (g_history_next + HISTORY_MAX - g_history_count + g_history_pos) %
        HISTORY_MAX;
    replace_line(g_history[index]);
}

void history_next_line() {
    if (g_history_count == 0) return;
    if (g_history_pos + 1 < g_history_count) {
        ++g_history_pos;
        const usize index = (g_history_next + HISTORY_MAX - g_history_count +
                             g_history_pos) %
                            HISTORY_MAX;
        replace_line(g_history[index]);
    } else {
        g_history_pos = g_history_count;
        replace_line("");
    }
}

void command_history(char* args) {
    (void)args;
    if (g_history_count == 0) {
        log::printf("history is empty\n");
        return;
    }
    for (usize i = 0; i < g_history_count; ++i) {
        const usize index =
            (g_history_next + HISTORY_MAX - g_history_count + i) % HISTORY_MAX;
        log::printf("%4u  %s\n", static_cast<unsigned>(i + 1),
                    g_history[index]);
    }
}

// --- Shell configuration -------------------------------------------------

constexpr const char* SHELL_CONFIG_PATH = "/cfg/sys/shell/shell.conf";

// Reads /cfg/sys/shell/shell.conf through the shared config module.
// A missing file leaves the shell enabled.
bool load_shell_config(bool& disable_shell) {
    disable_shell = false;
    vfs::Node* node = vfs::resolve(SHELL_CONFIG_PATH);
    if (node == nullptr || node->type != vfs::NodeType::File) return false;
    disable_shell = config::read_bool(SHELL_CONFIG_PATH, "disable_shell", false);
    return true;
}

void command_shellcfg(char* args) {
    (void)args;
    bool disabled = false;
    const bool found = load_shell_config(disabled);
    log::printf("config : %s (%s)\n", SHELL_CONFIG_PATH,
                found ? "loaded" : "missing");
    log::printf("disable_shell = %d%s\n", disabled ? 1 : 0,
                disabled ? " (shell is disabled)" : "");
}

void command_users(char* args) {
    if (!users::require(users::Level::Root)) {
        log::printf("users: permission denied\n");
        return;
    }
    const char* base = skip_spaces(args);
    users::list_accounts(*base != '\0' ? base : users::store_base());
}

void command_useradd(char* args) {
    if (!users::require(users::Level::Root)) {
        log::printf("useradd: permission denied\n");
        return;
    }
    char* fields[4] = {nullptr, nullptr, nullptr, nullptr};
    usize count = 0;
    char* p = args;
    while (p != nullptr && *p != '\0' && count < 4) {
        while (*p == ' ') ++p;
        if (*p == '\0') break;
        fields[count++] = p;
        while (*p != '\0' && *p != ' ') ++p;
        if (*p != '\0') *p++ = '\0';
    }
    if (count < 3) {
        log::printf("Usage: useradd <root|user|lite-user|wss> <name> "
                    "<password> [store]\n");
        return;
    }
    users::Level level;
    if (!users::level_from_name(fields[0], level)) {
        log::printf("useradd: unknown level '%s'\n", fields[0]);
        return;
    }
    const char* base = count >= 4 ? fields[3] : users::store_base();
    char error[128];
    if (!users::create_account(base, level, fields[1], fields[2], error,
                               sizeof(error))) {
        log::printf("useradd: %s\n", error[0] != '\0' ? error : "failed");
        return;
    }
    log::printf("useradd: created %s account '%s' in %s\n",
                users::level_name(level), fields[1], base);
}

void read_secret(char* buffer, usize capacity) {
    usize length = 0;
    console::flush();
    for (;;) {
        int input = read_char();
        if (input < 0) {
            console::flush();
            asm volatile("hlt" : : : "memory");
            continue;
        }
        char c = static_cast<char>(input);
        if (c == '\r' || c == '\n') {
            log::printf("\n");
            break;
        }
        if (c == '\b' || static_cast<u8>(c) == 0x7F) {
            if (length > 0) {
                --length;
                log::printf("\b \b");
            }
        } else if (static_cast<u8>(c) == 0x03) {
            length = 0;
            log::printf("^C\n");
            break;
        } else if (c >= ' ' && c <= '~') {
            if (length + 1 < capacity) {
                buffer[length++] = c;
                log::printf("*");
            }
        }
    }
    buffer[length] = '\0';
}

void command_whoami(char* args) {
    (void)args;
    const users::Session& current = users::session();
    log::printf("%s (%s)%s\n", current.name,
                users::level_name(current.level),
                current.authenticated ? "" : " [not logged in]");
}

void command_login(char* args) {
    char* p = skip_spaces(args);
    if (*p == '\0') {
        log::printf("Usage: login <name> [password]\n");
        return;
    }
    char name[64];
    usize name_length = 0;
    while (*p != '\0' && *p != ' ' && *p != '\t' &&
           name_length + 1 < sizeof(name)) {
        name[name_length++] = *p++;
    }
    name[name_length] = '\0';

    char password[users::PASSWORD_CAPACITY + 1];
    p = skip_spaces(p);
    if (*p != '\0') {
        usize length = 0;
        while (*p != '\0' && *p != ' ' && *p != '\t' &&
               length + 1 < sizeof(password)) {
            password[length++] = *p++;
        }
        password[length] = '\0';
    } else {
        log::printf("password: ");
        read_secret(password, sizeof(password));
    }

    if (users::login(name, password)) {
        log::printf("Welcome, %s (%s).\n", users::session().name,
                    users::level_name(users::session().level));
    } else {
        log::printf("Login incorrect.\n");
    }
}

void command_logout(char* args) {
    (void)args;
    if (!users::session().authenticated) {
        log::printf("logout: no active login\n");
        return;
    }
    users::session().authenticated = false;
    users::session().level = users::Level::LiteUser;
    if (users::accounts_present()) {
        log::printf("Logged out.\n");
        users::login_prompt();
    } else {
        // Live media without a persistent account store keeps the internal
        // unrestricted session so the installer remains usable.
        users::initialize();
    }
}

void handle_line() {
    watchdog::kick(0);
    g_line[g_length] = '\0';
    history_add(g_line);
    g_history_pos = g_history_count;
    execute(g_line);
    g_length = 0;
    prompt();
}

} // namespace

namespace shell {

void run_attached() {
    // Same command engine as the console shell, but stdin/stdout are the PTY
    // inherited from wnka-term (see SYS_WNKA_SHELL).  log::printf/keyboard::
    // getchar are redirected for this task, so every builtin works here too.
    log::printf("WnShellUX 0.01 — WnkaU4X terminal shell\n");
    log::printf("Type 'help' for a list of commands.\n");

    char line[1024];
    for (;;) {
        log::printf("WnShellUX 0.01:/> ");
        usize length = 0;
        for (;;) {
            int input = read_char();
            if (input < 0) {
                // Closing the terminal window closes the PTY master.  Without
                // this check the attached shell spins forever on EOF and the
                // task never disappears, even though the window is gone.
                if (syscall::attached_shell_pty_eof()) {
                    log::printf("\n");
                    return;
                }
                asm volatile("hlt" : : : "memory");
                continue;
            }
            const char c = static_cast<char>(input);
            // ^C cancels the line and stops only the foreground program.
            // kill_all() here would also tear down wnka-term, xserver and
            // TinyWM while the user only wanted to stop vi.
            if (static_cast<u8>(c) == 0x03 || keyboard::check_ctrl_c()) {
                // A foreground program is stopped when ^C is written to the
                // PTY master, so by the time the shell sees a leftover ^C
                // there is nothing to terminate; just cancel the line.
                log::printf("^C\n");
                length = 0;
                log::printf("WnShellUX 0.01:/> ");
                continue;
            }
            if (c == '\r' || c == '\n') {
                log::printf("\n");
                break;
            }
            if (c == '\b' || static_cast<u8>(c) == 0x7f) {
                if (length != 0) {
                    --length;
                    log::printf("\b \b");
                }
                continue;
            }
            if (static_cast<u8>(c) < ' ') continue;
            if (length + 1 < sizeof(line)) line[length++] = c;
        }
        line[length] = '\0';

        char* command = skip_spaces(line);
        if (strcmp(command, "exit") == 0 || strcmp(command, "quit") == 0) {
            log::printf("\n");
            return;
        }
        (void)execute(line);
    }
}

WNK_NORETURN void run() {
    // Boot output has been drawing into the shadow framebuffer; present it
    // once before the interactive session starts.  From here on console
    // output is batched and flushed before the shell blocks for input.
    console::flush();
    console::set_batched(true);

    // /cfg/sys/shell/shell.conf may disable the interactive shell.
    bool shell_disabled = false;
    if (load_shell_config(shell_disabled)) {
        log::printf("\n[shell] %s: disable_shell=%d\n", SHELL_CONFIG_PATH,
                    shell_disabled ? 1 : 0);
    }
    if (shell_disabled) {
        log::printf("[shell] interactive shell disabled by configuration.\n");
        console::flush();
        for (;;) asm volatile("hlt" : : : "memory");
    }

    // Persistent accounts mean the data partition was mounted at /sys/users.
    // Live media without accounts keeps the unauthenticated root session.
    users::login_prompt();

    log::printf("\nType 'help' for a list of commands.\n");
    prompt();

    int escape_state = 0;
    for (;;) {
        watchdog::handle_pending();
        // Batched console output: present everything before blocking.  This
        // keeps scrolling to one framebuffer blit per command, not per line.
        console::flush();
        int input = keyboard::getchar();
        if (input < 0) input = serial::try_getc();
        if (input < 0) {
            // The shell runs at High priority.  While waiting for keystrokes
            // it sleeps briefly when background jobs exist so they get CPU
            // time instead of being starved by the high-priority shell.
            if (task::other_ready()) {
                task::sleep_ticks(1);
            } else {
                asm volatile("hlt" : : : "memory");
            }
            continue;
        }
        // Ctrl+C terminates only the foreground program.  kill_all() used to
        // tear down every task here, which also killed xserver, TinyWM and the
        // wnka-term PTY host when ^C was pressed inside a terminal window.
        if (static_cast<u8>(input) == 0x03 || keyboard::check_ctrl_c()) {
            log::printf("^C\n");
            if (user::active()) user::terminate(-130);
            g_length = 0; // discard the partially typed line
            prompt();
            escape_state = 0;
            continue;
        }

        char c = static_cast<char>(input);

        // ANSI arrow sequences: ESC [ A/B = previous/next history entry.
        if (escape_state == 1) {
            escape_state = (c == '[') ? 2 : 0;
            continue;
        }
        if (escape_state == 2) {
            escape_state = 0;
            if (c == 'A') history_previous();
            else if (c == 'B') history_next_line();
            continue;
        }
        if (static_cast<u8>(c) == 0x1B) {
            escape_state = 1;
            continue;
        }
        if (static_cast<u8>(c) == 0x10) { // Ctrl+P
            history_previous();
            continue;
        }
        if (static_cast<u8>(c) == 0x0E) { // Ctrl+N
            history_next_line();
            continue;
        }

        if (c == '\r' || c == '\n') {
            log::printf("\n");
            handle_line();
        } else if (c == '\b' || static_cast<u8>(c) == 0x7F) {
            if (g_length > 0) {
                --g_length;
                log::printf("\b \b");
            }
        } else if (static_cast<u8>(c) == 0x0C) { // Ctrl+L
            console::clear();
            serial::puts("\033[2J\033[H");
            prompt();
            for (usize i = 0; i < g_length; ++i) log::printf("%c", g_line[i]);
        } else if (static_cast<u8>(c) == 0x03) { // Ctrl+C
            g_length = 0;
            log::printf("^C\n");
            prompt();
        } else if (c >= ' ' && c <= '~') {
            if (g_length + 1 < MAX_LINE) {
                g_line[g_length++] = c;
                log::printf("%c", c);
            }
        }
    }
}

} // namespace shell

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "sysdev/sysdev.h"
#include "acpi/acpi.h"
#include "arch/arch.h"
#include "boot/bootinfo.h"
#include "boot/kernel.h"
#include "core/log.h"
#include "core/string.h"
#include "device/block.h"
#include "device/device.h"
#include "drivers/apic.h"
#include "drivers/edid.h"
#include "drivers/ioapic.h"
#include "drivers/mouse.h"
#include "drivers/rtc.h"
#include "drivers/smbios.h"
#include "drivers/thermal.h"
#include "fs/vfs.h"

namespace {

sysdev::Device g_devices[sysdev::MAX_DEVICES];
sysdev::Driver g_drivers[sysdev::MAX_DRIVERS];
usize g_device_count = 0;
usize g_driver_count = 0;
bool g_initialized = false;

void copy(char* destination, usize capacity, const char* source) {
    if (source == nullptr) source = "";
    usize pos = 0;
    while (pos + 1 < capacity && source[pos] != '\0') {
        destination[pos] = source[pos];
        ++pos;
    }
    destination[pos] = '\0';
}

bool same(const char* a, const char* b) { return strcmp(a, b) == 0; }

bool add_driver(const char* name, sysdev::Type type, u16 vendor_id,
                u16 device_id, bool active) {
    for (usize i = 0; i < g_driver_count; ++i) {
        if (same(g_drivers[i].name, name)) return true;
    }
    if (g_driver_count >= sysdev::MAX_DRIVERS) return false;
    auto& driver = g_drivers[g_driver_count++];
    copy(driver.name, sizeof(driver.name), name);
    driver.type = type;
    driver.vendor_id = vendor_id;
    driver.device_id = device_id;
    driver.registered = true;
    driver.active = active;
    driver.bound = 0;
    return true;
}

sysdev::Device* add_device(const char* name, sysdev::Type type,
                           const char* vendor, u16 vendor_id, u16 device_id,
                           const char* hwid, const char* bus,
                           const char* class_name, i32 parent) {
    if (name == nullptr || *name == '\0') return nullptr;
    for (usize i = 0; i < g_device_count; ++i) {
        if (g_devices[i].used && same(g_devices[i].name, name)) {
            return &g_devices[i];
        }
    }
    usize slot = g_device_count;
    if (slot >= sysdev::MAX_DEVICES) {
        for (usize i = 0; i < g_device_count; ++i) {
            if (!g_devices[i].used) { slot = i; break; }
        }
        if (slot >= sysdev::MAX_DEVICES) return nullptr;
    } else {
        ++g_device_count;
    }
    auto& device = g_devices[slot];
    device = sysdev::Device{};
    device.used = true;
    device.id = static_cast<u32>(slot + 1);
    copy(device.name, sizeof(device.name), name);
    device.type = type;
    device.state = sysdev::State::Discovered;
    copy(device.vendor, sizeof(device.vendor), vendor);
    device.vendor_id = vendor_id;
    device.device_id = device_id;
    copy(device.hwid, sizeof(device.hwid), hwid);
    copy(device.bus, sizeof(device.bus), bus);
    copy(device.class_name, sizeof(device.class_name), class_name);
    device.parent = parent;
    return &device;
}

bool find_driver_for(const sysdev::Device& device, usize& index_out) {
    for (usize i = 0; i < g_driver_count; ++i) {
        const auto& driver = g_drivers[i];
        if (!driver.registered || driver.type != device.type) continue;
        if (driver.vendor_id != 0xFFFFu && driver.vendor_id != device.vendor_id) continue;
        if (driver.device_id != 0xFFFFu && driver.device_id != device.device_id) continue;
        index_out = i;
        return true;
    }
    return false;
}

void initialize_devices() {
    for (usize i = 0; i < g_device_count; ++i) {
        auto& device = g_devices[i];
        if (!device.used || device.state != sysdev::State::Discovered) continue;
        device.state = sysdev::State::Registered;
        usize driver_index = 0;
        if (!find_driver_for(device, driver_index)) continue;
        auto& driver = g_drivers[driver_index];
        copy(device.driver, sizeof(device.driver), driver.name);
        if (!driver.active) {
            device.state = sysdev::State::Failed;
            continue;
        }
        device.state = sysdev::State::Initialized;
        device.state = sysdev::State::Active;
        ++driver.bound;
    }
}

void register_platform_devices() {
    const auto& bi = kernel::bootinfo();

    add_driver("cpu", sysdev::Type::Cpu, 0xFFFF, 0xFFFF, true);
    add_driver("acpi", sysdev::Type::Acpi, 0xFFFF, 0xFFFF, acpi::available());
    add_driver("pci-bus", sysdev::Type::Pci, 0xFFFF, 0xFFFF, device::count() != 0);
    add_driver("ahci", sysdev::Type::Storage, 0xFFFF, 0xFFFF, block::count() != 0);
    add_driver("keyboard", sysdev::Type::Input, 0xFFFF, 0xFFFF, true);
    add_driver("mouse", sysdev::Type::Input, 0xFFFF, 0xFFFF, mouse::present());
    add_driver("rtc", sysdev::Type::Rtc, 0xFFFF, 0xFFFF, true);
    add_driver("lapic", sysdev::Type::Apic, 0xFFFF, 0xFFFF, apic::present());
    add_driver("ioapic", sysdev::Type::IoApic, 0xFFFF, 0xFFFF, ioapic::count() != 0);
    add_driver("framebuffer", sysdev::Type::Framebuffer, 0xFFFF, 0xFFFF,
               (bi.flags & wnk::FLAG_FB_VALID) != 0);
    add_driver("serial", sysdev::Type::Serial, 0xFFFF, 0xFFFF, true);
    add_driver("smbios", sysdev::Type::Other, 0xFFFF, 0xFFFF, smbios::info().present);
    add_driver("thermal", sysdev::Type::Acpi, 0xFFFF, 0xFFFF,
               thermal::zone_count() != 0);
    add_driver("edid", sysdev::Type::Other, 0xFFFF, 0xFFFF, edid::info().present);

    // ACPI bus root and its children.
    i32 acpi_parent = -1;
    if (acpi::available()) {
        auto* root = add_device("acpi0", sysdev::Type::Acpi, "ACPI", 0, 0,
                                "acpi:root", "acpi", "bus", -1);
        if (root != nullptr) acpi_parent = static_cast<i32>(root->id - 1);
    }
    if (apic::present()) {
        char hwid[32] = {};
        copy(hwid, sizeof(hwid), "lapic");
        add_device("lapic0", sysdev::Type::Apic, "Local APIC", 0, 0, hwid,
                   "acpi", "interrupt", acpi_parent);
    }
    for (usize i = 0; i < ioapic::count(); ++i) {
        const auto& controller = ioapic::at(i);
        add_device(controller.name[0] != '\0' ? controller.name : "ioapic0",
                   sysdev::Type::IoApic, "I/O APIC", 0, 0, "ioapic",
                   "acpi", "interrupt", acpi_parent);
    }
    if (thermal::zone_count() != 0) {
        add_device("thermal0", sysdev::Type::Acpi, "ACPI", 0, 0, "thermal-zone",
                   "acpi", "thermal", acpi_parent);
    }

    // PCI devices are taken from the existing registry, never re-probed.
    i32 pci_parent = -1;
    if (device::count() != 0) {
        auto* root = add_device("pci0", sysdev::Type::Pci, "PCI", 0, 0,
                                "pci:bus", "pci", "bus", -1);
        if (root != nullptr) pci_parent = static_cast<i32>(root->id - 1);
    }
    for (usize i = 0; i < device::count(); ++i) {
        const device::Device* pci = device::at(i);
        if (pci == nullptr) continue;
        char hwid[32] = {};
        // "vvvv:dddd" hex formatted without libc.
        const char digits[] = "0123456789abcdef";
        usize pos = 0;
        for (int shift = 12; shift >= 0; shift -= 4) {
            hwid[pos++] = digits[(pci->vendor_id >> shift) & 0xFu];
        }
        hwid[pos++] = ':';
        for (int shift = 12; shift >= 0; shift -= 4) {
            hwid[pos++] = digits[(pci->device_id >> shift) & 0xFu];
        }
        hwid[pos] = '\0';
        add_device(pci->name, sysdev::Type::Pci, "PCI", pci->vendor_id,
                   pci->device_id, hwid, "pci",
                   device::class_name(pci->cls), pci_parent);
    }

    for (usize i = 0; i < block::count(); ++i) {
        const block::BlockDevice* disk = block::at(i);
        if (disk == nullptr) continue;
        add_device(disk->name, sysdev::Type::Storage, "ATA", 0, 0, "sata",
                   "ahci", "storage", -1);
    }

    add_device("ps2keyboard", sysdev::Type::Input, "PS/2", 0, 0, "kbd",
               "isa", "input", -1);
    if (mouse::present()) {
        add_device("ps2mouse", sysdev::Type::Input, "PS/2", 0, 0, "aux",
                   "isa", "input", -1);
    }
    add_device("rtc0", sysdev::Type::Rtc, "CMOS", 0, 0, "cmos-rtc",
               "isa", "rtc", -1);
    add_device("com1", sysdev::Type::Serial, "PC16550", 0, 0, "uart16550",
               "isa", "serial", -1);
    add_device("cpu0", sysdev::Type::Cpu, "CPU", 0, 0, "processor",
               "cpu", "processor", -1);
    if ((bi.flags & wnk::FLAG_FB_VALID) != 0) {
        add_device("framebuffer0", sysdev::Type::Framebuffer, "GOP", 0, 0,
                   "gop-fb", "firmware", "display", -1);
    }
    if (smbios::info().present) {
        add_device("smbios0", sysdev::Type::Other, "SMBIOS", 0, 0, "smbios",
                   "firmware", "firmware", -1);
    }
    if (edid::info().present) {
        add_device("edid0", sysdev::Type::Other, "EDID", 0, 0, "edid",
                   "firmware", "display", -1);
    }
}

void append_text(char* buffer, usize capacity, usize& pos, const char* text) {
    if (text == nullptr) return;
    while (*text != '\0' && pos + 1 < capacity) buffer[pos++] = *text++;
}

void append_u32(char* buffer, usize capacity, usize& pos, u32 value) {
    char digits[16];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (count != 0 && pos + 1 < capacity) buffer[pos++] = digits[--count];
}

bool write_text(const char* path, const char* text) {
    return vfs::write_file(path, text, strlen(text), false);
}

void publish_device(const sysdev::Device& device) {
    char directory[256];
    usize pos = 0;
    const char prefix[] = "/sys/dev/devices/";
    for (usize i = 0; i < sizeof(prefix) - 1 && pos + 1 < sizeof(directory); ++i) {
        directory[pos++] = prefix[i];
    }
    for (usize i = 0; device.name[i] != '\0' && pos + 1 < sizeof(directory); ++i) {
        directory[pos++] = device.name[i];
    }
    directory[pos] = '\0';
    vfs::create_directory(directory);

    char path[320];
    char content[256];
    usize length = 0;

    const char* fields[][2] = {
        {"name", device.name},
        {"type", sysdev::type_name(device.type)},
        {"vendor", device.vendor},
        {"hwid", device.hwid},
        {"state", sysdev::state_name(device.state)},
        {"driver", device.driver[0] != '\0' ? device.driver : "(none)"},
        {"bus", device.bus},
        {"parent", device.parent >= 0
                       ? g_devices[static_cast<usize>(device.parent)].name
                       : "(none)"},
    };
    for (const auto& field : fields) {
        pos = 0;
        for (usize i = 0; i < sizeof(path) - 1 && directory[i] != '\0'; ++i) {
            path[pos++] = directory[i];
        }
        path[pos++] = '/';
        for (usize i = 0; field[0][i] != '\0' && pos + 1 < sizeof(path); ++i) {
            path[pos++] = field[0][i];
        }
        path[pos] = '\0';
        length = 0;
        append_text(content, sizeof(content), length, field[1]);
        content[length] = '\0';
        write_text(path, content);
    }

    // device_id is numeric; write it separately.
    pos = 0;
    for (usize i = 0; i < sizeof(path) - 1 && directory[i] != '\0'; ++i) path[pos++] = directory[i];
    const char suffix[] = "/device_id";
    for (usize i = 0; i < sizeof(suffix) - 1 && pos + 1 < sizeof(path); ++i) path[pos++] = suffix[i];
    path[pos] = '\0';
    length = 0;
    append_u32(content, sizeof(content), length, device.device_id);
    content[length] = '\0';
    write_text(path, content);
}

} // namespace

namespace sysdev {

void init() {
    if (g_initialized) return;
    g_initialized = true;
    register_platform_devices();
    initialize_devices();
    log::printf("[sysdev] %u devices, %u drivers registered\n",
                static_cast<unsigned>(g_device_count),
                static_cast<unsigned>(g_driver_count));
}

usize device_count() {
    init();
    usize count = 0;
    for (usize i = 0; i < g_device_count; ++i) {
        if (g_devices[i].used) ++count;
    }
    return count;
}
usize driver_count() { init(); return g_driver_count; }

const Device* device_at(usize index) {
    init();
    return index < g_device_count ? &g_devices[index] : nullptr;
}

const Driver* driver_at(usize index) {
    init();
    return index < g_driver_count ? &g_drivers[index] : nullptr;
}

const Device* find_device(const char* name) {
    init();
    if (name == nullptr) return nullptr;
    for (usize i = 0; i < g_device_count; ++i) {
        if (g_devices[i].used && same(g_devices[i].name, name)) return &g_devices[i];
    }
    return nullptr;
}

const Driver* find_driver(const char* name) {
    init();
    if (name == nullptr) return nullptr;
    for (usize i = 0; i < g_driver_count; ++i) {
        if (same(g_drivers[i].name, name)) return &g_drivers[i];
    }
    return nullptr;
}

usize rescan() {
    init();
    const usize before = g_device_count;
    register_platform_devices();
    initialize_devices();
    publish();
    return g_device_count - before;
}

bool publish();

bool register_module_driver(const char* name, Type type, u16 vendor_id,
                            u16 device_id) {
    init();
    if (name == nullptr || *name == '\0' || find_driver(name) != nullptr) {
        return false;
    }
    if (!add_driver(name, type, vendor_id, device_id, true)) return false;
    publish();
    return true;
}

bool unregister_module_driver(const char* name) {
    init();
    if (name == nullptr || *name == '\0') return false;
    for (usize i = 0; i < g_driver_count; ++i) {
        if (!same(g_drivers[i].name, name)) continue;
        if (g_drivers[i].bound != 0) return false;
        for (usize j = i + 1; j < g_driver_count; ++j) {
            g_drivers[j - 1] = g_drivers[j];
        }
        --g_driver_count;
        g_drivers[g_driver_count] = sysdev::Driver{};
        publish();
        return true;
    }
    return false;
}

bool bind(const char* driver_name, const char* device_name) {
    init();
    const Driver* driver = find_driver(driver_name);
    Device* device = const_cast<Device*>(find_device(device_name));
    if (driver == nullptr || device == nullptr || !driver->registered) return false;
    if (driver->type != device->type) return false;
    if (!driver->active) {
        device->state = State::Failed;
        publish();
        return false;
    }
    copy(device->driver, sizeof(device->driver), driver->name);
    device->state = State::Active;
    ++const_cast<Driver*>(driver)->bound;
    publish();
    return true;
}

bool unbind(const char* device_name) {
    Device* device = const_cast<Device*>(find_device(device_name));
    if (device == nullptr || device->driver[0] == '\0') return false;
    const Driver* driver = find_driver(device->driver);
    if (driver != nullptr) --const_cast<Driver*>(driver)->bound;
    device->driver[0] = '\0';
    device->state = State::Registered;
    publish();
    return true;
}

bool set_state(const char* device_name, State state) {
    Device* device = const_cast<Device*>(find_device(device_name));
    if (device == nullptr) return false;
    const State current = device->state;
    switch (state) {
        case State::Registered:
            if (current != State::Discovered && current != State::Removed) return false;
            break;
        case State::Initialized:
            if (current != State::Registered || device->driver[0] == '\0') return false;
            break;
        case State::Active:
            if (current != State::Initialized && current != State::Suspended) return false;
            break;
        case State::Suspended:
            if (current != State::Active) return false;
            break;
        case State::Failed:
            if (current == State::Removed) return false;
            break;
        case State::Removed:
            if (current == State::Active) return false;
            break;
        case State::Discovered:
            return false;
    }
    device->state = state;
    publish();
    return true;
}

bool publish() {
    init();
    vfs::create_directory("/sys/dev");
    vfs::create_directory("/sys/dev/devices");
    vfs::create_directory("/sys/dev/drivers");
    vfs::create_directory("/sys/dev/buses");
    vfs::create_directory("/sys/dev/classes");
    write_text("/sys/dev/devices", "");
    write_text("/sys/dev/drivers", "");
    write_text("/sys/dev/buses", "");
    write_text("/sys/dev/classes", "");
    write_text("/sys/dev/tree", "");
    for (usize i = 0; i < g_device_count; ++i) {
        if (g_devices[i].used) publish_device(g_devices[i]);
    }
    return true;
}

bool register_usb_device(const char* name, u16 vendor_id, u16 device_id,
                         const char* class_name, const char* controller) {
    init();
    if (find_device(name) != nullptr) return true;
    auto* device = add_device(name, Type::Input, "USB", vendor_id, device_id,
                              "", "usb",
                              class_name != nullptr ? class_name : "input", -1);
    if (device == nullptr) return false;
    copy(device->driver, sizeof(device->driver),
         controller != nullptr ? controller : "uhci");
    device->state = State::Active;
    publish();
    return true;
}

const char* type_name(Type type) {
    switch (type) {
        case Type::Pci: return "pci";
        case Type::Acpi: return "acpi";
        case Type::Storage: return "storage";
        case Type::Input: return "input";
        case Type::Cpu: return "cpu";
        case Type::Apic: return "apic";
        case Type::IoApic: return "ioapic";
        case Type::Rtc: return "rtc";
        case Type::Framebuffer: return "framebuffer";
        case Type::Serial: return "serial";
        default: return "other";
    }
}

const char* state_name(State state) {
    switch (state) {
        case State::Discovered: return "discovered";
        case State::Registered: return "registered";
        case State::Initialized: return "initialized";
        case State::Active: return "active";
        case State::Suspended: return "suspended";
        case State::Failed: return "failed";
        case State::Removed: return "removed";
    }
    return "unknown";
}

bool remove(const char* device_name) {
    Device* device = const_cast<Device*>(find_device(device_name));
    if (device == nullptr) return false;
    char path[256];
    usize pos = 0;
    const char prefix[] = "/sys/dev/devices/";
    for (usize i = 0; i < sizeof(prefix) - 1 && pos + 1 < sizeof(path); ++i) {
        path[pos++] = prefix[i];
    }
    for (usize i = 0; device->name[i] != '\0' && pos + 1 < sizeof(path); ++i) {
        path[pos++] = device->name[i];
    }
    path[pos] = '\0';
    vfs::remove_tree(path);
    device->used = false;
    device->state = State::Removed;
    device->driver[0] = '\0';
    device->name[0] = '\0';
    publish();
    log::printf("[sysdev] removed %s and its /sys/dev subtree\n", device_name);
    return true;
}

void print_devices() {
    init();
    log::printf("ID   NAME            TYPE          STATE       DRIVER       PARENT\n");
    for (usize i = 0; i < g_device_count; ++i) {
        const auto& d = g_devices[i];
        if (!d.used) continue;
        const char* parent = d.parent >= 0
                                 ? g_devices[static_cast<usize>(d.parent)].name
                                 : "-";
        log::printf("%-4u %-15s %-13s %-11s %-12s %s\n", d.id, d.name,
                    type_name(d.type), state_name(d.state),
                    d.driver[0] != '\0' ? d.driver : "-", parent);
    }
}

void print_driver(const Driver& driver) {
    log::printf("%-14s type=%-11s state=%-9s bound=%u v=%04x d=%04x\n",
                driver.name, type_name(driver.type),
                driver.active ? "active" : "inactive",
                driver.bound, driver.vendor_id, driver.device_id);
}

void print_drivers() {
    init();
    for (usize i = 0; i < g_driver_count; ++i) print_driver(g_drivers[i]);
}

void print_buses() {
    init();
    for (usize i = 0; i < g_device_count; ++i) {
        const auto& d = g_devices[i];
        if (!d.used || !same(d.class_name, "bus")) log::printf("  %s (%s)\n", d.name, d.bus);
    }
}

void print_classes() {
    init();
    for (usize i = 0; i < g_device_count; ++i) {
        const auto& d = g_devices[i];
        if (!d.used) continue;
        log::printf("  %-12s %s\n", d.class_name, d.name);
    }
}

void print_tree() {
    init();
    for (usize i = 0; i < g_device_count; ++i) {
        const auto& d = g_devices[i];
        if (!d.used) continue;
        if (d.parent < 0) {
            log::printf("%s\n", d.name);
        } else {
            const auto& parent = g_devices[static_cast<usize>(d.parent)];
            log::printf("  %s -> %s\n", parent.name, d.name);
        }
    }
}

} // namespace sysdev
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/pci.h"
#include "arch/io.h"
#include "device/device.h"
#include "core/log.h"
#include "core/string.h"

namespace {

// PCI configuration mechanism #1: address port 0xCF8, data port 0xCFC.
constexpr u16 CONFIG_ADDRESS = 0xCF8;
constexpr u16 CONFIG_DATA = 0xCFC;

constexpr u8 MAX_BUSES = 8;

// PCI header offsets (dword granularity).
constexpr u8 REG_VENDOR = 0x00;      // vendor + device id
constexpr u8 REG_CLASS = 0x08;       // base class / subclass / prog-if / rev
constexpr u8 REG_HEADER = 0x0C;      // header type / latency / cache line
constexpr u8 REG_BARS = 0x10;        // 6 BARs, 0x10..0x24
constexpr u8 REG_IRQ = 0x3C;         // interrupt line (byte)

u32 read_config_raw(u8 bus, u8 slot, u8 func, u8 offset) {
    const u32 address = (static_cast<u32>(bus) << 16) |
                        (static_cast<u32>(slot) << 11) |
                        (static_cast<u32>(func) << 8) |
                        (offset & 0xFC) | 0x80000000u;
    asm volatile("outl %0, %1" : : "a"(address), "Nd"(CONFIG_ADDRESS));
    u32 value;
    asm volatile("inl %1, %0" : "=a"(value) : "Nd"(CONFIG_DATA));
    return value;
}

void write_config_raw(u8 bus, u8 slot, u8 func, u8 offset, u32 value) {
    const u32 address = (static_cast<u32>(bus) << 16) |
                        (static_cast<u32>(slot) << 11) |
                        (static_cast<u32>(func) << 8) |
                        (offset & 0xFC) | 0x80000000u;
    asm volatile("outl %0, %1" : : "a"(address), "Nd"(CONFIG_ADDRESS));
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(CONFIG_DATA));
}

} // namespace

// Byte/word accessors via read-modify-write of the containing dword.
namespace pci {
namespace {

struct Location {
    u8 bus;
    u8 slot;
    u8 func;
};

u32 located_read(u8, u8, u8, u8 offset, void* ctx) {
    const auto* loc = static_cast<const Location*>(ctx);
    return read_config_raw(loc->bus, loc->slot, loc->func, offset);
}

} // namespace

u8 config_read8(u8 bus, u8 slot, u8 func, u8 offset) {
    const u32 word = read_config_raw(bus, slot, func, offset);
    return static_cast<u8>(word >> ((offset & 3u) * 8u));
}

u16 config_read16(u8 bus, u8 slot, u8 func, u8 offset) {
    const u8 low = config_read8(bus, slot, func, offset);
    const u8 high = config_read8(bus, slot, func,
                                 static_cast<u8>(offset + 1));
    return static_cast<u16>(low) | static_cast<u16>(static_cast<u16>(high) << 8);
}

u32 config_read32(u8 bus, u8 slot, u8 func, u8 offset) {
    return read_config_raw(bus, slot, func, offset);
}

void config_write8(u8 bus, u8 slot, u8 func, u8 offset, u8 value) {
    const u8 dword_offset = static_cast<u8>(offset & 0xFCu);
    const u32 shift = static_cast<u32>(offset & 3u) * 8u;
    u32 word = read_config_raw(bus, slot, func, dword_offset);
    word &= ~(0xFFu << shift);
    word |= static_cast<u32>(value) << shift;
    write_config_raw(bus, slot, func, dword_offset, word);
}

void config_write16(u8 bus, u8 slot, u8 func, u8 offset, u16 value) {
    config_write8(bus, slot, func, offset, static_cast<u8>(value & 0xFFu));
    config_write8(bus, slot, func, static_cast<u8>(offset + 1),
                  static_cast<u8>(value >> 8));
}

void config_write32(u8 bus, u8 slot, u8 func, u8 offset, u32 value) {
    write_config_raw(bus, slot, func, offset, value);
}

bool capability_find(u8 bus, u8 slot, u8 func, u8 id, u8& offset_out) {
    if ((config_read16(bus, slot, func, REG_STATUS) & STATUS_CAP_LIST) == 0) {
        return false;
    }
    Location loc{bus, slot, func};
    return capability_walk(&located_read, &loc,
                           config_read8(bus, slot, func, REG_CAP_PTR), id,
                           offset_out);
}

bool bar_get(u8 bus, u8 slot, u8 func, u8 bir, u64& base_out, u64& size_out) {
    if (bir > 5) return false;
    const u8 low_offset = static_cast<u8>(0x10 + bir * 4);
    const u32 original_low = read_config_raw(bus, slot, func, low_offset);
    if ((original_low & 1u) != 0) return false; // I/O BAR, not usable for MSI-X

    const u8 type = static_cast<u8>((original_low >> 1) & 3u);
    const bool is64 = (type == 2);
    u32 original_high = 0;
    u8 high_offset = 0;
    if (is64) {
        if (bir >= 5) return false;
        high_offset = static_cast<u8>(low_offset + 4);
        original_high = read_config_raw(bus, slot, func, high_offset);
    }

    u64 base = static_cast<u64>(original_low & 0xFFFFFFF0u);
    if (is64) base |= static_cast<u64>(original_high) << 32;

    interrupts_disable();
    write_config_raw(bus, slot, func, low_offset, 0xFFFFFFFFu);
    u32 probe_low = read_config_raw(bus, slot, func, low_offset);
    u32 probe_high = 0;
    if (is64) {
        write_config_raw(bus, slot, func, high_offset, 0xFFFFFFFFu);
        probe_high = read_config_raw(bus, slot, func, high_offset);
    }
    write_config_raw(bus, slot, func, low_offset, original_low);
    if (is64) write_config_raw(bus, slot, func, high_offset, original_high);
    interrupts_enable();

    if (is64) {
        const u64 mask = static_cast<u64>(probe_high) << 32 |
                         static_cast<u64>(probe_low & 0xFFFFFFF0u);
        if (mask == 0 || mask == 0xFFFFFFFFFFFFFFFFull) return false;
        size_out = (~mask & 0xFFFFFFFFFFFFFull) + 1ull;
    } else {
        const u32 mask = probe_low & 0xFFFFFFF0u;
        if (mask == 0 || mask == 0xFFFFFFFFu) return false;
        size_out = static_cast<u64>((~mask & 0xFFFFFFFFu) + 1u);
    }
    base_out = base;
    return true;
}

} // namespace pci

namespace {

device::DeviceClass classify(u8 base_class) {
    switch (base_class) {
        case 0x01: return device::DeviceClass::Storage;
        case 0x02: return device::DeviceClass::Network;
        case 0x03: return device::DeviceClass::Display;
        case 0x06: return device::DeviceClass::Bridge;
        case 0x07: return device::DeviceClass::Serial;
        case 0x09: return device::DeviceClass::Input;
        default: return device::DeviceClass::Other;
    }
}

// Scans one PCI function and registers it in the device registry.
void append_number(char* out, usize& pos, usize capacity, u32 value) {
    char digits[8];
    int length = 0;
    do {
        digits[length++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (length != 0 && pos < capacity - 1) {
        out[pos++] = digits[--length];
    }
}

void scan_function(u8 bus, u8 slot, u8 func) {
    const u32 vendor_reg = read_config_raw(bus, slot, func, REG_VENDOR);
    const u16 vendor_id = static_cast<u16>(vendor_reg & 0xFFFF);
    if (vendor_id == 0xFFFF) return; // no device

    const u32 class_reg = read_config_raw(bus, slot, func, REG_CLASS);
    const u8 base_class = static_cast<u8>(class_reg >> 24);

    device::Device dev;
    memset(&dev, 0, sizeof(dev)); // registry skips non-null driver pointers
    for (usize i = 0; i < 6; ++i) {
        dev.bar[i] = read_config_raw(bus, slot, func, REG_BARS + i * 4);
    }
    for (usize i = 0; i < sizeof(dev.name); ++i) dev.name[i] = '\0';
    usize pos = 0;
    const usize capacity = sizeof(dev.name);
    dev.name[pos++] = 'p'; // "pci<bus>:<slot>.<func>"
    dev.name[pos++] = 'c';
    dev.name[pos++] = 'i';
    append_number(dev.name, pos, capacity, bus);
    dev.name[pos++] = ':';
    append_number(dev.name, pos, capacity, slot);
    dev.name[pos++] = '.';
    append_number(dev.name, pos, capacity, func);

    dev.bus = device::BusType::PCI;
    dev.cls = classify(base_class);
    dev.vendor_id = vendor_id;
    dev.device_id = static_cast<u16>(vendor_reg >> 16);
    dev.bus_num = bus;
    dev.slot = slot;
    dev.func = func;
    dev.irq = static_cast<u8>(read_config_raw(bus, slot, func, REG_IRQ) & 0xFF);

    const u32 header_reg = read_config_raw(bus, slot, func, REG_HEADER);
    const u8 header_type = static_cast<u8>((header_reg >> 16) & 0xFF);
    dev.multifunc = (header_type & 0x80) != 0;

    if (device::add(dev) != nullptr) {
        log::printf("[pci] %u:%02u.%u %04x:%04x %s, %s (bar0=0x%x)\n",
                    static_cast<unsigned>(bus), static_cast<unsigned>(slot),
                    static_cast<unsigned>(func),
                    static_cast<unsigned>(dev.vendor_id),
                    static_cast<unsigned>(dev.device_id),
                    device::class_name(dev.cls), dev.name,
                    static_cast<unsigned>(dev.bar[0]));
    }
}

} // namespace

namespace pci {

u32 read_config(u8 bus, u8 slot, u8 func, u8 offset) {
    return read_config_raw(bus, slot, func, offset);
}

void write_config(u8 bus, u8 slot, u8 func, u8 offset, u32 value) {
    write_config_raw(bus, slot, func, offset, value);
}

// Enumerates buses 0..MAX_BUSES-1. Multifunction devices are only expanded
// when the function-0 header reports the multi-function bit.
usize scan() {
    device::init();
    usize found = 0;

    for (u8 bus = 0; bus < MAX_BUSES; ++bus) {
        for (u8 slot = 0; slot < 32; ++slot) {
            const u32 vendor_reg =
                read_config_raw(bus, slot, 0, REG_VENDOR);
            if ((vendor_reg & 0xFFFF) == 0xFFFF) continue;

            scan_function(bus, slot, 0);
            ++found;

            const u32 header_reg = read_config_raw(bus, slot, 0, REG_HEADER);
            if ((header_reg & 0x00800000u) != 0) { // multi-function bit
                for (u8 func = 1; func < 8; ++func) {
                    const u32 f = read_config_raw(bus, slot, func, REG_VENDOR);
                    if ((f & 0xFFFF) == 0xFFFF) continue;
                    scan_function(bus, slot, func);
                    ++found;
                }
            }
        }
    }
    return found;
}

} // namespace pci

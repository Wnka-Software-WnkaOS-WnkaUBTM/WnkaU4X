/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/capability.h"
#include "device/device.h"

namespace pci {

constexpr u8 REG_STATUS = 0x06;
constexpr u16 STATUS_CAP_LIST = 1u << 4;
constexpr u8 REG_CAP_PTR = 0x34;

// Capability IDs we care about. MSI-X is declared but not implemented yet.
constexpr u8 CAP_ID_MSI = 0x05;

// Reads/writes a dword from PCI configuration space.
u32 read_config(u8 bus, u8 slot, u8 func, u8 offset);
void write_config(u8 bus, u8 slot, u8 func, u8 offset, u32 value);

// Byte/word accessors. Implemented as read-modify-write of the containing
// dword, so they are safe on unaligned capability registers.
u8 config_read8(u8 bus, u8 slot, u8 func, u8 offset);
u16 config_read16(u8 bus, u8 slot, u8 func, u8 offset);
u32 config_read32(u8 bus, u8 slot, u8 func, u8 offset);
void config_write8(u8 bus, u8 slot, u8 func, u8 offset, u8 value);
void config_write16(u8 bus, u8 slot, u8 func, u8 offset, u16 value);
void config_write32(u8 bus, u8 slot, u8 func, u8 offset, u32 value);

// Convenience wrapper using the real hardware config space. Verifies the
// "capabilities list" status bit before walking.
bool capability_find(u8 bus, u8 slot, u8 func, u8 id, u8& offset_out);

// Reads a Base Address Register. For 64-bit BARs the following BAR holds the
// upper half. `size_out` is obtained by the standard "write all ones" probe
// with the original value restored. Returns false for I/O BARs and for
// malformed 64-bit pairs.
bool bar_get(u8 bus, u8 slot, u8 func, u8 bir, u64& base_out, u64& size_out);

// Enumerates PCI buses and registers every device in the device registry.
// Returns the number of devices found.
usize scan();

} // namespace pci

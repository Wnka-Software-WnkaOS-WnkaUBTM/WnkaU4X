/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/device.h"

namespace ahci {

constexpr usize MAX_DISKS = 32;

// Driver probe callback (registered through the driver manager).
bool probe(device::Device& dev);

// Registers the built-in AHCI driver with the driver manager.
void register_driver();

bool present();
usize disk_count();
usize find_disk(const char* name);
u64 sector_count(usize index = 0);
const char* model(usize index = 0);

// Reads `count` sectors starting at `lba` into `buffer` (DMA via staging).
bool read(u64 lba, u32 count, void* buffer, usize index = 0);

// Writes `count` sectors starting at `lba` from `buffer`.
bool write(u64 lba, u32 count, const void* buffer, usize index = 0);

// Registration of discovered drives is handled internally by the driver.

} // namespace ahci

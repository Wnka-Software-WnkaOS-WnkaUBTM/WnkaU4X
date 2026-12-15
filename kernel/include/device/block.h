/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace block {

using ReadFn = bool (*)(u64 lba, u32 count, void* buffer, void* context);
using WriteFn = bool (*)(u64 lba, u32 count, const void* buffer, void* context);

// A block device registered by a hardware driver (e.g. AHCI SATA).
struct BlockDevice {
    char name[24];
    u64 sector_size;
    u64 sector_count;
    ReadFn read;
    WriteFn write;
    const char* driver;
    void* context;
};

constexpr usize MAX_DEVICES = 32;

void init();
bool register_device(const BlockDevice& dev);
usize count();
const BlockDevice* at(usize index);
const BlockDevice* find_by_name(const char* name);

// Primary disk: the first registered block device.
const BlockDevice* primary();

// Routed to the primary device; false if none registered or on error.
bool read(u64 lba, u32 count, void* buffer);
bool write(u64 lba, u32 count, const void* buffer);

// Per-device block I/O APIs.
bool read_device(usize block_index, u64 lba, u32 count, void* buffer);
bool write_device(usize block_index, u64 lba, u32 count, const void* buffer);

bool select(usize block_index);
usize selected();

} // namespace block

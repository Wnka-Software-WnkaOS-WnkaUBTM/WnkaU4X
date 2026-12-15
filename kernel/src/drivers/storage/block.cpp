/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/block.h"
#include "core/string.h"

namespace {

block::BlockDevice g_devices[block::MAX_DEVICES];
usize g_count = 0;
usize g_selected = 0;

} // namespace

namespace block {

void init() {
    g_count = 0;
    g_selected = 0;
    for (usize i = 0; i < MAX_DEVICES; ++i) {
        g_devices[i].name[0] = '\0';
        g_devices[i].read = nullptr;
        g_devices[i].write = nullptr;
    }
}

bool register_device(const BlockDevice& dev) {
    if (g_count >= MAX_DEVICES || dev.read == nullptr) return false;
    for (usize i = 0; i < g_count; ++i) {
        if (strcmp(g_devices[i].name, dev.name) == 0) return false;
    }
    g_devices[g_count] = dev;
    g_devices[g_count].name[sizeof(g_devices[g_count].name) - 1] = '\0';
    ++g_count;
    return true;
}

usize count() { return g_count; }

const BlockDevice* at(usize index) {
    return index < g_count ? &g_devices[index] : nullptr;
}

const BlockDevice* find_by_name(const char* name) {
    if (name == nullptr) return nullptr;
    for (usize i = 0; i < g_count; ++i) {
        if (strcmp(g_devices[i].name, name) == 0) return &g_devices[i];
    }
    return nullptr;
}

const BlockDevice* primary() {
    return g_count != 0 ? &g_devices[0] : nullptr;
}

bool select(usize block_index) {
    if (block_index >= g_count) return false;
    g_selected = block_index;
    return true;
}

usize selected() { return g_selected; }

bool read(u64 lba, u32 count, void* buffer) {
    return read_device(g_selected, lba, count, buffer);
}

bool write(u64 lba, u32 count, const void* buffer) {
    return write_device(g_selected, lba, count, buffer);
}

bool read_device(usize block_index, u64 lba, u32 count, void* buffer) {
    const BlockDevice* dev = at(block_index);
    if (dev == nullptr || dev->read == nullptr || count == 0 || buffer == nullptr) return false;
    if (count > dev->sector_count || lba > dev->sector_count - count) return false;
    return dev->read(lba, count, buffer, dev->context);
}

bool write_device(usize block_index, u64 lba, u32 count, const void* buffer) {
    const BlockDevice* dev = at(block_index);
    if (dev == nullptr || dev->write == nullptr || count == 0 || buffer == nullptr) return false;
    if (count > dev->sector_count || lba > dev->sector_count - count) return false;
    return dev->write(lba, count, buffer, dev->context);
}

} // namespace block

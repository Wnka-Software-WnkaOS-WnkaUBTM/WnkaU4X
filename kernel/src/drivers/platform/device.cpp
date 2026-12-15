/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/device.h"
#include "core/string.h"

namespace {

device::Device g_devices[device::MAX_DEVICES];
usize g_count = 0;
device::LookupAlgorithm g_algorithm = device::LookupAlgorithm::Hash;
usize g_probe_count = 0;

// Bucket table for the hash algorithm: name hash -> device indices.
constexpr usize BUCKETS = 64;
constexpr usize BUCKET_DEPTH = 8;
i16 g_buckets[BUCKETS][BUCKET_DEPTH];
usize g_bucket_sizes[BUCKETS];

usize fnv1a(const char* s) {
    usize hash = 14695981039346656037ull;
    while (*s != '\0') {
        hash ^= static_cast<u8>(*s++);
        hash *= 1099511628211ull;
    }
    return hash;
}

usize bucket_of(const char* name) {
    return fnv1a(name) % BUCKETS;
}

} // namespace

namespace device {

void init() {
    g_count = 0;
    g_algorithm = LookupAlgorithm::Hash;
    for (usize b = 0; b < BUCKETS; ++b) g_bucket_sizes[b] = 0;
}

Device* add(const Device& dev) {
    if (g_count >= MAX_DEVICES) return nullptr;
    g_devices[g_count] = dev;
    Device* slot = &g_devices[g_count];

    const usize b = bucket_of(slot->name);
    if (g_bucket_sizes[b] < BUCKET_DEPTH) {
        g_buckets[b][g_bucket_sizes[b]++] = static_cast<i16>(g_count);
    }
    ++g_count;
    return slot;
}

usize count() { return g_count; }

const Device* at(usize index) {
    return index < g_count ? &g_devices[index] : nullptr;
}

const Device* find_by_name(const char* name) {
    g_probe_count = 0;
    if (name == nullptr) return nullptr;

    if (g_algorithm == LookupAlgorithm::Hash) {
        const usize b = bucket_of(name);
        const usize n = g_bucket_sizes[b];
        for (usize i = 0; i < n; ++i) {
            ++g_probe_count;
            const Device& d = g_devices[g_buckets[b][i]];
            if (strcmp(d.name, name) == 0) return &d;
        }
        return nullptr;
    }

    for (usize i = 0; i < g_count; ++i) {
        ++g_probe_count;
        if (strcmp(g_devices[i].name, name) == 0) return &g_devices[i];
    }
    return nullptr;
}

const Device* find_by_class(DeviceClass cls) {
    g_probe_count = 0;
    for (usize i = 0; i < g_count; ++i) {
        ++g_probe_count;
        if (g_devices[i].cls == cls) return &g_devices[i];
    }
    return nullptr;
}

usize count_by_class(DeviceClass cls) {
    usize n = 0;
    for (usize i = 0; i < g_count; ++i) {
        if (g_devices[i].cls == cls) ++n;
    }
    return n;
}

void set_algorithm(LookupAlgorithm algo) { g_algorithm = algo; }
LookupAlgorithm algorithm() { return g_algorithm; }
usize last_probe_count() { return g_probe_count; }

const char* class_name(DeviceClass cls) {
    switch (cls) {
        case DeviceClass::Unclassified: return "unclassified";
        case DeviceClass::Storage: return "storage";
        case DeviceClass::Network: return "network";
        case DeviceClass::Display: return "display";
        case DeviceClass::Input: return "input";
        case DeviceClass::Bridge: return "bridge";
        case DeviceClass::Serial: return "serial";
        case DeviceClass::Other: return "other";
        default: return "?";
    }
}

} // namespace device

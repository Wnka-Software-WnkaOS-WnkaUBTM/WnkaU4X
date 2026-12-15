/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace device {

enum class BusType : u8 {
    None,
    PCI,
};

enum class DeviceClass : u8 {
    Unclassified,
    Storage,
    Network,
    Display,
    Input,
    Bridge,
    Serial,
    Other,
};

// Registry entry describing one hardware device. Static allocation only:
// the registry is up before the heap, so no dynamic memory is used.
struct Device {
    char name[24];
    BusType bus;
    DeviceClass cls;
    u16 vendor_id;
    u16 device_id;
    // PCI location (valid when bus == PCI).
    u8 bus_num;
    u8 slot;
    u8 func;
    // Base address registers as read from config space.
    u32 bar[6];
    u8 irq;
    bool multifunc;
    // Attached driver (set by the driver manager on a successful probe).
    const struct Driver* driver;
    void* driver_data;
};

// Two lookup algorithms for the registry; switchable at runtime so both
// paths can be exercised from the shell.
enum class LookupAlgorithm : u8 {
    Linear, // O(n) scan over the device array
    Hash,   // O(1) FNV-1a name hash into a bucket table
};

constexpr usize MAX_DEVICES = 32;

void init();
// Registers a device by value; returns the registry copy or nullptr if full.
Device* add(const Device& dev);
usize count();
const Device* at(usize index);

// Lookups (respect the currently selected algorithm).
const Device* find_by_name(const char* name);
const Device* find_by_class(DeviceClass cls);
usize count_by_class(DeviceClass cls);

void set_algorithm(LookupAlgorithm algo);
LookupAlgorithm algorithm();
// Reports how many probes the last lookup performed (for the shell benchmark).
usize last_probe_count();

const char* class_name(DeviceClass cls);

// A driver declares which devices it can claim (class plus optional
// vendor/device id; 0xffff = any) and provides a probe callback that
// initializes the device on success.
using ProbeFn = bool (*)(Device& dev);

constexpr u16 ANY_ID = 0xFFFF;

struct Driver {
    char name[24];
    DeviceClass match_class;
    u16 match_vendor;
    u16 match_device;
    ProbeFn probe;
};

} // namespace device

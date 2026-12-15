/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Unified device/driver registry exposed through /sys/dev.  Devices are
// registered from the existing PCI/ACPI/AHCI/input/APIC/console registries;
// no hardware is probed twice.  Data files under /sys/dev are generated from
// this registry on demand.
namespace sysdev {

enum class Type : u8 {
    Pci,
    Acpi,
    Storage,
    Input,
    Cpu,
    Apic,
    IoApic,
    Rtc,
    Framebuffer,
    Serial,
    Other,
};

enum class State : u8 {
    Discovered,
    Registered,
    Initialized,
    Active,
    Suspended,
    Failed,
    Removed,
};

struct Device {
    bool used = false;
    u32 id = 0;
    char name[32] = {};
    Type type = Type::Other;
    State state = State::Discovered;
    char vendor[64] = {};
    u16 vendor_id = 0;
    u16 device_id = 0;
    char hwid[32] = {};
    char bus[16] = {};
    char class_name[16] = {};
    char driver[32] = {};
    i32 parent = -1;
};

struct Driver {
    char name[32] = {};
    Type type = Type::Other;
    u16 vendor_id = 0; // 0xffff matches any
    u16 device_id = 0;
    bool registered = false;
    bool active = false;
    u32 bound = 0;
};

constexpr usize MAX_DEVICES = 64;
constexpr usize MAX_DRIVERS = 24;

void init();
usize device_count();
usize driver_count();
const Device* device_at(usize index);
const Driver* driver_at(usize index);
const Device* find_device(const char* name);
const Driver* find_driver(const char* name);

// Safe rescan: registers only devices missing from the registry; existing
// entries are never duplicated.  Returns the number of newly added devices.
usize rescan();

// KmodD publishes drivers that arrived from boot-supplied modules.  Unregister
// refuses while the driver is still bound to a device.
bool register_module_driver(const char* name, Type type, u16 vendor_id,
                            u16 device_id);
bool unregister_module_driver(const char* name);

bool bind(const char* driver_name, const char* device_name);
bool unbind(const char* device_name);
// Removes a device from the registry and deletes its /sys/dev VFS subtree.
bool remove(const char* device_name);
bool set_state(const char* device_name, State state);

// Registers a USB device discovered by the USB core in the /sys/dev tree.
bool register_usb_device(const char* name, u16 vendor_id, u16 device_id,
                         const char* class_name, const char* controller);

// Regenerates /sys/dev files from the current registry.
bool publish();

const char* type_name(Type type);
const char* state_name(State state);

void print_devices();
void print_driver(const Driver& driver);
void print_drivers();
void print_buses();
void print_classes();
void print_tree();

} // namespace sysdev
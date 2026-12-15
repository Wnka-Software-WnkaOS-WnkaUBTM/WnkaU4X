/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/device.h"
#include "drivers/usb.h"

// EHCI host controller driver.  Stage 1: PCI detection, MMIO mapping, BIOS
// ownership handoff, controller reset, port power/routing and port status.
// Transfer scheduling (async/periodic/split) is built on top of this.
namespace usb {
namespace ehci {

// PCI class 0x0c, subclass 0x03, prog-if 0x20.
constexpr u8 PCI_PROGIF = 0x20;

// N_PORTS is a 4-bit field; the practical maximum is 15.
constexpr usize MAX_PORTS = 16;

enum class PortSpeed : u8 {
    Full = 0,
    Low = 1,
    High = 2,
    Unknown = 3,
};

struct Controller {
    bool initialized = false;
    char name[24] = {};
    u8 bus = 0;
    u8 slot = 0;
    u8 func = 0;
    u64 mmio_phys = 0;
    usize mmio_size = 0;
    void* mmio = nullptr;
    u8 caplength = 0;
    u16 hciversion = 0;
    u32 hcsparams = 0;
    u32 hccparams = 0;
    u8 num_ports = 0;
    bool port_power_control = false;
    bool has_64bit = false;
    bool legacy_supported = false;
    bool bios_owned = false;
};

// Driver probe. Safe to call for any PCI device: rejects anything that is
// not an EHCI controller before touching its BAR/MMIO.
bool probe(device::Device& dev);
void register_driver();

const Controller* controller();
// Generic controller view used by usb::enumerate() and the transfer core.
const usb::Controller* usb_controller();
u8 port_count();
bool port_connected(u8 port);
bool port_enabled(u8 port);
PortSpeed port_speed(u8 port);
const char* speed_name(PortSpeed speed);

// Issues a port reset and waits for the port to enable. Returns true when the
// port still reports a connected device afterwards.
bool reset_port(u8 port);

// Prints the controller and per-port state.
void print();
void dump_ports();

} // namespace ehci
} // namespace usb

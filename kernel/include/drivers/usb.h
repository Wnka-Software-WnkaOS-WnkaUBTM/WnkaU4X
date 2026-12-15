/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/device.h"
#include "mm/dma.h"

// USB host controller abstraction. Plain structs + function-pointer tables:
// no virtual functions, no RTTI, no exceptions (freestanding ABI).
namespace usb {

enum class Speed : u8 { Low, Full, High, Super };
enum class TransferStatus : u8 { Ok, Stall, Error, Timeout, NoDevice };

struct Endpoint {
    u8 address = 0;
    u8 max_packet = 0;
    u8 interval = 0;
    bool interrupt_in = false;
};

struct Interface {
    u8 number = 0;
    u8 alt = 0;
    u8 class_code = 0;
    u8 subclass = 0;
    u8 protocol = 0;
    Endpoint endpoints[16];
    u8 endpoint_count = 0;
};

struct Device {
    u8 address = 0;
    u8 port = 0xFF; // root port index, 0xFF = unknown
    Speed speed = Speed::Full;
    u16 vendor = 0;
    u16 product = 0;
    u16 max_packet0 = 8; // 512 for SuperSpeed control endpoints
    Interface interfaces[4];
    u8 interface_count = 0;
    bool configured = false;
};

struct Controller {
    enum class Type : u8 { UHCI, OHCI, EHCI, XHCI };
    Type type = Type::UHCI;
    u16 io_base = 0;
    u64 mmio_phys = 0;
    void* mmio = nullptr;
    u8 num_ports = 0;
    bool running = false;
    dma::Buffer* frame_list = nullptr;
    dma::Buffer* descriptors = nullptr;
    // Ops are filled by the concrete controller driver.
    bool (*control)(Controller&, Device&, u8 request_type, u8 request,
                    u16 value, u16 index, void* data, u16 length);
    bool (*get_descriptor)(Controller&, Device&, u8 type, u8 index,
                           void* data, u16 length);
    bool (*set_address)(Controller&, Device&, u8 address);
    bool (*set_configuration)(Controller&, Device&, u8 config);
    bool (*submit_interrupt_in)(Controller&, Device&, Endpoint& ep,
                                void* data, u16 length);
    bool (*poll_interrupt)(Controller&, Endpoint& ep, void* data,
                           u16* length_out);
};

// Preferred controller: EHCI when both EHCI and its UHCI companions exist.
Controller* active_controller();

// Enumeration of devices behind the active controller.
usize enumerate(Controller& controller);
// Hotplug: enumerate newly connected ports without tearing down existing
// devices; remove devices whose ports disconnected. Safe to call periodically.
usize poll_hotplug(Controller& controller);
usize device_count();
const Device* device_at(usize index);

// Bounds-checked configuration descriptor parser. Rejects truncated or
// malformed descriptors instead of reading past the buffer.
bool parse_configuration(const u8* data, u16 length, Device& device);
bool find_hid_interface(const Device& device, u8& interface_out,
                        u8& protocol_out, Endpoint& endpoint_out);

// UHCI driver (class 0x0c 0x03 prog-if 0x00).
namespace uhci {
void register_driver();
bool probe(device::Device& dev);
const Controller* controller();
usize port_count();
bool port_connected(u8 port);
bool port_enabled(u8 port);
bool reset_port(u8 port);
// Dumps frame number, USB status and per-endpoint TD state, NAK/completion
// counters and the decoded completion reason.
void dump_diagnostics();
} // namespace uhci

} // namespace usb
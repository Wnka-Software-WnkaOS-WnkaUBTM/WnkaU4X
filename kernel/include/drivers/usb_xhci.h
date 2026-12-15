/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/device.h"
#include "drivers/usb.h"
#include "mm/dma.h"

// xHCI host controller driver.
//
// The controller is fully started by probe(): PCI memory decode and bus
// mastering are enabled, firmware ownership is taken over, the controller is
// reset, DCBAA/command ring/event ring/interrupter 0 are programmed and RUN is
// asserted. Root-port reset, slot enable/address device and synchronous
// control transfers are implemented on top of a polled event ring.
namespace usb {
namespace xhci {

// PCI class 0x0c, subclass 0x03, prog-if 0x30.
constexpr u8 PCI_PROGIF = 0x30;

// Capability register offsets (relative to BAR0).
constexpr u8 CAP_CAPLENGTH = 0x00;
constexpr u8 CAP_HCIVERSION = 0x02;
constexpr u8 CAP_HCSPARAMS1 = 0x04;
constexpr u8 CAP_HCSPARAMS2 = 0x08;
constexpr u8 CAP_HCSPARAMS3 = 0x0C;
constexpr u8 CAP_HCCPARAMS1 = 0x10;
constexpr u8 CAP_DBOFF = 0x14;
constexpr u8 CAP_RTSOFF = 0x18;
constexpr u8 CAP_HCCPARAMS2 = 0x1C;

// xHCI alignment requirements for the data structures owned by the driver.
constexpr u64 DCBAA_ALIGNMENT = 64;
constexpr u64 SCRATCHPAD_ARRAY_ALIGNMENT = 64;
constexpr u64 SCRATCHPAD_PAGE_SIZE = 4096;

// HCCPARAMS1 flags.
constexpr u32 HCC_AC64 = 1u << 0;
constexpr u32 HCC_BNC = 1u << 1;
constexpr u32 HCC_CSZ = 1u << 2;
constexpr u32 HCC_PPC = 1u << 3;
constexpr u32 HCC_XECP_SHIFT = 16;
constexpr u32 HCC_XECP_MASK = 0xFFFFu;

// USB Legacy Support extended capability ID.
constexpr u16 EXT_CAP_USB_LEGACY = 0x0001;
constexpr u8 LEGACY_CTRL_STATUS = 0x02;
constexpr u32 LEGACY_BIOS_OWNED = 1u << 0;
constexpr u32 LEGACY_OS_OWNED = 1u << 1;

// Driver-side limits. They keep DMA usage bounded while covering every root
// port on the common laptop controllers (typically 4-16 ports).
constexpr u8 MAX_PORTS = 32;
constexpr u8 MAX_SLOTS = 16;
constexpr u8 MAX_CONTEXT_SIZE = 64;

struct Capabilities {
    bool valid = false;
    u8 caplength = 0;
    u16 hciversion = 0;
    u32 hcsparams1 = 0;
    u32 hcsparams2 = 0;
    u32 hcsparams3 = 0;
    u32 hccparams1 = 0;
    u32 dboff = 0;
    u32 rtsoff = 0;
    u32 hccparams2 = 0;
    bool hccparams2_available = false;
    u16 max_slots = 0;
    u16 max_interrupters = 0;
    u16 max_ports = 0;
    u16 max_scratchpad = 0;
    bool ac64 = false;
    bool bnc = false;
    bool ecp = false;
    bool csz = false;
    bool ppc = false;
    u8 context_size = 32;
    bool legacy_supported = false;
    bool bios_owned = false;
    bool os_owned = false;
};

// Controller-owned DMA resources. All addresses here are physical; the
// kernel uses identity mapping, but virt is never programmed into hardware.
struct DmaContext {
    dma::Buffer* dcbaa = nullptr;       // (MaxSlots + 1) * 8 bytes
    dma::Buffer* scratchpad = nullptr;  // MaxScratchpad * 8 bytes (array)
    dma::Buffer** pages = nullptr;      // individual 4 KiB scratchpad pages
    usize page_count = 0;
    u64 dcbaa_phys = 0;
    u64 scratchpad_phys = 0;
    u64 alignment = 64;
    u64 max_address = 0;
    bool ready = false;
};

// HCSPARAMS2 scratchpad decoding: Low = bits 31:27, High = bits 25:21,
// bit 26 (SPR) is ignored. Max is (0x1F << 5) | 0x1F = 1023.
u16 decode_scratchpad_count(u32 hcsparams2);

// HCCPARAMS2 exists when CAPLENGTH covers 0x1C and HCIVERSION >= 1.00.
bool hccparams2_available(u8 caplength, u16 hciversion);

// True when bar_phys + bar_size does not wrap the 64-bit address space.
bool bar_range_valid(u64 bar_phys, u64 bar_size);

// Unit checks for decoding, HCCPARAMS2 gating and BAR overflow.
bool selftest();

// State of the detected controller.
struct Controller {
    bool initialized = false;
    bool started = false;
    bool legacy_handoff = false;
    char name[24] = {};
    u8 bus = 0;
    u8 slot = 0;
    u8 func = 0;
    u64 mmio_phys = 0;
    usize mmio_size = 0;
    void* mmio = nullptr;
    Capabilities caps;
    u64 dma_alignment = 64;
    u64 dma_max_address = 0;
    DmaContext dma;
    u8 ports_enabled = 0;
    u8 slots_enabled = 0;
    u8 context_size = 32;
    u8 num_ports = 0;
};

const Controller* controller();
const DmaContext* dma_context();

// Generic controller view used by usb::enumerate(), usb::active_controller()
// and the transfer core.
const usb::Controller* usb_controller();

// Driver probe: detects, initializes, starts and begins polling the
// controller. Safe for any PCI device: rejects non-xHCI functions before
// touching their BAR.
bool probe(device::Device& dev);
void register_driver();

// Stops the controller and releases every DMA resource. Safe to call more
// than once; probe() calls it on any initialization failure.
bool stop();

// Root-port helpers. Port numbers are 0-based here (the hardware uses 1-based
// port numbers; the driver translates at the MMIO boundary).
u8 port_count();
bool port_connected(u8 port);
bool port_enabled(u8 port);
const char* port_speed_label(u8 port);
usb::Speed port_speed(u8 port);
bool reset_port(u8 port);

// Enables a slot for the connected device on `port` and assigns its address
// with the Address Device command. Fills device.address/speed/max_packet0.
// Call after reset_port() has completed.
bool begin_device(u8 port, usb::Device& device);

// Disables every slot owned by the driver. Call before rescanning ports so a
// second enumeration can re-address devices that are already active.
void release_devices();

// Prints the controller state and one line per root port.
void print();
void dump_ports();

} // namespace xhci
} // namespace usb

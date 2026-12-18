/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// WnkaLVM = Wnka Linux Virtual Machine.  A Linux 6.x guest keeps the vendor
// driver (the "driver brain"); WKernelU4X owns the real device (the "hands").
// The guest sees a paravirtual PCI device whose MMIO accesses become messages
// on this channel.  Nothing here depends on VT-x yet: this is the stable
// protocol layer both sides will use.
namespace lvm {

constexpr u16 VENDOR_ID = 0x574e; // "WN"
constexpr u16 DEVICE_ID = 0x4b41; // "KA"
constexpr u32 VERSION = 1;
constexpr u32 MAX_MESSAGE = 256;

enum class Message : u32 {
    Hello = 1,
    DeviceProbe,
    MmioRead,
    MmioWrite,
    DmaAlloc,
    DmaMap,
    IrqEnable,
    IrqAck,
    FrameReady,
    Shutdown,
};

struct Header {
    u32 type;
    u32 length; // header + payload bytes
    u64 request_id;
};

struct ReplyHeader {
    u32 type;
    u32 length; // reply header + payload bytes
    u64 request_id;
    int status; // 0 = ok, negative = error
};

struct HelloReply {
    u32 version;
    u32 max_message;
    u16 vendor;
    u16 device;
};

struct DeviceProbeReply {
    u16 vendor;
    u16 device;
    u32 bar_size;
};

struct MmioRequest {
    u64 offset;
    u32 size;
    u64 value; // value on write, ignored on read
};

struct MmioReply {
    u64 value;
    u32 state; // bit 0: IRQ pending, bit 1: frame ready
};

struct DmaRequest {
    u64 pages;
    u64 guest_pfn;
};

struct DmaReply {
    u64 handle;
    u64 host_paddr;
};

struct VectorRequest {
    u32 vector;
};

static_assert(sizeof(Header) == 16);
static_assert(sizeof(ReplyHeader) == 24);
static_assert(sizeof(MmioRequest) == 24);
static_assert(sizeof(MmioReply) == 16);

// Bring up the backend and its synthetic test device.
void init();

// True while the backend accepts messages.
bool available();

// Exercise hello/probe/MMIO/DMA/IRQ/frame/shutdown against the synthetic
// device.  Used by `lvm selftest` and tools/test-wnkalvm.sh.
bool selftest();

} // namespace lvm

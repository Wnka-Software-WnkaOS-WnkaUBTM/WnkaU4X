/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* WnkaLVM backend for the synthetic paravirtual PCI device.
 *
 * A Linux guest driver will eventually bind to this device and issue MMIO
 * accesses; VT-x EPT violations turn those into dispatch() calls.  This file
 * implements the backend half without depending on a guest, so the protocol
 * can be tested on real Wnka hardware today. */
#include "lvm/wnkalvm.h"

#include "core/log.h"
#include "core/string.h"

namespace lvm {
namespace {

constexpr u64 REG_CTRL = 0;
constexpr u64 REG_STATUS = 4;
constexpr u64 REG_DATA = 8;
constexpr u64 REG_IRQ_ACK = 12;
constexpr u64 BAR_SIZE = 16;

constexpr u32 CTRL_START = 1u;
constexpr u32 STATUS_IRQ = 1u;
constexpr u32 STATUS_FRAME = 2u;

struct SyntheticDevice {
    u32 reg[4]; // CTRL, STATUS, DATA, IRQ_ACK
    bool irq_enabled;
};

struct Empty {};

SyntheticDevice g_device;
u64 g_next_handle;
bool g_ready;

void reset_device() {
    memset(&g_device, 0, sizeof(g_device));
    g_next_handle = 1;
    g_ready = true;
}

bool write_reply(void* out, usize capacity, usize* out_len, u32 type,
                 u64 request_id, int status, const void* payload,
                 usize payload_len) {
    ReplyHeader reply;
    reply.type = type;
    reply.length = static_cast<u32>(sizeof(ReplyHeader) + payload_len);
    reply.request_id = request_id;
    reply.status = status;
    if (reply.length > capacity) return false;
    memcpy(out, &reply, sizeof(reply));
    if (payload_len != 0) {
        memcpy(static_cast<u8*>(out) + sizeof(reply), payload, payload_len);
    }
    *out_len = reply.length;
    return true;
}

bool dispatch_impl(const void* buffer, usize length, void* out, usize capacity,
              usize* out_len) {
    if (!g_ready || buffer == nullptr || out == nullptr || out_len == nullptr) {
        return false;
    }
    if (length < sizeof(Header) || length > MAX_MESSAGE) return false;

    Header request;
    memcpy(&request, buffer, sizeof(request));
    if (request.length != length) return false;

    const u8* body = static_cast<const u8*>(buffer) + sizeof(Header);
    const usize body_len = length - sizeof(Header);
    const u32 type = request.type;

    if (type == static_cast<u32>(Message::Hello)) {
        HelloReply reply;
        reply.version = VERSION;
        reply.max_message = MAX_MESSAGE;
        reply.vendor = VENDOR_ID;
        reply.device = DEVICE_ID;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           &reply, sizeof(reply));
    }

    if (type == static_cast<u32>(Message::DeviceProbe)) {
        DeviceProbeReply reply;
        reply.vendor = VENDOR_ID;
        reply.device = DEVICE_ID;
        reply.bar_size = static_cast<u32>(BAR_SIZE);
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           &reply, sizeof(reply));
    }

    if (type == static_cast<u32>(Message::MmioRead)) {
        if (body_len < sizeof(MmioRequest)) return false;
        MmioRequest mmio;
        memcpy(&mmio, body, sizeof(mmio));
        if (mmio.offset >= BAR_SIZE || mmio.size == 0 ||
            mmio.size > 8 || (mmio.offset % 4) != 0) {
            return write_reply(out, capacity, out_len, type,
                               request.request_id, -1, nullptr, 0);
        }
        MmioReply reply;
        reply.value = g_device.reg[mmio.offset / 4];
        reply.state = g_device.reg[REG_STATUS / 4];
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           &reply, sizeof(reply));
    }

    if (type == static_cast<u32>(Message::MmioWrite)) {
        if (body_len < sizeof(MmioRequest)) return false;
        MmioRequest mmio;
        memcpy(&mmio, body, sizeof(mmio));
        if (mmio.offset >= BAR_SIZE || mmio.size == 0 ||
            mmio.size > 8 || (mmio.offset % 4) != 0) {
            return write_reply(out, capacity, out_len, type,
                               request.request_id, -1, nullptr, 0);
        }
        const u32 index = static_cast<u32>(mmio.offset / 4);
        g_device.reg[index] = static_cast<u32>(mmio.value);
        if (index == REG_CTRL / 4 && (mmio.value & CTRL_START) != 0) {
            g_device.reg[REG_DATA / 4] = 0xa5a5u;
            g_device.reg[REG_STATUS / 4] |= STATUS_FRAME;
            if (g_device.irq_enabled) g_device.reg[REG_STATUS / 4] |= STATUS_IRQ;
        } else if (index == REG_IRQ_ACK / 4) {
            g_device.reg[REG_STATUS / 4] &= ~STATUS_IRQ;
        }
        MmioReply reply;
        reply.value = g_device.reg[index];
        reply.state = g_device.reg[REG_STATUS / 4];
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           &reply, sizeof(reply));
    }

    if (type == static_cast<u32>(Message::DmaAlloc) ||
        type == static_cast<u32>(Message::DmaMap)) {
        if (body_len < sizeof(DmaRequest)) return false;
        DmaRequest dma;
        memcpy(&dma, body, sizeof(dma));
        if (dma.pages == 0) {
            return write_reply(out, capacity, out_len, type,
                               request.request_id, -1, nullptr, 0);
        }
        DmaReply reply;
        reply.handle = g_next_handle++;
        // The real backend will hand out host pages shared with the guest via
        // EPT.  The synthetic device only needs a stable, unique handle.
        reply.host_paddr = reply.handle * 4096u;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           &reply, sizeof(reply));
    }

    if (type == static_cast<u32>(Message::IrqEnable)) {
        if (body_len < sizeof(VectorRequest)) return false;
        VectorRequest irq;
        memcpy(&irq, body, sizeof(irq));
        g_device.irq_enabled = irq.vector != 0;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           nullptr, 0);
    }

    if (type == static_cast<u32>(Message::IrqAck)) {
        g_device.reg[REG_STATUS / 4] &= ~STATUS_IRQ;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           nullptr, 0);
    }

    if (type == static_cast<u32>(Message::FrameReady)) {
        g_device.reg[REG_STATUS / 4] |= STATUS_FRAME;
        if (g_device.irq_enabled) g_device.reg[REG_STATUS / 4] |= STATUS_IRQ;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           nullptr, 0);
    }

    if (type == static_cast<u32>(Message::Shutdown)) {
        g_ready = false;
        return write_reply(out, capacity, out_len, type, request.request_id, 0,
                           nullptr, 0);
    }

    return write_reply(out, capacity, out_len, type, request.request_id, -1,
                       nullptr, 0);
}

template <typename T>
bool make_request(Message type, u64 request_id, const T* body, u8* buffer,
                  usize* length) {
    Header header;
    header.type = static_cast<u32>(type);
    header.length = static_cast<u32>(sizeof(Header) + (body == nullptr ? 0 : sizeof(T)));
    header.request_id = request_id;
    if (header.length > MAX_MESSAGE) return false;
    memcpy(buffer, &header, sizeof(header));
    if (body != nullptr) {
        memcpy(buffer + sizeof(Header), body, sizeof(T));
    }
    *length = header.length;
    return true;
}

bool reply_ok(const u8* reply, usize reply_len, Message expected,
              u64 request_id) {
    if (reply_len < sizeof(ReplyHeader)) return false;
    ReplyHeader header;
    memcpy(&header, reply, sizeof(header));
    return header.type == static_cast<u32>(expected) &&
           header.request_id == request_id && header.status == 0 &&
           header.length == reply_len;
}

template <typename T>
bool payload(const u8* reply, usize reply_len, T* out) {
    if (reply_len < sizeof(ReplyHeader) + sizeof(T)) return false;
    memcpy(out, reply + sizeof(ReplyHeader), sizeof(T));
    return true;
}

} // namespace

void init() { reset_device(); }

bool available() { return g_ready; }

bool dispatch(const void* request, usize request_len, void* reply,
              usize reply_capacity, usize* reply_len) {
    return dispatch_impl(request, request_len, reply, reply_capacity, reply_len);
}

bool selftest() {
    reset_device();

    u8 request[MAX_MESSAGE];
    u8 reply[MAX_MESSAGE];
    usize request_len = 0;
    usize reply_len = 0;

    if (!make_request(Message::Hello, 1, static_cast<const Empty*>(nullptr), request,
                      &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::Hello, 1)) {
        return false;
    }
    HelloReply hello;
    if (!payload(reply, reply_len, &hello) || hello.version != VERSION ||
        hello.vendor != VENDOR_ID || hello.device != DEVICE_ID) {
        return false;
    }

    if (!make_request(Message::DeviceProbe, 2, static_cast<const Empty*>(nullptr),
                      request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::DeviceProbe, 2)) {
        return false;
    }
    DeviceProbeReply probe;
    if (!payload(reply, reply_len, &probe) || probe.vendor != VENDOR_ID ||
        probe.device != DEVICE_ID || probe.bar_size != BAR_SIZE) {
        return false;
    }

    MmioRequest start;
    memset(&start, 0, sizeof(start));
    start.offset = REG_CTRL;
    start.size = 4;
    start.value = CTRL_START;
    if (!make_request(Message::MmioWrite, 3, &start, request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::MmioWrite, 3)) {
        return false;
    }
    MmioReply written;
    if (!payload(reply, reply_len, &written) ||
        written.value != CTRL_START || (written.state & STATUS_FRAME) == 0) {
        return false;
    }

    DmaRequest dma;
    memset(&dma, 0, sizeof(dma));
    dma.pages = 1;
    if (!make_request(Message::DmaAlloc, 4, &dma, request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::DmaAlloc, 4)) {
        return false;
    }
    DmaReply buffer;
    if (!payload(reply, reply_len, &buffer) || buffer.handle == 0 ||
        buffer.host_paddr == 0) {
        return false;
    }

    VectorRequest irq;
    memset(&irq, 0, sizeof(irq));
    irq.vector = 32;
    if (!make_request(Message::IrqEnable, 5, &irq, request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::IrqEnable, 5)) {
        return false;
    }

    if (!make_request(Message::FrameReady, 6, static_cast<const Empty*>(nullptr),
                      request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::FrameReady, 6)) {
        return false;
    }

    MmioRequest status;
    memset(&status, 0, sizeof(status));
    status.offset = REG_STATUS;
    status.size = 4;
    if (!make_request(Message::MmioRead, 7, &status, request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::MmioRead, 7)) {
        return false;
    }
    MmioReply current;
    if (!payload(reply, reply_len, &current) ||
        (current.state & (STATUS_IRQ | STATUS_FRAME)) !=
            (STATUS_IRQ | STATUS_FRAME)) {
        return false;
    }

    if (!make_request(Message::Shutdown, 8, static_cast<const Empty*>(nullptr),
                      request, &request_len) ||
        !dispatch_impl(request, request_len, reply, sizeof(reply), &reply_len) ||
        !reply_ok(reply, reply_len, Message::Shutdown, 8) || available()) {
        return false;
    }

    reset_device();
    log::printf("[wnkalvm] selftest: hello/probe/mmio/dma/irq/frame ok\n");
    return true;
}

} // namespace lvm

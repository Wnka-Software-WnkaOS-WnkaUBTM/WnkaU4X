/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb.h"
#include "arch/arch.h"
#include "arch/io.h"
#include "core/log.h"
#include "core/string.h"
#include "device/device.h"
#include "device/driver.h"
#include "device/pci.h"
#include "drivers/apic.h"
#include "drivers/usb_transfer.h"

namespace {

constexpr u16 USB_CMD = 0x00;
constexpr u16 USB_STS = 0x02;
constexpr u16 USB_INTR = 0x04;
constexpr u16 FRAME_BASE = 0x08;
constexpr u16 PORT1 = 0x10;

constexpr u16 CMD_RUN = 1u << 0;
constexpr u16 CMD_HCRESET = 1u << 1;
constexpr u16 CMD_GRESET = 1u << 2;
constexpr u16 STS_HALTED = 1u << 5;

constexpr u16 PORT_CONNECTED = 1u << 0;
constexpr u16 PORT_CONN_CHANGE = 1u << 1;
constexpr u16 PORT_ENABLED = 1u << 2;
constexpr u16 PORT_EN_CHANGE = 1u << 3;
constexpr u16 PORT_LOWSPEED = 1u << 8;
constexpr u16 PORT_RESET = 1u << 9;
constexpr u16 PORT_RWC = PORT_CONN_CHANGE | PORT_EN_CHANGE;

constexpr u32 LINK_TERMINATE = 1u << 0;
constexpr u32 LINK_QH = 1u << 1;
constexpr u32 LINK_DEPTH = 1u << 2;
// QH link-pointer bit 1 is the Halt flag (different meaning from the frame
// list selector bit at the same position).
constexpr u32 QH_HALT = 1u << 1;

constexpr u32 TD_LEN_MASK = 0x7FF;
constexpr u32 TD_BITSTUFF = 1u << 17;
constexpr u32 TD_CRC_TIMEOUT = 1u << 18;
constexpr u32 TD_NAK = 1u << 19;
constexpr u32 TD_BABBLE = 1u << 20;
constexpr u32 TD_DATABUFFER = 1u << 21;
constexpr u32 TD_STALLED = 1u << 22;
constexpr u32 TD_ACTIVE = 1u << 23;
constexpr u32 TD_IOC = 1u << 24;
constexpr u32 TD_LOWSPEED = 1u << 26;
constexpr u32 TD_ERROR_MASK = 3u << 27;
constexpr u32 TD_SPD = 1u << 29;
constexpr u32 TD_ERROR_BITS = 3u << 27;

constexpr u32 TOK_ADDR_SHIFT = 8;
constexpr u32 TOK_ENDP_SHIFT = 15;
constexpr u32 TOK_TOGGLE = 1u << 19;
constexpr u32 TOK_MAXLEN_SHIFT = 21;

constexpr u8 PID_IN = 0x69;
constexpr u8 PID_OUT = 0xE1;
constexpr u8 PID_SETUP = 0x2D;

constexpr usize FRAME_ENTRIES = 1024;
constexpr usize MAX_TDS = 16;
constexpr usize MAX_QHS = 8;

struct WNK_PACKED TD {
    volatile u32 link;
    volatile u32 status;
    volatile u32 token;
    volatile u32 buffer;
    u32 reserved[4];
};
static_assert(sizeof(TD) == 32);

struct WNK_PACKED QH {
    volatile u32 head;
    volatile u32 element;
    u32 reserved[6];
};
static_assert(sizeof(QH) == 32);

usb::Controller g_controller;
bool g_present = false;
u8 g_next_qh = 0;
u8 g_next_td = 0;

u16 read16(u16 reg) { return inw(static_cast<u16>(g_controller.io_base + reg)); }
void write16(u16 reg, u16 value) {
    outw(static_cast<u16>(g_controller.io_base + reg), value);
}

// Probe-time accessors: the global controller must stay untouched until the
// reset has actually succeeded, otherwise a failed probe (for example on the
// SMBus function that shares the USB program interface byte) would leave
// g_controller pointing at the wrong I/O range.
u16 io_read16(u16 base, u16 reg) {
    return inw(static_cast<u16>(base + reg));
}
void io_write16(u16 base, u16 reg, u16 value) {
    outw(static_cast<u16>(base + reg), value);
}

u32 frame_phys() {
    return static_cast<u32>(g_controller.frame_list->dma_address);
}
TD* td_pool() { return static_cast<TD*>(g_controller.descriptors->virt); }

void port_set(u16 reg, u16 mask) {
    const u16 value = static_cast<u16>((read16(reg) | mask) & ~PORT_RWC);
    write16(reg, value);
}

void port_clear(u16 reg, u16 mask) {
    u16 value = read16(reg);
    value = static_cast<u16>(value & ~PORT_RWC);
    value = static_cast<u16>(value & ~mask);
    value = static_cast<u16>(value | (PORT_RWC & mask));
    write16(reg, value);
}

void delay_ms(u32 ms) {
    const u32 hz = timer::frequency();
    if (hz == 0) return;
    const u64 target = timer::ticks() + static_cast<u64>(hz) * ms / 1000ull + 1;
    while (timer::ticks() < target) asm volatile("pause");
}

QH* alloc_qh() {
    if (g_next_qh >= MAX_QHS) return nullptr;
    auto* qh = reinterpret_cast<QH*>(
        static_cast<u8*>(g_controller.descriptors->virt) +
        MAX_TDS * sizeof(TD) + g_next_qh * sizeof(QH));
    memset(qh, 0, sizeof(*qh));
    ++g_next_qh;
    return qh;
}

TD* alloc_td() {
    if (g_next_td >= MAX_TDS) return nullptr;
    TD* td = td_pool() + g_next_td;
    memset(td, 0, sizeof(*td));
    ++g_next_td;
    return td;
}

u32 td_phys(const TD* td) {
    return static_cast<u32>(
        g_controller.descriptors->dma_address +
        (reinterpret_cast<const u8*>(td) -
         static_cast<const u8*>(g_controller.descriptors->virt)));
}

u32 qh_phys(const QH* qh) {
    return static_cast<u32>(
        g_controller.descriptors->dma_address +
        (reinterpret_cast<const u8*>(qh) -
         static_cast<const u8*>(g_controller.descriptors->virt)));
}

// `buffer_phys` must be a physical DMA address, never a kernel virtual one.
void init_td(TD* td, TD* prev, bool low_speed, u8 address, u8 endpoint,
             bool toggle, u8 pid, u16 length, u32 buffer_phys) {
    const u32 encoded = (static_cast<u32>(length - 1) & TD_LEN_MASK)
                        << TOK_MAXLEN_SHIFT;
    td->status = TD_ERROR_BITS | TD_ACTIVE;
    if (low_speed) td->status |= TD_LOWSPEED;
    td->token = encoded |
        (static_cast<u32>(address & 0x7F) << TOK_ADDR_SHIFT) |
        (static_cast<u32>(endpoint & 0x0F) << TOK_ENDP_SHIFT) |
        (toggle ? TOK_TOGGLE : 0) | pid;
    td->buffer = buffer_phys;
    td->link = LINK_TERMINATE;
    if (prev != nullptr) {
        prev->link = td_phys(td) | LINK_DEPTH;
    }
    // Publish the descriptor to the controller after all fields are written.
    asm volatile("mfence" ::: "memory");
}

// UHCI Actual Length: (field + 1) modulo 0x800, so 0x7FF means zero bytes.
u16 td_actual_length(u32 status) {
    return static_cast<u16>(((status & TD_LEN_MASK) + 1u) & TD_LEN_MASK);
}

bool wait_tds(TD* first, u32& actual) {
    const u64 deadline = timer::ticks() +
        (timer::frequency() == 0 ? 1 : timer::frequency() / 2);
    while (timer::ticks() < deadline) {
        bool busy = false;
        for (TD* td = first; td != nullptr;) {
            if ((td->status & TD_ACTIVE) != 0) busy = true;
            const u32 next = td->link;
            TD* following = nullptr;
            if ((next & LINK_TERMINATE) == 0) {
                following = reinterpret_cast<TD*>(
                    static_cast<u8*>(g_controller.descriptors->virt) +
                    (next & ~0xFul) -
                    g_controller.descriptors->dma_address);
            }
            td = following;
        }
        if (!busy) break;
        asm volatile("pause");
    }
    bool success = true;
    actual = 0;
    for (TD* td = first; td != nullptr;) {
        const u32 status = td->status;
        if ((status & TD_ACTIVE) != 0 ||
            (status & (TD_BITSTUFF | TD_CRC_TIMEOUT | TD_BABBLE |
                       TD_DATABUFFER | TD_STALLED)) != 0) {
            success = false;
        }
        actual += td_actual_length(status);
        const u32 next = td->link;
        TD* following = nullptr;
        if ((next & LINK_TERMINATE) == 0) {
            following = reinterpret_cast<TD*>(
                static_cast<u8*>(g_controller.descriptors->virt) +
                (next & ~0xFul) -
                g_controller.descriptors->dma_address);
        }
        td = following;
    }
    return success;
}

struct InterruptContext {
    bool used = false;
    u8 slot = 0;
    u8 period = 8;        // frames between service slots (from bInterval)
    u8 ep_address = 0;
    u8 device_address = 0;
    bool low_speed = false;
    u8 toggle = 0;
    u16 length = 0;
    void* user_data = nullptr;
    TD* td = nullptr;
    QH* qh = nullptr;
    dma::Buffer* buffer = nullptr;
    void* owner = nullptr;        // owning usb::Transfer, if any
    u32 attempts = 0;
    u32 naks = 0;
    u32 completions = 0;
    u32 errors = 0;
    u32 last_status = 0;
};
InterruptContext g_interrupt[4];

InterruptContext* find_context(u8 ep_address) {
    for (auto& context : g_interrupt) {
        if (context.used && context.ep_address == ep_address) return &context;
    }
    return nullptr;
}

// True when frame `index` belongs to an active periodic endpoint. Control
// transfers must not overwrite those frame-list entries.
bool periodic_slot(usize index) {
    for (const auto& context : g_interrupt) {
        if (context.used && index % context.period == context.slot) {
            return true;
        }
    }
    return false;
}

// Rebuilds the periodic schedule as a single chain of QHs. Writing one QH per
// endpoint into the same frame slot would silently overwrite the others.
void rebuild_periodic_schedule() {
    auto* frames = static_cast<volatile u32*>(g_controller.frame_list->virt);
    InterruptContext* active[4];
    usize count = 0;
    for (auto& context : g_interrupt) {
        if (context.used) active[count++] = &context;
    }
    if (count == 0) {
        for (usize i = 0; i < FRAME_ENTRIES; ++i) frames[i] = LINK_TERMINATE;
        asm volatile("mfence" ::: "memory");
        return;
    }
    for (usize i = 0; i < count; ++i) {
        const u32 link = i + 1 < count
            ? (qh_phys(active[i + 1]->qh) | LINK_QH)
            : LINK_TERMINATE;
        active[i]->qh->head = link;
    }
    const u32 head = qh_phys(active[0]->qh) | LINK_QH;
    for (usize frame = 0; frame < FRAME_ENTRIES; ++frame) {
        bool scheduled = false;
        for (usize i = 0; i < count; ++i) {
            if (frame % active[i]->period == active[i]->slot) {
                scheduled = true;
                break;
            }
        }
        frames[frame] = scheduled ? head : LINK_TERMINATE;
    }
    asm volatile("mfence" ::: "memory");
}

// Decoded completion reason, for diagnostics. Never suppresses an error.
const char* td_status_name(u32 status) {
    if ((status & TD_ACTIVE) != 0) return "active";
    if ((status & TD_STALLED) != 0) return "stalled";
    if ((status & TD_BITSTUFF) != 0) return "bitstuff";
    if ((status & TD_CRC_TIMEOUT) != 0) return "crc/timeout";
    if ((status & TD_BABBLE) != 0) return "babble";
    if ((status & TD_DATABUFFER) != 0) return "buffer-error";
    if ((status & TD_NAK) != 0) return "nak";
    return "complete";
}

void dump_interrupt_diagnostics() {
    if (!g_present) {
        log::printf("[uhci] controller not present\n");
        return;
    }
    const u16 status = read16(USB_STS);
    const u16 frame = inw(static_cast<u16>(g_controller.io_base + 0x06));
    log::printf("[uhci] diag: frame=%u sts=0x%04x run=%s\n", frame, status,
                (read16(USB_CMD) & CMD_RUN) != 0 ? "yes" : "no");
    for (const auto& c : g_interrupt) {
        if (!c.used) continue;
        log::printf("[uhci]   ep=0x%02x addr=%u period=%u slot=%u "
                    "attempts=%u nak=%u done=%u err=%u "
                    "last=0x%08x (%s) len=%u\n",
                    c.ep_address, c.device_address, c.period, c.slot,
                    c.attempts, c.naks, c.completions, c.errors,
                    c.last_status, td_status_name(c.last_status), c.length);
    }
}

bool uhci_control(usb::Controller&, usb::Device& device, u8 request_type,
                  u8 request, u16 value, u16 index, void* data, u16 length) {
    const u8 addr = device.address;
    const bool low = device.speed == usb::Speed::Low;
    const u8 ep = 0;
    const bool device_to_host = (request_type & 0x80) != 0;

    // All TD buffers must be DMA-addressable. The setup packet was previously
    // on the stack and the data buffer was a raw virtual pointer.
    dma::Buffer* setup_buffer = dma::alloc(8, dma::UHCI);
    dma::Buffer* data_buffer = length == 0 ? nullptr
                                          : dma::alloc(length, dma::UHCI);
    if (setup_buffer == nullptr || (length != 0 && data_buffer == nullptr)) {
        if (setup_buffer != nullptr) dma::free(setup_buffer);
        if (data_buffer != nullptr) dma::free(data_buffer);
        return false;
    }

    auto* packet = static_cast<u8*>(setup_buffer->virt);
    packet[0] = request_type;
    packet[1] = request;
    packet[2] = static_cast<u8>(value & 0xFF);
    packet[3] = static_cast<u8>(value >> 8);
    packet[4] = static_cast<u8>(index & 0xFF);
    packet[5] = static_cast<u8>(index >> 8);
    packet[6] = static_cast<u8>(length & 0xFF);
    packet[7] = static_cast<u8>(length >> 8);
    if (!device_to_host && length != 0 && data != nullptr) {
        memcpy(data_buffer->virt, data, length);
    }

    // Descriptors 0..3 are reserved for periodic interrupt endpoints.
    g_next_qh = 4;
    g_next_td = 4;
    QH* qh = alloc_qh();
    TD* setup = alloc_td();
    if (qh == nullptr || setup == nullptr) {
        dma::free(setup_buffer);
        if (data_buffer != nullptr) dma::free(data_buffer);
        return false;
    }
    init_td(setup, nullptr, low, addr, ep, false, PID_SETUP, 8,
            setup_buffer->dma_address);

    TD* previous = setup;
    u16 remaining = length;
    u32 cursor = data_buffer == nullptr ? 0 : data_buffer->dma_address;
    bool toggle = true;
    while (remaining != 0) {
        TD* td = alloc_td();
        if (td == nullptr) {
            dma::free(setup_buffer);
            dma::free(data_buffer);
            return false;
        }
        const u16 size = remaining > device.max_packet0
            ? device.max_packet0 : remaining;
        init_td(td, previous, low, addr, ep, toggle,
                device_to_host ? PID_IN : PID_OUT, size, cursor);
        toggle = !toggle;
        cursor += size;
        remaining = static_cast<u16>(remaining - size);
        previous = td;
    }

    TD* status_td = alloc_td();
    if (status_td == nullptr) {
        dma::free(setup_buffer);
        if (data_buffer != nullptr) dma::free(data_buffer);
        return false;
    }
    init_td(status_td, previous, low, addr, ep, true,
            device_to_host ? PID_OUT : PID_IN, 0, 0);
    status_td->status |= TD_SPD;

    qh->head = LINK_TERMINATE;
    qh->element = td_phys(setup);

    const u32 qh_dma = qh_phys(qh) | LINK_QH;
    auto* frames = static_cast<volatile u32*>(g_controller.frame_list->virt);
    for (usize i = 0; i < FRAME_ENTRIES; ++i) {
        if (!periodic_slot(i)) frames[i] = qh_dma;
    }
    asm volatile("mfence" ::: "memory");

    u32 actual = 0;
    const bool ok = wait_tds(setup, actual);
    asm volatile("mfence" ::: "memory");
    for (usize i = 0; i < FRAME_ENTRIES; ++i) {
        if (!periodic_slot(i)) frames[i] = LINK_TERMINATE;
    }
    if (ok && device_to_host && length != 0 && data != nullptr) {
        memcpy(data, data_buffer->virt, length);
    }
    dma::free(setup_buffer);
    if (data_buffer != nullptr) dma::free(data_buffer);
    return ok;
}

bool uhci_get_descriptor(usb::Controller& hc, usb::Device& device,
                         u8 type, u8 index, void* data, u16 length) {
    return uhci_control(hc, device, 0x80, 0x06,
                        static_cast<u16>((type << 8) | index), 0,
                        data, length);
}

bool uhci_set_address(usb::Controller& hc, usb::Device& device, u8 address) {
    if (!uhci_control(hc, device, 0x00, 0x05, address, 0, nullptr, 0)) {
        return false;
    }
    device.address = address;
    return true;
}

bool uhci_set_configuration(usb::Controller& hc, usb::Device& device,
                            u8 config) {
    if (!uhci_control(hc, device, 0x00, 0x09, config, 0, nullptr, 0)) {
        return false;
    }
    device.configured = true;
    return true;
}

// Sets up one periodic interrupt IN. `external` is a DMA buffer owned by the
// USB core; when nullptr the legacy path allocates one itself.
bool setup_interrupt_in(usb::Device& device, usb::Endpoint& ep, void* data,
                        u16 length, dma::Buffer* external, void* owner,
                        InterruptContext** out) {
    if (length == 0 || length > 64 || data == nullptr) return false;
    if (find_context(ep.address) != nullptr) return false;

    InterruptContext* context = nullptr;
    u8 slot = 0;
    for (; slot < 4; ++slot) {
        if (!g_interrupt[slot].used) {
            context = &g_interrupt[slot];
            break;
        }
    }
    if (context == nullptr) return false;

    // QH pool begins after the TD pool. Putting the QH at `slot*sizeof(QH)`
    // would alias the TD at the same offset and qh->element would overwrite
    // td->status with the TD's own address (the TD would never be Active).
    auto* qh = reinterpret_cast<QH*>(
        static_cast<u8*>(g_controller.descriptors->virt) +
        MAX_TDS * sizeof(TD) + slot * sizeof(QH));
    auto* td = td_pool() + slot;
    memset(qh, 0, sizeof(*qh));
    memset(td, 0, sizeof(*td));

    dma::Buffer* buffer = external;
    if (buffer == nullptr) buffer = dma::alloc(length, dma::UHCI);
    if (buffer == nullptr) return false;
    memset(buffer->virt, 0, length);

    init_td(td, nullptr, device.speed == usb::Speed::Low, device.address,
            static_cast<u8>(ep.address & 0x0F), false, PID_IN,
            length, buffer->dma_address);
    td->status |= TD_IOC;
    qh->head = LINK_TERMINATE;
    qh->element = td_phys(td);

    // UHCI full/low-speed bInterval is in milliseconds (1..255); one frame
    // is 1 ms. Reject invalid zero instead of silently clamping it.
    u8 period = ep.interval;
    if (period == 0) period = 1;

    context->used = true;
    context->slot = slot;
    context->period = period;
    context->ep_address = ep.address;
    context->device_address = device.address;
    context->low_speed = device.speed == usb::Speed::Low;
    context->toggle = false;
    context->length = length;
    context->user_data = data;
    context->td = td;
    context->qh = qh;
    context->buffer = buffer;
    context->owner = owner;
    if (out != nullptr) *out = context;

    rebuild_periodic_schedule();
    log::printf("[uhci] interrupt scheduled ep=0x%02x period=%u qh=0x%x "
                "td=0x%x status=0x%08x\n",
                ep.address, period, qh_phys(qh), td_phys(td), td->status);
    return true;
}

bool uhci_submit_interrupt_in(usb::Controller&, usb::Device& device,
                              usb::Endpoint& ep, void* data, u16 length) {
    return setup_interrupt_in(device, ep, data, length, nullptr, nullptr,
                              nullptr);
}

// Removes a periodic QH from the frame list and releases its DMA buffer.
void release_interrupt(InterruptContext* context) {
    if (context == nullptr || !context->used) return;
    const bool core_owned = context->owner != nullptr;

    // Halt the queue head first: removing the frame-list entry alone does not
    // stop a TD the controller may already have fetched. Wait until the TD is
    // no longer Active before touching its DMA buffer.
    context->qh->head |= QH_HALT;
    asm volatile("mfence" ::: "memory");
    const u32 deadline_hz = timer::frequency() == 0 ? 1 : timer::frequency();
    const u64 deadline = timer::ticks() + deadline_hz / 100u + 1; // 10 ms
    while ((context->td->status & TD_ACTIVE) != 0 &&
           timer::ticks() < deadline) {
        asm volatile("pause");
    }
    if ((context->td->status & TD_ACTIVE) != 0) {
        log::printf("[uhci] cancel: TD still active after halt (ep=0x%02x)\n",
                    context->ep_address);
    }
    asm volatile("mfence" ::: "memory");

    context->used = false;
    rebuild_periodic_schedule();
    context->owner = nullptr;
    // The core frees its own DMA buffer in transfers_poll(); only release
    // buffers allocated internally for legacy callers.
    if (!core_owned && context->buffer != nullptr) {
        dma::free(context->buffer);
    }
    context->buffer = nullptr;
}

bool hcd_submit(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->device == nullptr) return false;
    usb::Device& device = *transfer->device;

    if (transfer->type == usb::TransferType::Control) {
        const bool ok = uhci_control(g_controller, device,
                                     transfer->request_type, transfer->request,
                                     transfer->value, transfer->index,
                                     transfer->user_data, transfer->length);
        transfer->actual = ok ? transfer->length : 0;
        transfer->state = ok ? usb::TransferState::Completed
                             : usb::TransferState::Stalled;
        // A synchronous control transfer leaves no hardware state behind.
        return ok;
    }

    if (transfer->type == usb::TransferType::Interrupt) {
        InterruptContext* context = nullptr;
        if (!setup_interrupt_in(device, transfer->endpoint,
                                transfer->user_data, transfer->length,
                                transfer->dma, transfer, &context)) {
            return false;
        }
        transfer->hcd = context;
        return true;
    }
    return false;
}

void hcd_poll(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->hcd == nullptr) return;
    auto* context = static_cast<InterruptContext*>(transfer->hcd);
    if (!context->used) {
        transfer->state = usb::TransferState::Error;
        transfer->error_reason = usb::ErrorReason::NoDevice;
        return;
    }
    TD* td = context->td;
    const u32 status = td->status;
    context->last_status = status;
    ++context->attempts;
    // NEVER re-arm while the controller still owns the descriptor.
    if ((status & TD_ACTIVE) != 0) return;
    asm volatile("mfence" ::: "memory"); // ensure TD writes are visible

    const u32 fatal = TD_BITSTUFF | TD_CRC_TIMEOUT | TD_BABBLE |
                      TD_DATABUFFER | TD_STALLED;
    if ((status & fatal) != 0) {
        ++context->errors;
        transfer->state = usb::TransferState::Error;
        if ((status & TD_STALLED) != 0) {
            transfer->error_reason = usb::ErrorReason::Stall;
        } else if ((status & TD_BITSTUFF) != 0) {
            transfer->error_reason = usb::ErrorReason::BitStuff;
        } else if ((status & TD_CRC_TIMEOUT) != 0) {
            transfer->error_reason = usb::ErrorReason::CRC;
        } else if ((status & TD_BABBLE) != 0) {
            transfer->error_reason = usb::ErrorReason::Babble;
        } else if ((status & TD_DATABUFFER) != 0) {
            transfer->error_reason = usb::ErrorReason::BufferError;
        }
        return;
    }
    if ((status & TD_NAK) != 0) {
        ++context->naks;
        init_td(td, nullptr, context->low_speed, context->device_address,
                static_cast<u8>(context->ep_address & 0x0F), context->toggle,
                PID_IN, context->length, context->buffer->dma_address);
        td->status |= TD_IOC;
        return;
    }

    u16 received = td_actual_length(status);
    if (received > context->length) received = context->length;
    memcpy(transfer->user_data, context->buffer->virt, received);
    transfer->actual = received;
    ++context->completions;
    ++transfer->completions;
    context->toggle = !context->toggle;
    init_td(td, nullptr, context->low_speed, context->device_address,
            static_cast<u8>(context->ep_address & 0x0F), context->toggle,
            PID_IN, context->length, context->buffer->dma_address);
    td->status |= TD_IOC;
    // A continuous endpoint stays Active; one-shot transfers complete here.
    if (!transfer->continuous) transfer->state = usb::TransferState::Completed;
}

bool hcd_cancel(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->hcd == nullptr) return false;
    release_interrupt(static_cast<InterruptContext*>(transfer->hcd));
    transfer->hcd = nullptr;
    return true;
}

bool uhci_poll_interrupt(usb::Controller&, usb::Endpoint& ep, void* data,
                         u16* length_out) {
    InterruptContext* context = find_context(ep.address);
    if (context == nullptr) return false;
    TD* td = context->td;
    const u32 status = td->status;
    context->last_status = status;
    ++context->attempts;

    if ((status & TD_ACTIVE) != 0) return false; // still scheduled / running

    const u32 fatal = TD_BITSTUFF | TD_CRC_TIMEOUT | TD_BABBLE |
                      TD_DATABUFFER | TD_STALLED;
    if ((status & fatal) != 0) {
        ++context->errors;
        log::printf("[uhci] interrupt ep=0x%02x error: %s (0x%08x)\n",
                    ep.address, td_status_name(status), status);
        // Re-arm with the same toggle: a failed transfer never consumed one.
        init_td(td, nullptr, context->low_speed, context->device_address,
                static_cast<u8>(context->ep_address & 0x0F), context->toggle,
                PID_IN, context->length, context->buffer->dma_address);
        td->status |= TD_IOC;
        return false;
    }

    if ((status & TD_NAK) != 0) {
        ++context->naks;
        // NAK means "no data yet". This is normal for an idle keyboard and is
        // NOT an error. The data toggle must stay unchanged. Re-arm the same
        // TD with a fresh error counter so the next frame tries again.
        init_td(td, nullptr, context->low_speed, context->device_address,
                static_cast<u8>(context->ep_address & 0x0F), context->toggle,
                PID_IN, context->length, context->buffer->dma_address);
        td->status |= TD_IOC;
        return false;
    }

    u16 received = td_actual_length(status);
    if (received > context->length) received = context->length;
    memcpy(data, context->buffer->virt, received);
    if (length_out != nullptr) *length_out = received;
    ++context->completions;

    // A successful IN toggles the data bit for the next packet.
    context->toggle = !context->toggle;
    init_td(td, nullptr, context->low_speed, context->device_address,
            static_cast<u8>(context->ep_address & 0x0F), context->toggle,
            PID_IN, context->length, context->buffer->dma_address);
    td->status |= TD_IOC;
    return true;
}

bool initialize(device::Device& dev) {
    const u32 bar = pci::read_config(dev.bus_num, dev.slot, dev.func, 0x20);
    if ((bar & 1u) == 0) {
        log::printf("[uhci] %s: BAR4 is not an I/O BAR\n", dev.name);
        return false;
    }
    const u16 io_base = static_cast<u16>(bar & 0xFFFCu);
    if (io_base == 0 || (bar & 0xFFFFu) == 0xFFFFu ||
        bar == 0xFFFFFFFFu) {
        log::printf("[uhci] %s: BAR4 has an invalid I/O address\n", dev.name);
        return false;
    }

    const u16 command = pci::config_read16(dev.bus_num, dev.slot, dev.func, 4);
    pci::config_write16(dev.bus_num, dev.slot, dev.func, 4,
                        static_cast<u16>(command | 0x0005)); // IO + bus master

    // HCRESET is self-clearing. Poll it instead of a blind delay and never
    // write CMD=0 over a reset that has already completed.
    io_write16(io_base, USB_INTR, 0);
    io_write16(io_base, USB_CMD, CMD_HCRESET);
    const u32 hz = timer::frequency();
    const u64 reset_deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * 50ull / 1000ull + 1);
    bool reset_done = false;
    while (timer::ticks() < reset_deadline) {
        if ((io_read16(io_base, USB_CMD) & CMD_HCRESET) == 0) {
            reset_done = true;
            break;
        }
        asm volatile("pause");
    }
    if (!reset_done) {
        log::printf("[uhci] %s: reset did not self-clear\n", dev.name);
        return false;
    }

    const u64 halt_deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * 50ull / 1000ull + 1);
    bool halted = false;
    while (timer::ticks() < halt_deadline) {
        if ((io_read16(io_base, USB_STS) & STS_HALTED) != 0) {
            halted = true;
            break;
        }
        asm volatile("pause");
    }
    if (!halted) {
        log::printf("[uhci] %s: reset did not halt controller\n", dev.name);
        return false;
    }
    io_write16(io_base, USB_INTR, 0);

    dma::Buffer* frame_list = dma::alloc(FRAME_ENTRIES * 4, dma::UHCI);
    dma::Buffer* descriptors = dma::alloc(
        MAX_TDS * sizeof(TD) + MAX_QHS * sizeof(QH), dma::UHCI);
    if (frame_list == nullptr || descriptors == nullptr) {
        if (frame_list != nullptr) dma::free(frame_list);
        if (descriptors != nullptr) dma::free(descriptors);
        log::printf("[uhci] DMA allocation failed\n");
        return false;
    }
    auto* frames = static_cast<volatile u32*>(frame_list->virt);
    for (usize i = 0; i < FRAME_ENTRIES; ++i) frames[i] = LINK_TERMINATE;
    outl(static_cast<u16>(io_base + FRAME_BASE),
         static_cast<u32>(frame_list->dma_address));
    io_write16(io_base, USB_CMD, CMD_RUN);

    // Only publish the controller after the hardware is fully initialized.
    g_controller.type = usb::Controller::Type::UHCI;
    g_controller.io_base = io_base;
    g_controller.frame_list = frame_list;
    g_controller.descriptors = descriptors;
    g_controller.running = true;
    g_controller.num_ports = 2;

    static const usb::HcdOps hcd_ops = {&hcd_submit, &hcd_poll, &hcd_cancel};
    usb::register_hcd(&hcd_ops);

    g_controller.control = &uhci_control;
    g_controller.get_descriptor = &uhci_get_descriptor;
    g_controller.set_address = &uhci_set_address;
    g_controller.set_configuration = &uhci_set_configuration;
    g_controller.submit_interrupt_in = &uhci_submit_interrupt_in;
    g_controller.poll_interrupt = &uhci_poll_interrupt;
    g_present = true;
    log::printf("[uhci] %s ready at 0x%x (frame list 0x%x)\n",
                dev.name, g_controller.io_base, frame_phys());
    return true;
}

bool uhci_probe(device::Device& dev) {
    // Require the full UHCI identity from config space. The SMBus function on
    // ICH9 is class 0x0C05 and must never reach initialize().
    const u32 class_reg = pci::read_config(dev.bus_num, dev.slot, dev.func, 8);
    const u8 base_class = static_cast<u8>(class_reg >> 24);
    const u8 subclass = static_cast<u8>(class_reg >> 16);
    const u8 prog_if = static_cast<u8>(class_reg >> 8);
    if (base_class != 0x0C || subclass != 0x03 || prog_if != 0x00) {
        return false;
    }
    return initialize(dev);
}

} // namespace

namespace usb {
namespace uhci {

void register_driver() {
    // USB is PCI base class 0x0c, which this kernel classifies as "Other".
    // The prog-if 0x00 check in uhci_probe() narrows it to UHCI.
    static drivers::Driver driver = {"uhci", device::DeviceClass::Other,
                                     device::ANY_ID, device::ANY_ID,
                                     &uhci_probe};
    drivers::register_driver(driver);
}

const Controller* controller() { return g_present ? &g_controller : nullptr; }
usize port_count() { return g_present ? g_controller.num_ports : 0; }

bool port_connected(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    return (read16(static_cast<u16>(PORT1 + port * 2)) & PORT_CONNECTED) != 0;
}

bool port_enabled(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    return (read16(static_cast<u16>(PORT1 + port * 2)) & PORT_ENABLED) != 0;
}

void dump_diagnostics() { dump_interrupt_diagnostics(); }

bool reset_port(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    const u16 reg = static_cast<u16>(PORT1 + port * 2);
    port_set(reg, PORT_RESET);
    delay_ms(50);
    port_clear(reg, PORT_RESET);
    for (u8 i = 0; i < 20; ++i) {
        delay_ms(10);
        const u16 status = read16(reg);
        if ((status & PORT_CONNECTED) == 0) return false;
        if ((status & PORT_ENABLED) != 0) return true;
        port_set(reg, PORT_ENABLED);
    }
    return false;
}

} // namespace uhci
} // namespace usb
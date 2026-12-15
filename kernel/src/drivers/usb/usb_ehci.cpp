/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb_ehci.h"

#include "arch/arch.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "device/driver.h"
#include "device/pci.h"
#include "drivers/usb.h"
#include "drivers/usb_transfer.h"
#include "mm/dma.h"

namespace usb {
namespace ehci {
namespace {

// Capability registers (relative to the MMIO BAR).
constexpr u32 CAP_CAPLENGTH = 0x00;
constexpr u32 CAP_HCIVERSION = 0x02;
constexpr u32 CAP_HCSPARAMS = 0x04;
constexpr u32 CAP_HCCPARAMS = 0x08;

// Operational registers (relative to CAPLENGTH).
constexpr u32 OP_USBCMD = 0x00;
constexpr u32 OP_USBSTS = 0x04;
constexpr u32 OP_USBINTR = 0x08;
constexpr u32 OP_FRINDEX = 0x0C;
constexpr u32 OP_CTRLDSSEGMENT = 0x10;
constexpr u32 OP_PERIODICLISTBASE = 0x14;
constexpr u32 OP_ASYNCLISTADDR = 0x18;
constexpr u32 OP_CONFIGFLAG = 0x40;
constexpr u32 OP_PORTSC = 0x44;

constexpr u32 CMD_RS = 1u << 0;
constexpr u32 CMD_HCRESET = 1u << 1;
constexpr u32 CMD_PSE = 1u << 4;
constexpr u32 CMD_ASE = 1u << 5;
constexpr u32 CMD_IAAD = 1u << 6;
constexpr u32 STS_USBINT = 1u << 0;
constexpr u32 STS_USBERRINT = 1u << 1;
constexpr u32 STS_PCD = 1u << 2;
constexpr u32 STS_FLR = 1u << 3;
constexpr u32 STS_HSE = 1u << 4;
constexpr u32 STS_AA = 1u << 5;
constexpr u32 STS_HALTED = 1u << 12;
constexpr u32 STS_CLEAR = STS_USBINT | STS_USBERRINT | STS_PCD | STS_FLR |
                           STS_HSE | STS_AA;

constexpr u32 PORT_CCS = 1u << 0;
constexpr u32 PORT_CSC = 1u << 1;
constexpr u32 PORT_PED = 1u << 2;
constexpr u32 PORT_PEDC = 1u << 3;
constexpr u32 PORT_OCA = 1u << 4;
constexpr u32 PORT_OCC = 1u << 5;
constexpr u32 PORT_FPR = 1u << 6;
constexpr u32 PORT_PR = 1u << 8;
constexpr u32 PORT_PP = 1u << 12;
constexpr u32 PORT_SPEED_SHIFT = 26;
constexpr u32 PORT_SPEED_MASK = 3u << PORT_SPEED_SHIFT;
// RW1C change bits. FPR is read/write (force resume) and must never be set
// here, or clearing port changes would start a resume instead.
constexpr u32 PORT_CHANGE = PORT_CSC | PORT_PEDC | PORT_OCC;

constexpr u32 LEGACY_BIOS_OWNED = 1u << 16;
constexpr u32 LEGACY_OS_OWNED = 1u << 24;
constexpr u32 HCSPARAMS_N_PORTS_MASK = 0x0Fu;
constexpr u32 HCSPARAMS_PPC = 1u << 4;
constexpr u32 HCCPARAMS_64BIT = 1u << 0;

// Queue element transfer descriptor, EHCI 3.5. All addresses are physical and
// 32-byte aligned; the controller writes status back in place.
struct Qtd {
    u32 next = 1;       // bit0 terminate
    u32 alt = 1;
    u32 token = 0;
    u32 buffer[5] = {};
};
static_assert(sizeof(Qtd) == 32);

// Queue head, EHCI 3.6. `overlay` is the active qTD the controller executes.
struct Qh {
    u32 horizontal = 1; // bit0 terminate, bits 2:1 type
    u32 characteristics = 0;
    u32 capabilities = 0;
    u32 current = 0;
    Qtd overlay;
};
static_assert(sizeof(Qh) == 48);

constexpr u32 LINK_QH = 0x02; // type 01 in bits 2:1
constexpr u32 TOKEN_ACTIVE = 1u << 7;
constexpr u32 TOKEN_HALTED = 1u << 6;
constexpr u32 TOKEN_DBE = 1u << 5;
constexpr u32 TOKEN_BABBLE = 1u << 4;
constexpr u32 TOKEN_XACTERR = 1u << 3;
constexpr u32 TOKEN_MISSED = 1u << 2;
constexpr u32 TOKEN_ERRORS = TOKEN_HALTED | TOKEN_DBE | TOKEN_BABBLE |
                             TOKEN_XACTERR | TOKEN_MISSED;
constexpr u32 PID_OUT = 0;
constexpr u32 PID_IN = 1;
constexpr u32 PID_SETUP = 2;

Controller g_controller;
bool g_present = false;
usb::Controller g_usb;
dma::Buffer* g_async = nullptr;
bool g_async_ready = false;

// Periodic schedule: a 1024-entry frame list that always points at one anchor
// QH. Interrupt QHs are spliced after the anchor, so every frame walks the same
// chain (polling faster than the endpoint's bInterval, which USB allows).
constexpr u32 FRAME_LIST_ENTRIES = 1024;
constexpr u32 FRAME_LIST_SIZE = FRAME_LIST_ENTRIES * 4;
constexpr u32 INTR_QTD_OFFSET = 0x40;
dma::Buffer* g_periodic = nullptr;
dma::Buffer* g_anchor = nullptr;
Qh* g_anchor_qh = nullptr;
bool g_periodic_ready = false;

u32 qh_link(u32 phys) { return phys | LINK_QH; }

void qtd_init(Qtd& qtd, u32 next, u32 pid, u16 total, u64 buffer,
              bool toggle, bool ioc) {
    qtd.next = next;
    qtd.alt = 1;
    qtd.token = (pid << 8) | (3u << 10) | (ioc ? (1u << 15) : 0) |
                (static_cast<u32>(total) << 16) |
                (toggle ? (1u << 31) : 0) | TOKEN_ACTIVE;
    qtd.buffer[0] = static_cast<u32>(buffer);
    for (usize i = 1; i < 5; ++i) qtd.buffer[i] = 0;
}

void mfence() { asm volatile("mfence" ::: "memory"); }

u32 mmio_read(u32 offset) {
    if (g_controller.mmio == nullptr ||
        offset + 4 > g_controller.mmio_size) {
        return 0xFFFFFFFFu;
    }
    const auto* address = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(g_controller.mmio) + offset);
    return *address;
}

void mmio_write(u32 offset, u32 value) {
    if (g_controller.mmio == nullptr ||
        offset + 4 > g_controller.mmio_size) {
        return;
    }
    auto* address = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(g_controller.mmio) + offset);
    *address = value;
}

u32 op_read(u32 offset) {
    return mmio_read(static_cast<u32>(g_controller.caplength) + offset);
}

void op_write(u32 offset, u32 value) {
    mmio_write(static_cast<u32>(g_controller.caplength) + offset, value);
}

void delay_ms(u32 ms) {
    const u32 hz = timer::frequency();
    if (hz == 0) return;
    const u64 target = timer::ticks() + static_cast<u64>(hz) * ms / 1000ull + 1;
    while (timer::ticks() < target) asm volatile("pause");
}

void copy_name(const char* source) {
    usize i = 0;
    for (; source[i] != '\0' && i + 1 < sizeof(g_controller.name); ++i) {
        g_controller.name[i] = source[i];
    }
    g_controller.name[i] = '\0';
}

u32 portsc(u8 port) {
    return op_read(OP_PORTSC + static_cast<u32>(port) * 4u);
}

void write_portsc(u8 port, u32 value) {
    op_write(OP_PORTSC + static_cast<u32>(port) * 4u, value);
}

void clear_port_changes(u8 port) {
    u32 value = portsc(port);
    value &= ~PORT_CHANGE;
    value |= PORT_CHANGE; // write one to clear
    write_portsc(port, value);
}

bool wait_clear(u32 offset, u32 mask, u32 timeout_ms) {
    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * timeout_ms / 1000ull + 1);
    while (timer::ticks() < deadline) {
        if ((op_read(offset) & mask) == 0) return true;
        asm volatile("pause");
    }
    return false;
}

bool wait_set(u32 offset, u32 mask, u32 timeout_ms) {
    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * timeout_ms / 1000ull + 1);
    while (timer::ticks() < deadline) {
        if ((op_read(offset) & mask) != 0) return true;
        asm volatile("pause");
    }
    return false;
}

Qh* async_head() {
    return g_async == nullptr ? nullptr : static_cast<Qh*>(g_async->virt);
}

// The async list is one persistent head QH linked to itself when idle. A
// transfer temporarily splices its own QH after the head.
bool async_init() {
    g_async = dma::alloc(4096, dma::EHCI);
    if (g_async == nullptr) return false;
    auto* head = async_head();
    memset(head, 0, sizeof(Qh));
    head->horizontal = qh_link(static_cast<u32>(g_async->dma_address));
    // Speed field is irrelevant for the head; H marks head of reclamation.
    head->characteristics = (2u << 12) | (1u << 15);
    head->capabilities = 0;
    head->current = 0;
    head->overlay.next = 1;
    head->overlay.alt = 1;
    head->overlay.token = 0;
    mfence();
    op_write(OP_ASYNCLISTADDR,
             static_cast<u32>(g_async->dma_address));
    g_async_ready = true;
    return true;
}

// Doorbell used after changing the async list. The controller clears AA once
// it has walked the new list, so waiting keeps descriptors from being freed
// while the controller may still fetch them.
void async_advance(u32 timeout_ms) {
    op_write(OP_USBSTS, STS_AA);
    u32 command = op_read(OP_USBCMD);
    op_write(OP_USBCMD, command | CMD_IAAD);
    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * timeout_ms / 1000ull + 1);
    while (timer::ticks() < deadline) {
        if ((op_read(OP_USBSTS) & STS_AA) != 0) break;
        asm volatile("pause");
    }
    op_write(OP_USBSTS, STS_AA);
}

void async_insert(Qh* transfer, u32 transfer_phys) {
    auto* head = async_head();
    transfer->horizontal = qh_link(static_cast<u32>(g_async->dma_address));
    mfence();
    head->horizontal = qh_link(transfer_phys);
    mfence();
    u32 command = op_read(OP_USBCMD);
    op_write(OP_USBCMD, command | CMD_IAAD);
}

void async_remove(Qh* transfer) {
    (void)transfer;
    auto* head = async_head();
    head->horizontal = qh_link(static_cast<u32>(g_async->dma_address));
    mfence();
    async_advance(20);
}

// ---------------------------------------------------------------------------
// Periodic schedule (interrupt IN endpoints)
// ---------------------------------------------------------------------------

// Frame list entries are 4 KiB aligned and point at the anchor QH. The low
// link bits carry the pointer type: 01b selects a queue head.
bool periodic_init() {
    g_periodic = dma::alloc(FRAME_LIST_SIZE, dma::EHCI);
    g_anchor = dma::alloc(4096, dma::EHCI);
    if (g_periodic == nullptr || g_anchor == nullptr) return false;
    if ((g_periodic->dma_address & (FRAME_LIST_SIZE - 1)) != 0) {
        log::printf("[ehci] periodic list is not 4 KiB aligned\n");
        return false;
    }

    g_anchor_qh = static_cast<Qh*>(g_anchor->virt);
    memset(g_anchor_qh, 0, sizeof(Qh));
    g_anchor_qh->horizontal = 1; // terminate: no interrupt endpoints yet
    g_anchor_qh->characteristics = (2u << 12); // high speed, no H bit
    g_anchor_qh->capabilities = 0;
    g_anchor_qh->current = 0;
    g_anchor_qh->overlay.next = 1;
    g_anchor_qh->overlay.alt = 1;
    g_anchor_qh->overlay.token = 0;

    const u32 anchor_link =
        qh_link(static_cast<u32>(g_anchor->dma_address));
    auto* frames = static_cast<u32*>(g_periodic->virt);
    for (u32 i = 0; i < FRAME_LIST_ENTRIES; ++i) frames[i] = anchor_link;

    mfence();
    op_write(OP_PERIODICLISTBASE,
             static_cast<u32>(g_periodic->dma_address));
    g_periodic_ready = true;
    return true;
}

void periodic_insert(Qh* qh, u32 qh_phys) {
    qh->horizontal = g_anchor_qh->horizontal;
    mfence();
    g_anchor_qh->horizontal = qh_link(qh_phys);
    mfence();
}

// Walks the chain and unlinks a QH. Pointers are 32-byte aligned, so the low
// five bits are type/terminate flags and are masked away.
bool periodic_unlink(u32 qh_phys) {
    if (!g_periodic_ready || g_anchor_qh == nullptr) return false;
    Qh* prev = g_anchor_qh;
    u32 link = prev->horizontal;
    for (u32 guard = 0; guard < MAX_TRANSFERS + 4; ++guard) {
        if ((link & 1u) != 0) return false;
        const u32 current = link & ~0x1Fu;
        Qh* current_qh = reinterpret_cast<Qh*>(static_cast<usize>(current));
        if (current == qh_phys) {
            prev->horizontal = current_qh->horizontal;
            mfence();
            return true;
        }
        prev = current_qh;
        link = current_qh->horizontal;
    }
    return false;
}

// Poll a completed control chain. The status-stage qTD is the last one the
// controller executes, so its Active bit clearing (or any qTD halting) marks
// the end; the qTDs are written back in place by the controller.
bool wait_control(const volatile Qtd* setup, const volatile Qtd* data,
                  const volatile Qtd* status, u32 timeout_ms) {
    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * timeout_ms / 1000ull + 1);
    while (timer::ticks() < deadline) {
        if ((op_read(OP_USBSTS) & STS_HALTED) != 0) return false;
        if ((setup->token & TOKEN_HALTED) != 0 ||
            (data->token & TOKEN_HALTED) != 0 ||
            (status->token & TOKEN_HALTED) != 0) {
            return true; // finished, but with an error in one of the stages
        }
        if ((status->token & TOKEN_ACTIVE) == 0) return true;
        asm volatile("pause");
    }
    return false;
}

// Single synchronous control transfer. Only high/full-speed devices attached
// directly to a root port are supported so far; low-speed and hub-routed
// devices need split transactions (stage 3).
bool control_transfer(usb::Device& device, u8 request_type, u8 request,
                      u16 value, u16 index, void* data, u16 length) {
    if (!g_async_ready || !g_controller.initialized) return false;
    if (device.speed == usb::Speed::Low) {
        log::printf("[ehci] low-speed control transfers need split "
                    "transactions\n");
        return false;
    }
    if (length > 4096) return false;

    const bool device_to_host = (request_type & 0x80) != 0;
    dma::Buffer* setup = dma::alloc(8, dma::EHCI);
    dma::Buffer* payload = length == 0 ? nullptr : dma::alloc(length, dma::EHCI);
    dma::Buffer* descriptors = dma::alloc(4096, dma::EHCI);
    if (setup == nullptr || (length != 0 && payload == nullptr) ||
        descriptors == nullptr) {
        if (setup != nullptr) dma::free(setup);
        if (payload != nullptr) dma::free(payload);
        if (descriptors != nullptr) dma::free(descriptors);
        return false;
    }

    auto* packet = static_cast<u8*>(setup->virt);
    packet[0] = request_type;
    packet[1] = request;
    packet[2] = static_cast<u8>(value & 0xFF);
    packet[3] = static_cast<u8>(value >> 8);
    packet[4] = static_cast<u8>(index & 0xFF);
    packet[5] = static_cast<u8>(index >> 8);
    packet[6] = static_cast<u8>(length & 0xFF);
    packet[7] = static_cast<u8>(length >> 8);
    if (!device_to_host && length != 0 && data != nullptr) {
        memcpy(payload->virt, data, length);
    }
    memset(descriptors->virt, 0, 4096);

    auto* base = static_cast<u8*>(descriptors->virt);
    auto* qh = reinterpret_cast<Qh*>(base);
    auto* setup_qtd = reinterpret_cast<Qtd*>(base + 0x40);
    auto* data_qtd = reinterpret_cast<Qtd*>(base + 0x60);
    auto* status_qtd = reinterpret_cast<Qtd*>(base + 0x80);
    const u32 qh_phys = static_cast<u32>(descriptors->dma_address);
    const u32 setup_phys = qh_phys + 0x40;
    const u32 data_phys = qh_phys + 0x60;
    const u32 status_phys = qh_phys + 0x80;

    u8 speed_bits = 2; // high speed
    if (device.speed == usb::Speed::Full) speed_bits = 0;
    u16 max_packet = device.max_packet0 == 0 ? 8 : device.max_packet0;
    if (max_packet > 64) max_packet = 64;

    qh->horizontal = 1;
    qh->characteristics = (device.address & 0x7Fu) |
                          (0u << 8) | // endpoint 0
                          (static_cast<u32>(speed_bits) << 12) |
                          (1u << 14) | // data toggle from qTD
                          (static_cast<u32>(max_packet) << 16) |
                          (1u << 27) | // control endpoint
                          (3u << 28);  // NAK reload
    qh->capabilities = 0;
    qh->current = 0;
    // The overlay is the qTD the controller is executing right now. It must
    // start inactive with its next link pointing at the SETUP stage; the
    // controller (and QEMU) begins with that qTD, not with the overlay body.
    qh->overlay.next = setup_phys;
    qh->overlay.alt = 1;
    qh->overlay.token = 0;
    for (usize i = 0; i < 5; ++i) qh->overlay.buffer[i] = 0;

    // SETUP -> DATA -> STATUS, all as separate qTDs.
    qtd_init(*setup_qtd, length != 0 ? data_phys : status_phys,
             PID_SETUP, 8, setup->dma_address, false, false);
    qtd_init(*status_qtd, 1,
             device_to_host ? PID_OUT : PID_IN, 0, 0, true, true);
    if (length != 0) {
        qtd_init(*data_qtd, status_phys,
                 device_to_host ? PID_IN : PID_OUT, length,
                 payload->dma_address, true, false);
    }

    mfence();
    async_insert(qh, qh_phys);
    const bool completed = wait_control(setup_qtd, data_qtd, status_qtd, 500);
    const u32 token = qh->overlay.token;
    const u32 setup_token = *reinterpret_cast<volatile const u32*>(
        &setup_qtd->token);
    const u32 data_token = *reinterpret_cast<volatile const u32*>(
        &data_qtd->token);
    const u32 status_token = *reinterpret_cast<volatile const u32*>(
        &status_qtd->token);
    bool ok = completed &&
              (setup_token & TOKEN_ERRORS) == 0 &&
              (data_token & TOKEN_ERRORS) == 0 &&
              (status_token & TOKEN_ERRORS) == 0 &&
              (status_token & TOKEN_ACTIVE) == 0;
    async_remove(qh);
    op_write(OP_USBSTS, STS_CLEAR);

    if (ok && device_to_host && length != 0 && data != nullptr) {
        memcpy(data, payload->virt, length);
    }
    if (!ok && completed) {
        log::printf("[ehci] control %02x/%02x failed: overlay=0x%08x "
                    "setup=0x%08x data=0x%08x status=0x%08x\n",
                    request_type, request, static_cast<unsigned>(token),
                    static_cast<unsigned>(setup_token),
                    static_cast<unsigned>(data_token),
                    static_cast<unsigned>(status_token));
    } else if (!completed) {
        log::printf("[ehci] control %02x/%02x timed out\n",
                    request_type, request);
    }

    dma::free(setup);
    if (payload != nullptr) dma::free(payload);
    dma::free(descriptors);
    return ok;
}

bool control_op(usb::Controller&, usb::Device& device, u8 request_type,
                u8 request, u16 value, u16 index, void* data, u16 length) {
    return control_transfer(device, request_type, request, value, index,
                            data, length);
}

// ---------------------------------------------------------------------------
// Interrupt IN endpoints (HID)
// ---------------------------------------------------------------------------

// One DMA page per endpoint: QH at offset 0, qTD at 0x40. Both are 32-byte
// aligned because the page itself is.
struct InterruptState {
    Qh* qh;
    Qtd* qtd;
    u32 qh_phys;
    u32 qtd_phys;
};

InterruptState interrupt_state(dma::Buffer* buffer) {
    InterruptState state;
    state.qh = static_cast<Qh*>(buffer->virt);
    state.qtd = reinterpret_cast<Qtd*>(
        static_cast<u8*>(buffer->virt) + INTR_QTD_OFFSET);
    state.qh_phys = static_cast<u32>(buffer->dma_address);
    state.qtd_phys = state.qh_phys + INTR_QTD_OFFSET;
    return state;
}

void interrupt_arm(dma::Buffer* buffer, usb::Transfer* transfer,
                   u16 max_packet, bool toggle) {
    InterruptState state = interrupt_state(buffer);
    qtd_init(*state.qtd, 1, PID_IN, transfer->length,
             transfer->dma->dma_address, toggle, true);
    mfence();
    // Leave the overlay empty and point it at the freshly armed qTD; the
    // controller starts with next_qtd when the overlay is not active. The
    // Data Toggle lives in the QH (DTC=0), so preserve it across reports.
    state.qh->current = 0;
    state.qh->overlay.next = state.qtd_phys;
    state.qh->overlay.alt = 1;
    state.qh->overlay.token = toggle ? (1u << 31) : 0;
    for (usize i = 0; i < 5; ++i) state.qh->overlay.buffer[i] = 0;
    (void)max_packet;
    mfence();
}

bool interrupt_submit(usb::Transfer* transfer) {
    if (!g_periodic_ready || transfer == nullptr ||
        transfer->device == nullptr || transfer->dma == nullptr ||
        transfer->length == 0) {
        return false;
    }
    if (!transfer->endpoint.interrupt_in) return false;
    if (transfer->device->speed == usb::Speed::Low) {
        log::printf("[ehci] low-speed interrupt endpoints need split "
                    "transactions\n");
        return false;
    }

    dma::Buffer* buffer = dma::alloc(4096, dma::EHCI);
    if (buffer == nullptr) return false;

    InterruptState state = interrupt_state(buffer);
    memset(state.qh, 0, sizeof(Qh));
    const u16 max_packet = transfer->endpoint.max_packet == 0
                               ? 8
                               : transfer->endpoint.max_packet;
    u8 speed_bits = 2; // high speed
    if (transfer->device->speed == usb::Speed::Full) speed_bits = 0;
    state.qh->horizontal = 1;
    state.qh->characteristics =
        (transfer->device->address & 0x7Fu) |
        (static_cast<u32>(transfer->endpoint.address & 0x0Fu) << 8) |
        (static_cast<u32>(speed_bits) << 12) |
        (0u << 14) | // data toggle maintained in the QH (DTC=0)
        (static_cast<u32>(max_packet) << 16) |
        (0u << 27) | // not a control endpoint
        (3u << 28);  // NAK counter reload
    // Schedule in microframe 0 of every frame. The frame list points at the
    // anchor in all 1024 entries, so this polls once per millisecond.
    state.qh->capabilities = 0x01;
    state.qh->current = 0;
    state.qh->overlay.next = state.qtd_phys;
    state.qh->overlay.alt = 1;
    state.qh->overlay.token = 0;

    interrupt_arm(buffer, transfer, max_packet, false);
    mfence();
    periodic_insert(state.qh, state.qh_phys);
    transfer->hcd = buffer;
    transfer->actual = 0;
    return true;
}

void interrupt_poll(usb::Transfer* transfer) {
    auto* buffer = static_cast<dma::Buffer*>(transfer->hcd);
    if (buffer == nullptr) return;
    InterruptState state = interrupt_state(buffer);
    const u32 token = *reinterpret_cast<volatile const u32*>(&state.qtd->token);
    const u32 overlay =
        *reinterpret_cast<volatile const u32*>(&state.qh->overlay.token);
    if ((token & TOKEN_ACTIVE) != 0) return; // no report yet

    if (((token | overlay) & TOKEN_ERRORS) != 0) {
        transfer->error_reason = ((token | overlay) & TOKEN_HALTED) != 0
                                     ? usb::ErrorReason::Stall
                                     : usb::ErrorReason::Invalid;
        transfer->state = usb::TransferState::Error;
        return;
    }

    const u16 residual = static_cast<u16>((token >> 16) & 0x7FFFu);
    const u16 actual = residual >= transfer->length
                           ? 0
                           : static_cast<u16>(transfer->length - residual);
    // With DTC=0 the controller updates the QH Data Toggle on every successful
    // transaction; reuse it instead of flipping it in software.
    const bool toggle = (overlay & (1u << 31)) != 0;
    if (actual != 0) {
        if (transfer->user_data != nullptr) {
            memcpy(transfer->user_data, transfer->dma->virt, actual);
        }
        transfer->actual = actual;
        ++transfer->completions;
    }

    if (transfer->continuous && transfer->state == usb::TransferState::Active) {
        interrupt_arm(buffer, transfer, transfer->endpoint.max_packet, toggle);
    } else {
        transfer->state = usb::TransferState::Completed;
    }
}

bool interrupt_cancel(usb::Transfer* transfer) {
    auto* buffer = static_cast<dma::Buffer*>(transfer->hcd);
    if (buffer == nullptr) return false;
    InterruptState state = interrupt_state(buffer);
    periodic_unlink(state.qh_phys);
    // A frame may still be walking the old chain; let it finish before the
    // descriptors disappear from underneath the controller.
    delay_ms(2);
    transfer->hcd = nullptr;
    dma::free(buffer);
    return true;
}

bool get_descriptor_op(usb::Controller& hc, usb::Device& device, u8 type,
                       u8 index, void* data, u16 length) {
    return control_op(hc, device, 0x80, 0x06,
                      static_cast<u16>((type << 8) | index), 0, data, length);
}

bool set_address_op(usb::Controller& hc, usb::Device& device, u8 address) {
    if (!control_op(hc, device, 0x00, 0x05, address, 0, nullptr, 0)) {
        return false;
    }
    device.address = address;
    return true;
}

bool set_configuration_op(usb::Controller& hc, usb::Device& device,
                          u8 configuration) {
    if (!control_op(hc, device, 0x00, 0x09, configuration, 0, nullptr, 0)) {
        return false;
    }
    device.configured = true;
    return true;
}

// Transfer-core bridge. Control transfers complete during submit; interrupt
// IN endpoints stay Active on the periodic schedule and deliver reports until
// cancelled.
bool hcd_submit(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->device == nullptr) return false;
    if (transfer->type == usb::TransferType::Control) {
        const bool ok = control_transfer(
            *transfer->device, transfer->request_type, transfer->request,
            transfer->value, transfer->index, transfer->user_data,
            transfer->length);
        transfer->actual = ok ? transfer->length : 0;
        transfer->state =
            ok ? usb::TransferState::Completed : usb::TransferState::Error;
        if (!ok) transfer->error_reason = usb::ErrorReason::Invalid;
        return true;
    }
    if (transfer->type == usb::TransferType::Interrupt) {
        return interrupt_submit(transfer);
    }
    return false;
}

void hcd_poll(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->type != usb::TransferType::Interrupt) {
        return;
    }
    interrupt_poll(transfer);
}

bool hcd_cancel(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->type != usb::TransferType::Interrupt) {
        return false;
    }
    return interrupt_cancel(transfer);
}

// Walk the EHCI extended capability list and take ownership from firmware.
// Disables the legacy SMI sources afterwards; both steps are bounded.
bool legacy_handoff() {
    const u32 eecp = (g_controller.hccparams >> 8) & 0xFFu;
    if (eecp == 0) return true;

    u32 offset = eecp;
    for (u32 guard = 0; guard < 64 && offset != 0; ++guard) {
        if (offset + 4 > g_controller.mmio_size) {
            log::printf("[ehci] extended capability 0x%x is out of range\n",
                        static_cast<unsigned>(offset));
            return false;
        }
        const u32 header = mmio_read(offset);
        const u8 id = static_cast<u8>(header & 0xFFu);
        const u8 next = static_cast<u8>((header >> 8) & 0xFFu);
        if (id == 1) { // USBLEGSUP
            g_controller.legacy_supported = true;
            const u32 legsup = mmio_read(offset);
            g_controller.bios_owned = (legsup & LEGACY_BIOS_OWNED) != 0;
            mmio_write(offset, legsup | LEGACY_OS_OWNED);

            const u32 hz = timer::frequency();
            const u64 deadline = timer::ticks() +
                (hz == 0 ? 1 : static_cast<u64>(hz) * 1000ull / 1000ull + 1);
            bool released = true;
            while (timer::ticks() < deadline) {
                if ((mmio_read(offset) & LEGACY_BIOS_OWNED) == 0) break;
                asm volatile("pause");
            }
            if ((mmio_read(offset) & LEGACY_BIOS_OWNED) != 0) {
                released = false;
                log::printf("[ehci] BIOS did not release USB ownership\n");
            }
            // Zero disables all SMI enables and clears the write-1-to-clear
            // status bits without touching unrelated registers.
            mmio_write(offset + 4, 0);
            return released;
        }
        offset = next;
    }
    return true;
}

bool reset_controller() {
    // Stop the controller first so HCRESET is accepted from a known state.
    u32 command = op_read(OP_USBCMD);
    if ((command & CMD_RS) != 0) {
        op_write(OP_USBCMD, command & ~CMD_RS);
        wait_set(OP_USBSTS, STS_HALTED, 20);
    }

    op_write(OP_USBCMD, CMD_HCRESET);
    if (!wait_clear(OP_USBCMD, CMD_HCRESET, 100)) {
        log::printf("[ehci] %s: reset did not self-clear\n",
                    g_controller.name);
        return false;
    }
    if (!wait_set(OP_USBSTS, STS_HALTED, 100)) {
        log::printf("[ehci] %s: reset did not halt controller\n",
                    g_controller.name);
        return false;
    }
    return true;
}

bool power_ports() {
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        clear_port_changes(port);
        if (g_controller.port_power_control) {
            u32 value = portsc(port);
            value |= PORT_PP;
            value &= ~PORT_CHANGE;
            write_portsc(port, value);
        }
    }
    if (g_controller.port_power_control) delay_ms(20);
    return true;
}

} // namespace

bool probe(device::Device& dev) {
    if (g_present) return false;

    const u32 class_reg =
        pci::read_config(dev.bus_num, dev.slot, dev.func, 0x08);
    const u8 base_class = static_cast<u8>(class_reg >> 24);
    const u8 sub_class = static_cast<u8>((class_reg >> 16) & 0xFFu);
    const u8 prog_if = static_cast<u8>((class_reg >> 8) & 0xFFu);
    if (base_class != 0x0C || sub_class != 0x03 || prog_if != PCI_PROGIF) {
        return false;
    }

    u64 bar_phys = 0;
    u64 bar_size = 0;
    if (!pci::bar_get(dev.bus_num, dev.slot, dev.func, 0, bar_phys, bar_size)) {
        log::printf("[ehci] %s: BAR0 is not usable MMIO\n", dev.name);
        return false;
    }
    if (bar_size < 0x40 || bar_size > 64ull * 1024ull * 1024ull ||
        bar_phys + bar_size - 1u < bar_phys) {
        log::printf("[ehci] %s: implausible BAR0 (0x%llx, size 0x%llx)\n",
                    dev.name,
                    static_cast<unsigned long long>(bar_phys),
                    static_cast<unsigned long long>(bar_size));
        return false;
    }

    const u16 command = pci::config_read16(dev.bus_num, dev.slot, dev.func, 4);
    pci::config_write16(dev.bus_num, dev.slot, dev.func, 4,
                        static_cast<u16>(command | 0x0006)); // memory + BM

    paging::map_device(bar_phys, static_cast<usize>(bar_size));
    if (!paging::is_mapped(bar_phys) || !paging::is_mapped(bar_phys + bar_size - 1u)) {
        log::printf("[ehci] %s: cannot map MMIO at 0x%llx\n",
                    dev.name, static_cast<unsigned long long>(bar_phys));
        return false;
    }

    g_controller = Controller{};
    copy_name(dev.name);
    g_controller.bus = dev.bus_num;
    g_controller.slot = dev.slot;
    g_controller.func = dev.func;
    g_controller.mmio_phys = bar_phys;
    g_controller.mmio_size = static_cast<usize>(bar_size);
    g_controller.mmio = reinterpret_cast<void*>(bar_phys);

    g_controller.caplength = static_cast<u8>(mmio_read(CAP_CAPLENGTH) & 0xFFu);
    g_controller.hciversion =
        static_cast<u16>(mmio_read(CAP_HCIVERSION) & 0xFFFFu);
    if (g_controller.caplength < 0x20 ||
        g_controller.caplength >= g_controller.mmio_size) {
        log::printf("[ehci] %s: invalid CAPLENGTH %u\n", dev.name,
                    static_cast<unsigned>(g_controller.caplength));
        return false;
    }

    g_controller.hcsparams = mmio_read(CAP_HCSPARAMS);
    g_controller.hccparams = mmio_read(CAP_HCCPARAMS);
    g_controller.num_ports = static_cast<u8>(
        g_controller.hcsparams & HCSPARAMS_N_PORTS_MASK);
    g_controller.port_power_control =
        (g_controller.hcsparams & HCSPARAMS_PPC) != 0;
    g_controller.has_64bit =
        (g_controller.hccparams & HCCPARAMS_64BIT) != 0;

    if (g_controller.num_ports == 0 ||
        g_controller.num_ports > MAX_PORTS) {
        log::printf("[ehci] %s: unsupported port count %u\n", dev.name,
                    static_cast<unsigned>(g_controller.num_ports));
        return false;
    }

    // The capability registers are valid; from here on legacy handoff and
    // reset change hardware state.
    if (!legacy_handoff()) {
        // Keep going: ownership may be shared, but the controller is still
        // usable. The warning above is important for real hardware.
    }
    if (!reset_controller()) return false;

    // After reset: route all ports to this controller and use a 32-bit DMA
    // address space. Transfers are not scheduled yet.
    op_write(OP_CTRLDSSEGMENT, 0);
    op_write(OP_USBINTR, 0);
    op_write(OP_CONFIGFLAG, 1);
    power_ports();
    op_write(OP_USBSTS, STS_CLEAR);

    if (!async_init()) {
        log::printf("[ehci] %s: cannot allocate async schedule\n", dev.name);
        return false;
    }
    if (!periodic_init()) {
        log::printf("[ehci] %s: cannot allocate periodic schedule\n",
                    dev.name);
        return false;
    }
    op_write(OP_USBCMD, CMD_RS | CMD_ASE | CMD_PSE);
    if (!wait_clear(OP_USBSTS, STS_HALTED, 100)) {
        log::printf("[ehci] %s: controller did not start\n", dev.name);
        return false;
    }

    g_usb = usb::Controller{};
    g_usb.type = usb::Controller::Type::EHCI;
    g_usb.mmio_phys = g_controller.mmio_phys;
    g_usb.mmio = g_controller.mmio;
    g_usb.num_ports = g_controller.num_ports;
    g_usb.running = true;
    g_usb.control = &control_op;
    g_usb.get_descriptor = &get_descriptor_op;
    g_usb.set_address = &set_address_op;
    g_usb.set_configuration = &set_configuration_op;
    static const usb::HcdOps hcd_ops = {&hcd_submit, &hcd_poll, &hcd_cancel};
    usb::register_hcd(&hcd_ops);

    g_controller.initialized = true;
    g_present = true;
    log::printf("[ehci] %s ready at 0x%llx ports=%u ver=%04x ppc=%s "
                "64bit=%s legacy=%s\n",
                g_controller.name,
                static_cast<unsigned long long>(g_controller.mmio_phys),
                static_cast<unsigned>(g_controller.num_ports),
                static_cast<unsigned>(g_controller.hciversion),
                g_controller.port_power_control ? "yes" : "no",
                g_controller.has_64bit ? "yes" : "no",
                g_controller.legacy_supported ? "yes" : "no");
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        const u32 status = portsc(port);
        if ((status & PORT_CCS) != 0) {
            log::printf("[ehci] port %u: connected=%s enabled=%s speed=%s\n",
                        static_cast<unsigned>(port),
                        "yes",
                        (status & PORT_PED) != 0 ? "yes" : "no",
                        speed_name(port_speed(port)));
        }
    }
    return true;
}

void register_driver() {
    static drivers::Driver driver = {"ehci", device::DeviceClass::Other,
                                     device::ANY_ID, device::ANY_ID,
                                     &probe};
    drivers::register_driver(driver);
}

const Controller* controller() { return g_present ? &g_controller : nullptr; }
const usb::Controller* usb_controller() {
    return g_present ? &g_usb : nullptr;
}
u8 port_count() { return g_present ? g_controller.num_ports : 0; }

bool port_connected(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    return (portsc(port) & PORT_CCS) != 0;
}

bool port_enabled(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    return (portsc(port) & PORT_PED) != 0;
}

PortSpeed port_speed(u8 port) {
    if (!g_present || port >= g_controller.num_ports) {
        return PortSpeed::Unknown;
    }
    const u32 status = portsc(port);
    // An EHCI root port only ever enables high-speed devices: full/low-speed
    // devices are handed to the companion controller, which leaves PED clear
    // here. QEMU's ICH9 EHCI never fills PSPD, so an enabled port with
    // PSPD=00 is still a high-speed link; trust PED over the speed field.
    if ((status & PORT_PED) != 0) return PortSpeed::High;
    switch ((status & PORT_SPEED_MASK) >> PORT_SPEED_SHIFT) {
    case 0: return PortSpeed::Full;
    case 1: return PortSpeed::Low;
    case 2: return PortSpeed::High;
    default: return PortSpeed::Unknown;
    }
}

const char* speed_name(PortSpeed speed) {
    switch (speed) {
    case PortSpeed::Full: return "full";
    case PortSpeed::Low: return "low";
    case PortSpeed::High: return "high";
    default: return "unknown";
    }
}

bool reset_port(u8 port) {
    if (!g_present || port >= g_controller.num_ports) return false;
    u32 status = portsc(port);
    if ((status & PORT_CCS) == 0) return false;

    clear_port_changes(port);
    // Always drive a port reset. An already enabled port must also return its
    // device to the Default state: enumeration below always speaks to address
    // 0 first, so skipping the reset would talk to the old address instead.
    u32 value = portsc(port);
    value &= ~PORT_CHANGE;
    value |= PORT_PR;
    write_portsc(port, value);
    delay_ms(50);
    value = portsc(port);
    value &= ~PORT_CHANGE;
    value &= ~PORT_PR;
    write_portsc(port, value);

    const u32 hz = timer::frequency();
    const u64 deadline = timer::ticks() +
        (hz == 0 ? 1 : static_cast<u64>(hz) * 100ull / 1000ull + 1);
    while (timer::ticks() < deadline) {
        if ((portsc(port) & PORT_PED) != 0) break;
        asm volatile("pause");
    }
    clear_port_changes(port);
    return (portsc(port) & PORT_CCS) != 0;
}

void print() {
    if (!g_present) {
        log::printf("ehci: no controller\n");
        return;
    }
    log::printf("ehci: %s at MMIO 0x%llx, version=%04x, ports=%u, "
                "ppc=%s, 64bit=%s\n",
                g_controller.name,
                static_cast<unsigned long long>(g_controller.mmio_phys),
                static_cast<unsigned>(g_controller.hciversion),
                static_cast<unsigned>(g_controller.num_ports),
                g_controller.port_power_control ? "yes" : "no",
                g_controller.has_64bit ? "yes" : "no");
    dump_ports();
}

void dump_ports() {
    if (!g_present) {
        log::printf("ehci: no controller\n");
        return;
    }
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        const u32 status = portsc(port);
        log::printf("  port %u: connected=%s enabled=%s speed=%s raw=0x%08x%s\n",
                    static_cast<unsigned>(port),
                    (status & PORT_CCS) != 0 ? "yes" : "no",
                    (status & PORT_PED) != 0 ? "yes" : "no",
                    speed_name(port_speed(port)),
                    static_cast<unsigned>(status),
                    (status & PORT_OCA) != 0 ? " overcurrent" : "");
    }
}

} // namespace ehci
} // namespace usb

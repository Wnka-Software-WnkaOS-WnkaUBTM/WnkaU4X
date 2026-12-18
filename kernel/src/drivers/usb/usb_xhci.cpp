/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb_xhci.h"

#include "arch/arch.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "device/driver.h"
#include "device/pci.h"
#include "drivers/usb_transfer.h"
#include "mm/dma.h"
#include "mm/mm.h"

namespace usb {
namespace xhci {

u16 decode_scratchpad_count(u32 hcsparams2) {
    // HCSPARAMS2: Low = bits 31:27, High = bits 25:21, bit 26 = SPR.
    // SPR must not contribute to the buffer count.
    const u32 high = (hcsparams2 >> 21) & 0x1Fu;
    const u32 low = (hcsparams2 >> 27) & 0x1Fu;
    return static_cast<u16>((high << 5) | low);
}

bool hccparams2_available(u8 caplength, u16 hciversion) {
    return caplength > CAP_HCCPARAMS2 && hciversion >= 0x0100u;
}

bool bar_range_valid(u64 bar_phys, u64 bar_size) {
    if (bar_size == 0) return false;
    return bar_phys <= 0xFFFFFFFFFFFFFFFFull - (bar_size - 1u);
}

namespace {

// ---------------------------------------------------------------------------
// Register and TRB constants
// ---------------------------------------------------------------------------

constexpr u32 OP_USBCMD = 0x00;
constexpr u32 OP_USBSTS = 0x04;
constexpr u32 OP_PAGESIZE = 0x08;
constexpr u32 OP_CRCR = 0x18;
constexpr u32 OP_DCBAAP = 0x30;
constexpr u32 OP_CONFIG = 0x38;
constexpr u32 OP_PORTSC = 0x400;
constexpr u32 PORT_STRIDE = 0x10;

constexpr u32 CMD_RS = 1u << 0;
constexpr u32 CMD_HCRST = 1u << 1;

constexpr u32 STS_HCH = 1u << 0;
constexpr u32 STS_HSE = 1u << 2;
constexpr u32 STS_EINT = 1u << 3;
constexpr u32 STS_PCD = 1u << 4;
constexpr u32 STS_CNR = 1u << 11;
constexpr u32 STS_HCE = 1u << 12;
// RW1C status bits: write 1 to clear.
constexpr u32 STS_CLEAR = STS_HSE | STS_EINT | STS_PCD | STS_HCE;

constexpr u32 PORT_CCS = 1u << 0;
constexpr u32 PORT_PED = 1u << 1;
constexpr u32 PORT_OCA = 1u << 3;
constexpr u32 PORT_PR = 1u << 4;
constexpr u32 PORT_PLS_SHIFT = 5;
constexpr u32 PORT_PLS_MASK = 0xFu << PORT_PLS_SHIFT;
constexpr u32 PORT_PP = 1u << 9;
constexpr u32 PORT_SPEED_SHIFT = 10;
constexpr u32 PORT_SPEED_MASK = 0xFu << PORT_SPEED_SHIFT;
constexpr u32 PORT_LWS = 1u << 16;
constexpr u32 PORT_CSC = 1u << 17;
constexpr u32 PORT_PEC = 1u << 18;
constexpr u32 PORT_WRC = 1u << 19;
constexpr u32 PORT_OCC = 1u << 20;
constexpr u32 PORT_PRC = 1u << 21;
constexpr u32 PORT_PLC = 1u << 22;
constexpr u32 PORT_CEC = 1u << 23;
constexpr u32 PORT_CHANGE = PORT_CSC | PORT_PEC | PORT_WRC | PORT_OCC |
                            PORT_PRC | PORT_PLC | PORT_CEC;

constexpr u32 INT_IMAN = 0x00;
constexpr u32 INT_IMOD = 0x04;
constexpr u32 INT_ERSTSZ = 0x08;
constexpr u32 INT_ERSTBA = 0x10;
constexpr u32 INT_ERDP = 0x18;

// TRB types.
constexpr u32 TRB_NORMAL = 1;
constexpr u32 TRB_SETUP = 2;
constexpr u32 TRB_DATA = 3;
constexpr u32 TRB_STATUS = 4;
constexpr u32 TRB_LINK = 6;
constexpr u32 TRB_ENABLE_SLOT = 9;
constexpr u32 TRB_DISABLE_SLOT = 10;
constexpr u32 TRB_ADDRESS_DEVICE = 11;
constexpr u32 TRB_CONFIGURE_ENDPOINT = 12;
constexpr u32 TRB_EVALUATE_CONTEXT = 13;
constexpr u32 TRB_RESET_ENDPOINT = 14;
constexpr u32 TRB_SET_TR_DEQUEUE = 16;
constexpr u32 TRB_TRANSFER_EVENT = 32;
constexpr u32 TRB_COMMAND_COMPLETION = 33;
constexpr u32 TRB_PORT_STATUS_CHANGE = 34;

// Completion codes.
constexpr u8 CC_SUCCESS = 1;
constexpr u8 CC_USB_TRANSACTION = 4;
constexpr u8 CC_TRB_ERROR = 5;
constexpr u8 CC_STALL = 6;
constexpr u8 CC_RESOURCE = 7;
constexpr u8 CC_BANDWIDTH = 8;
constexpr u8 CC_NO_SLOTS = 9;
constexpr u8 CC_SLOT_NOT_ENABLED = 11;
constexpr u8 CC_ENDPOINT_NOT_ENABLED = 12;
constexpr u8 CC_SHORT_PACKET = 13;
constexpr u8 CC_PARAMETER = 17;
constexpr u8 CC_CONTEXT_STATE = 19;
constexpr u8 CC_COMMAND_RING_STOPPED = 24;
constexpr u8 CC_COMMAND_ABORTED = 25;

// Endpoint context types.
constexpr u32 EP_TYPE_CONTROL = 4;
constexpr u32 EP_TYPE_INTERRUPT_IN = 7;

// Input context Add Context bits.
constexpr u32 ADD_SLOT = 1u << 0;
constexpr u32 ADD_EP0 = 1u << 1;

constexpr usize COMMAND_RING_TRBS = 64;
constexpr usize EVENT_RING_TRBS = 256;
constexpr usize EP_RING_TRBS = 64;

// Real controllers (notably Intel Bay Trail) can take considerably longer
// than QEMU's xHCI to complete a command or a control transfer.  Keep the
// polling windows generous so a slow but healthy device is not declared dead.
constexpr u32 COMMAND_TIMEOUT_MS = 5000;
constexpr u32 CONTROL_TIMEOUT_MS = 5000;
constexpr u32 RESET_TIMEOUT_MS = 1500;
constexpr u32 PORT_RECOVERY_MS = 50;

struct Trb {
    u32 dw0 = 0;
    u32 dw1 = 0;
    u32 dw2 = 0;
    u32 dw3 = 0;
};
static_assert(sizeof(Trb) == 16);

struct SlotState {
    bool used = false;
    u8 slot = 0;
    u8 port = 0;
    u8 speed_code = 0;
    usb::Speed speed = usb::Speed::Full;

    dma::Buffer* input_context = nullptr;
    dma::Buffer* device_context = nullptr;

    dma::Buffer* ep0_ring = nullptr;
    u16 ep0_enqueue = 0;
    u8 ep0_cycle = 1;
    u16 ep0_max_packet = 8;
    bool ctrl_pending = false;
    bool ctrl_done = false;
    bool ctrl_swallow_status = false;
    u64 ctrl_setup_trb_phys = 0;
    u64 ctrl_data_trb_phys = 0;
    u64 ctrl_status_trb_phys = 0;
    u8 ctrl_code = 0;
    u32 ctrl_residual = 0;

    bool intr_configured = false;
    u8 intr_dci = 0;
    u8 intr_endpoint = 0;
    u16 intr_max_packet = 8;
    dma::Buffer* intr_ring = nullptr;
    u16 intr_enqueue = 0;
    u8 intr_cycle = 1;
    bool intr_pending = false;
    u64 intr_trb_phys = 0;
    usb::Transfer* intr_transfer = nullptr;
    u16 intr_len = 0;
    u32 intr_errors = 0;
};

struct CommandCompletion {
    bool seen = false;
    bool ok = false;
    u64 trb_phys = 0;
    u8 code = 0;
    u8 slot = 0;
    u32 parameter = 0;
};

usb::xhci::Controller g_controller;
usb::Controller g_usb;
bool g_detected = false;

dma::Buffer* g_command_ring = nullptr;
u16 g_command_enqueue = 0;
u8 g_command_cycle = 1;

dma::Buffer* g_event_ring = nullptr;
dma::Buffer* g_erst = nullptr;
u16 g_event_dequeue = 0;
u8 g_event_cycle = 1;
bool g_event_busy = false;
u32 g_unknown_events = 0;

CommandCompletion g_command_completion;

SlotState g_slots[MAX_SLOTS];

// ---------------------------------------------------------------------------
// MMIO and timing
// ---------------------------------------------------------------------------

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
    return mmio_read(static_cast<u32>(g_controller.caps.caplength) + offset);
}

void op_write(u32 offset, u32 value) {
    mmio_write(static_cast<u32>(g_controller.caps.caplength) + offset, value);
}

void rt_write(u32 offset, u32 value) {
    mmio_write(g_controller.caps.rtsoff + 0x20u + offset, value);
}

u32 portsc_read(u8 port) {
    return op_read(OP_PORTSC + static_cast<u32>(port) * PORT_STRIDE);
}

void portsc_write(u8 port, u32 value) {
    op_write(OP_PORTSC + static_cast<u32>(port) * PORT_STRIDE, value);
}

u64 deadline_after_ms(u32 ms) {
    const u64 hz = timer::frequency();
    return timer::ticks() +
           (hz == 0 ? 1ull : hz) * static_cast<u64>(ms) / 1000ull + 1ull;
}

bool wait_register(u32 offset, u32 mask, bool set, u32 timeout_ms) {
    const u64 deadline = deadline_after_ms(timeout_ms);
    while (timer::ticks() < deadline) {
        const u32 value = op_read(offset);
        if (((value & mask) != 0) == set) return true;
        asm volatile("pause");
    }
    return false;
}

// ---------------------------------------------------------------------------
// Capability decoding
// ---------------------------------------------------------------------------

u16 hcsparams1_max_slots(u32 value) {
    return static_cast<u16>(value & 0xFFu);
}

u16 hcsparams1_max_intrs(u32 value) {
    return static_cast<u16>((value >> 8) & 0x7FFu);
}

u16 hcsparams1_max_ports(u32 value) {
    return static_cast<u16>((value >> 24) & 0xFFu);
}

bool find_legacy_cap(u32 ecp, u32& offset_out) {
    if (ecp == 0) return false;
    u32 offset = ecp << 2;
    for (u32 guard = 0; guard < 64; ++guard) {
        if (offset == 0 || offset + 4 > g_controller.mmio_size) return false;
        const u32 value = mmio_read(offset);
        if (value == 0xFFFFFFFFu) return false;
        const u8 id = static_cast<u8>(value & 0xFFu);
        if (id == usb::xhci::EXT_CAP_USB_LEGACY) {
            offset_out = offset;
            return true;
        }
        const u8 next = static_cast<u8>((value >> 8) & 0xFFu);
        if (next == 0) return false;
        offset += static_cast<u32>(next) << 2;
    }
    return false;
}

bool audit_capabilities(usb::xhci::Capabilities& caps) {
    using namespace usb::xhci;
    // Read only CAPLENGTH/HCIVERSION first. No other capability register is
    // touched until the length and BAR size have been validated.
    const u32 cap0 = mmio_read(CAP_CAPLENGTH);
    caps.caplength = static_cast<u8>(cap0 & 0xFFu);
    caps.hciversion = static_cast<u16>((cap0 >> 16) & 0xFFFFu);

    if (caps.caplength < 0x20 ||
        static_cast<usize>(caps.caplength) > g_controller.mmio_size) {
        log::printf("[xhci] invalid CAPLENGTH 0x%x (BAR 0x%llx)\n",
                    caps.caplength,
                    static_cast<unsigned long long>(g_controller.mmio_size));
        return false;
    }
    // Known xHCI revisions: 0.96, 1.00, 1.10. Reject garbage readings.
    if (caps.hciversion < 0x0096 || caps.hciversion > 0x0110) {
        log::printf("[xhci] unsupported HCIVERSION 0x%04x\n", caps.hciversion);
        return false;
    }

    caps.hcsparams1 = mmio_read(CAP_HCSPARAMS1);
    caps.hcsparams2 = mmio_read(CAP_HCSPARAMS2);
    caps.hcsparams3 = mmio_read(CAP_HCSPARAMS3);
    caps.hccparams1 = mmio_read(CAP_HCCPARAMS1);
    caps.dboff = mmio_read(CAP_DBOFF);
    caps.rtsoff = mmio_read(CAP_RTSOFF);

    caps.hccparams2_available =
        usb::xhci::hccparams2_available(caps.caplength, caps.hciversion);
    if (caps.hccparams2_available) {
        caps.hccparams2 = mmio_read(CAP_HCCPARAMS2);
    }

    caps.max_slots = hcsparams1_max_slots(caps.hcsparams1);
    caps.max_interrupters = hcsparams1_max_intrs(caps.hcsparams1);
    caps.max_ports = hcsparams1_max_ports(caps.hcsparams1);
    caps.max_scratchpad = decode_scratchpad_count(caps.hcsparams2);
    caps.ac64 = (caps.hccparams1 & HCC_AC64) != 0;
    caps.bnc = (caps.hccparams1 & HCC_BNC) != 0;
    caps.csz = (caps.hccparams1 & HCC_CSZ) != 0;
    caps.ppc = (caps.hccparams1 & HCC_PPC) != 0;
    caps.ecp = ((caps.hccparams1 >> HCC_XECP_SHIFT) & HCC_XECP_MASK) != 0;
    caps.context_size = caps.csz ? 64 : 32;

    if (caps.max_slots == 0 || caps.max_interrupters == 0 ||
        caps.max_ports == 0) {
        log::printf("[xhci] invalid HCSPARAMS1: slots=%u intrs=%u ports=%u\n",
                    caps.max_slots, caps.max_interrupters, caps.max_ports);
        return false;
    }
    if (caps.max_scratchpad > 1023) {
        log::printf("[xhci] implausible scratchpad count %u\n",
                    caps.max_scratchpad);
        return false;
    }
    if (caps.dboff < caps.caplength ||
        static_cast<usize>(caps.dboff) >= g_controller.mmio_size ||
        (caps.dboff & 31u) != 0) {
        log::printf("[xhci] invalid DBOFF 0x%x\n", caps.dboff);
        return false;
    }
    if (caps.rtsoff < caps.caplength ||
        static_cast<usize>(caps.rtsoff) + 0x20u >= g_controller.mmio_size ||
        (caps.rtsoff & 31u) != 0) {
        log::printf("[xhci] invalid RTSOFF 0x%x\n", caps.rtsoff);
        return false;
    }
    if (caps.context_size > MAX_CONTEXT_SIZE) {
        log::printf("[xhci] unsupported context size %u\n",
                    caps.context_size);
        return false;
    }

    u32 legacy_offset = 0;
    if (find_legacy_cap((caps.hccparams1 >> HCC_XECP_SHIFT) & HCC_XECP_MASK,
                        legacy_offset)) {
        caps.legacy_supported = true;
        const u32 legacy = mmio_read(legacy_offset);
        caps.bios_owned = (legacy & LEGACY_BIOS_OWNED) != 0;
        caps.os_owned = (legacy & LEGACY_OS_OWNED) != 0;
    }
    caps.valid = true;
    return true;
}

// ---------------------------------------------------------------------------
// DMA helpers
// ---------------------------------------------------------------------------

dma::Constraints controller_constraints() {
    dma::Constraints constraints;
    constraints.max_address =
        g_controller.caps.ac64 ? 0xFFFFFFFFFFFFFFFFull : 0xFFFFFFFFull;
    constraints.alignment = 64;
    constraints.coherent = true;
    return constraints;
}

// Releases every resource allocated by prepare_dma(), including partially
// completed scratchpad setups. Safe to call more than once.
void release_dma(usb::xhci::DmaContext& context) {
    if (context.pages != nullptr) {
        for (usize i = 0; i < context.page_count; ++i) {
            if (context.pages[i] != nullptr) dma::free(context.pages[i]);
        }
        heap::kfree(context.pages);
        context.pages = nullptr;
    }
    context.page_count = 0;
    if (context.scratchpad != nullptr) {
        dma::free(context.scratchpad);
        context.scratchpad = nullptr;
    }
    if (context.dcbaa != nullptr) {
        dma::free(context.dcbaa);
        context.dcbaa = nullptr;
    }
    context.scratchpad_phys = 0;
    context.dcbaa_phys = 0;
    context.ready = false;
}

bool prepare_dma(usb::xhci::Capabilities& caps) {
    dma::Constraints constraints = controller_constraints();
    // Scratchpad buffers are pages: require true 4 KiB physical alignment.
    dma::Constraints page_constraints = constraints;
    page_constraints.alignment = SCRATCHPAD_PAGE_SIZE;
    if (!dma::valid(constraints) || !dma::valid(page_constraints)) return false;

    auto& context = g_controller.dma;
    release_dma(context);
    context.max_address = constraints.max_address;
    context.alignment = constraints.alignment;

    const usize dcbaa_bytes =
        (static_cast<usize>(caps.max_slots) + 1u) * 8u;
    context.dcbaa = dma::alloc(dcbaa_bytes, constraints);
    if (context.dcbaa == nullptr ||
        !dma::address_ok(*context.dcbaa, constraints)) {
        release_dma(context);
        return false;
    }
    memset(context.dcbaa->virt, 0, dcbaa_bytes);

    if (caps.max_scratchpad != 0) {
        const usize array_bytes = static_cast<usize>(caps.max_scratchpad) * 8u;
        context.scratchpad = dma::alloc(array_bytes, constraints);
        if (context.scratchpad == nullptr ||
            !dma::address_ok(*context.scratchpad, constraints)) {
            release_dma(context);
            return false;
        }
        memset(context.scratchpad->virt, 0, array_bytes);
        context.scratchpad_phys = context.scratchpad->dma_address;

        context.pages = static_cast<dma::Buffer**>(
            heap::kzalloc(sizeof(dma::Buffer*) * caps.max_scratchpad));
        if (context.pages == nullptr) {
            release_dma(context);
            return false;
        }

        auto* pointers = static_cast<volatile u64*>(context.scratchpad->virt);
        for (u16 i = 0; i < caps.max_scratchpad; ++i) {
            dma::Buffer* page =
                dma::alloc(static_cast<usize>(SCRATCHPAD_PAGE_SIZE),
                           page_constraints);
            if (page == nullptr ||
                !dma::address_ok(*page, page_constraints) ||
                (page->dma_address & (SCRATCHPAD_PAGE_SIZE - 1u)) != 0) {
                if (page != nullptr) dma::free(page);
                release_dma(context);
                return false;
            }
            memset(page->virt, 0, static_cast<usize>(SCRATCHPAD_PAGE_SIZE));
            context.pages[i] = page;
            ++context.page_count;
            pointers[i] = page->dma_address;
        }
        auto* dcbaa = static_cast<volatile u64*>(context.dcbaa->virt);
        dcbaa[0] = context.scratchpad_phys;
        if (dcbaa[0] > context.max_address) {
            release_dma(context);
            return false;
        }
    }

    context.dcbaa_phys = context.dcbaa->dma_address;
    if (context.dcbaa_phys > context.max_address) {
        release_dma(context);
        return false;
    }
    asm volatile("mfence" ::: "memory");
    context.ready = true;
    return true;
}

dma::Buffer* runtime_alloc(usize bytes) {
    dma::Buffer* buffer = dma::alloc(bytes, dma::XHCI);
    if (buffer == nullptr) return nullptr;
    if (!dma::address_ok(*buffer, dma::XHCI)) {
        dma::free(buffer);
        return nullptr;
    }
    memset(buffer->virt, 0, bytes);
    return buffer;
}

// ---------------------------------------------------------------------------
// TRB ring helpers
// ---------------------------------------------------------------------------

void write_trb(dma::Buffer* ring, usize index, const Trb& trb) {
    auto* p = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(ring->virt) + index * sizeof(Trb));
    p[0] = trb.dw0;
    p[1] = trb.dw1;
    p[2] = trb.dw2;
    p[3] = trb.dw3;
}

Trb read_trb(dma::Buffer* ring, usize index) {
    auto* p = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(ring->virt) + index * sizeof(Trb));
    Trb trb;
    trb.dw0 = p[0];
    trb.dw1 = p[1];
    trb.dw2 = p[2];
    trb.dw3 = p[3];
    return trb;
}

void init_ring(dma::Buffer* ring, usize capacity) {
    if (ring == nullptr || capacity < 2) return;
    Trb link;
    const u64 phys = ring->dma_address;
    link.dw0 = static_cast<u32>(phys);
    link.dw1 = static_cast<u32>(phys >> 32);
    link.dw3 = (TRB_LINK << 10) | (1u << 1); // toggle cycle, cycle bit 0
    write_trb(ring, capacity - 1, link);
    asm volatile("mfence" ::: "memory");
}

bool ring_enqueue(dma::Buffer* ring, usize capacity, u16& enqueue, u8& cycle,
                  const Trb& trb, u64& phys_out) {
    if (ring == nullptr || capacity < 2 ||
        static_cast<usize>(enqueue) >= capacity - 1) {
        return false;
    }
    const u64 ring_phys = ring->dma_address;
    Trb item = trb;
    item.dw3 = (item.dw3 & ~1u) | (static_cast<u32>(cycle) & 1u);
    phys_out = ring_phys + static_cast<u64>(enqueue) * sizeof(Trb);
    write_trb(ring, enqueue, item);
    ++enqueue;

    if (static_cast<usize>(enqueue) == capacity - 1) {
        Trb link;
        link.dw0 = static_cast<u32>(ring_phys);
        link.dw1 = static_cast<u32>(ring_phys >> 32);
        link.dw3 = (TRB_LINK << 10) | (1u << 1) |
                   (static_cast<u32>(cycle) & 1u);
        write_trb(ring, enqueue, link);
        enqueue = 0;
        cycle ^= 1;
    }
    asm volatile("mfence" ::: "memory");
    return true;
}

void ring_doorbell(u8 slot, u8 target) {
    const u32 offset = g_controller.caps.dboff + static_cast<u32>(slot) * 4u;
    mmio_write(offset, static_cast<u32>(target) & 0xFFu);
    // Read-after-write serializes the PCI transaction.
    (void)mmio_read(offset);
}

// ---------------------------------------------------------------------------
// Context helpers
// ---------------------------------------------------------------------------

u8 context_bytes() {
    return g_controller.context_size == 0 ? 32
                                          : g_controller.context_size;
}

u32 ctx_read(dma::Buffer* context, u8 entry, u8 word) {
    auto* base = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(context->virt) +
        static_cast<usize>(entry) * context_bytes());
    return base[word];
}

void ctx_write(dma::Buffer* context, u8 entry, u8 word, u32 value) {
    auto* base = reinterpret_cast<volatile u32*>(
        static_cast<u8*>(context->virt) +
        static_cast<usize>(entry) * context_bytes());
    base[word] = value;
}

void clear_context(dma::Buffer* context, usize entries) {
    memset(context->virt, 0, entries * context_bytes());
}

void set_input_control(dma::Buffer* input, u32 add_mask, u32 drop_mask) {
    ctx_write(input, 0, 0, drop_mask);
    ctx_write(input, 0, 1, add_mask);
    ctx_write(input, 0, 6, 0);
}

void fill_slot_context(dma::Buffer* input, u8 root_port, u8 speed_code,
                       u8 context_entries) {
    // Input slot context is entry 1.
    const u32 speed = (static_cast<u32>(speed_code) & 0xFu) << 20;
    // Context Entries occupies bits 31:27 of slot context dword 0.
    const u32 entries = (static_cast<u32>(context_entries) & 0x1Fu) << 27;
    ctx_write(input, 1, 0, speed | entries);
    ctx_write(input, 1, 1, static_cast<u32>(root_port) << 16);
    ctx_write(input, 1, 2, 0); // parent hub / TTT / interrupter 0
    ctx_write(input, 1, 3, 0); // USB device address is assigned by the HC
}

void fill_endpoint_context(dma::Buffer* input, u8 dci, u32 type,
                           u16 max_packet, u8 interval, u64 ring_phys,
                           u8 dcs, u32 average_trb, u16 max_esit) {
    const u8 entry = static_cast<u8>(dci + 1u);
    const u32 interval_bits = static_cast<u32>(interval) << 16;
    const u32 esit_hi = static_cast<u32>(max_esit >> 8) & 0xFFu;
    ctx_write(input, entry, 0, interval_bits | (esit_hi << 24));
    const u32 cerr = 3u << 1;
    const u32 ep_type = (type & 7u) << 3;
    const u32 max_packet_bits = static_cast<u32>(max_packet) << 16;
    ctx_write(input, entry, 1, cerr | ep_type | max_packet_bits);
    ctx_write(input, entry, 2,
              (static_cast<u32>(dcs) & 1u) |
                  (static_cast<u32>(ring_phys & 0xFFFFFFF0ull)));
    ctx_write(input, entry, 3, static_cast<u32>(ring_phys >> 32));
    ctx_write(input, entry, 4,
              (average_trb & 0xFFFFu) |
                  (static_cast<u32>(max_esit & 0xFFFFu) << 16));
}

// ---------------------------------------------------------------------------
// Slots
// ---------------------------------------------------------------------------

// Clearing the DCBAA entry is part of releasing a slot: leaving a pointer to a
// freed device context lets the controller read stale DMA on a late event or
// after a failed Address Device.  Do this before freeing the context.
void clear_dcbaa(u8 slot_id) {
    if (g_controller.dma.dcbaa == nullptr || slot_id == 0 || slot_id > MAX_SLOTS) {
        return;
    }
    auto* dcbaa = static_cast<volatile u64*>(g_controller.dma.dcbaa->virt);
    dcbaa[slot_id] = 0;
    asm volatile("mfence" ::: "memory");
}

void release_slot(SlotState& slot) {
    if (slot.input_context != nullptr) dma::free(slot.input_context);
    if (slot.device_context != nullptr) dma::free(slot.device_context);
    if (slot.ep0_ring != nullptr) dma::free(slot.ep0_ring);
    if (slot.intr_ring != nullptr) dma::free(slot.intr_ring);
    slot = SlotState{};
}

void release_all_slots() {
    for (auto& slot : g_slots) release_slot(slot);
}

SlotState* find_slot(const usb::Device& device) {
    // xHCI uses the slot ID as the USB device address, so the address is a
    // stable key. The enumerator may pass a stack copy of Device, which rules
    // out pointer identity as a fallback.
    if (device.address >= 1 && device.address <= MAX_SLOTS) {
        SlotState& slot = g_slots[device.address - 1];
        if (slot.used) return &slot;
    }
    return nullptr;
}

SlotState* slot_from_event(u8 slot_id) {
    if (slot_id == 0 || slot_id > MAX_SLOTS) return nullptr;
    SlotState& slot = g_slots[slot_id - 1];
    return slot.used ? &slot : nullptr;
}

// ---------------------------------------------------------------------------
// Commands and event processing
// ---------------------------------------------------------------------------

void process_events();

void enqueue_command(const Trb& command) {
    u64 phys = 0;
    if (!ring_enqueue(g_command_ring, COMMAND_RING_TRBS, g_command_enqueue,
                      g_command_cycle, command, phys)) {
        log::printf("[xhci] command ring full\n");
        return;
    }
    asm volatile("mfence" ::: "memory");
    ring_doorbell(0, 0);
}

bool restart_command_ring_after_timeout() {
    // Command Abort (CRCR.CA). CRCR is 64-bit on xHCI; on Intel Bay Trail a
    // 32-bit low write may not latch until the high dword is written, so use a
    // 64-bit MMIO access. Preserve pointer and RCS, set CA (bit 2).
    const usize crcr_off = static_cast<usize>(g_controller.caps.caplength) + OP_CRCR;
    volatile u64* crcr_reg = reinterpret_cast<volatile u64*>(
        static_cast<u8*>(g_controller.mmio) + crcr_off);
    const u64 crcr = *crcr_reg;
    const u64 rcs = crcr & 1ull;
    const u64 pointer = crcr & ~0x3Full;
    const u64 abort_value = pointer | rcs | (1ull << 2); // CA
    *crcr_reg = abort_value;
    asm volatile("mfence" ::: "memory");

    // Wait for the controller to report the ring stopped (CRR == 0). Low-speed
    // bus timeouts can take long, so give it a generous window.
    const u64 stop_deadline = deadline_after_ms(100);
    while (timer::ticks() < stop_deadline) {
        if ((op_read(OP_CRCR) & (1u << 3)) == 0) break;
        asm volatile("pause");
    }
    if ((op_read(OP_CRCR) & (1u << 3)) != 0) {
        log::printf("[xhci] command ring abort did not clear CRR\n");
        return false;
    }

    // Drain Command Ring Stopped / Command Aborted completion events.
    const u64 drain_deadline = deadline_after_ms(50);
    while (timer::ticks() < drain_deadline) {
        process_events();
        asm volatile("pause");
    }

    if (g_command_ring == nullptr) return false;
    const u64 new_ptr = g_command_ring->dma_address +
        static_cast<u64>(g_command_enqueue) * sizeof(Trb);
    const u64 restart_value =
        (new_ptr & ~0x3Full) | static_cast<u64>(g_command_cycle & 1u); // RCS
    *crcr_reg = restart_value;
    asm volatile("mfence" ::: "memory");
    // Nudge the controller: the next command submission will ring anyway,
    // but the recovery sequence expects DB[0]=0 after restart.
    ring_doorbell(0, 0);

    // Drop the stale completion from the aborted command.
    g_command_completion = CommandCompletion{};
    log::printf("[xhci] command ring restarted after abort\n");
    return true;
}

CommandCompletion execute_command(const Trb& command) {
    CommandCompletion result;
    if (!g_controller.started || g_command_ring == nullptr) return result;

    const u32 type = (command.dw3 >> 10) & 0x3Fu;
    const u64 expected_phys =
        g_command_ring->dma_address +
        static_cast<u64>(g_command_enqueue) * sizeof(Trb);

    g_command_completion = CommandCompletion{};
    g_command_completion.trb_phys = expected_phys;
    enqueue_command(command);

    const u64 deadline = deadline_after_ms(COMMAND_TIMEOUT_MS);
    while (timer::ticks() < deadline) {
        process_events();
        if (g_command_completion.seen &&
            g_command_completion.trb_phys == expected_phys) {
            break;
        }
        asm volatile("pause");
    }

    if (!g_command_completion.seen ||
        g_command_completion.trb_phys != expected_phys) {
        log::printf("[xhci] command %u timed out\n", type);
        log::printf("[xhci] diag cmdst: usbcmd=0x%08x usbsts=0x%08x "
                    "crcr=0x%08x:%08x\n",
                    op_read(OP_USBCMD), op_read(OP_USBSTS),
                    op_read(OP_CRCR + 4), op_read(OP_CRCR));
        log::printf("[xhci] diag int0: iman=0x%08x erstsz=%u "
                    "erstba=0x%08x:%08x erdp=0x%08x:%08x\n",
                    mmio_read(g_controller.caps.rtsoff + 0x20u + INT_IMAN),
                    mmio_read(g_controller.caps.rtsoff + 0x20u +
                              INT_ERSTSZ),
                    mmio_read(g_controller.caps.rtsoff + 0x20u +
                              INT_ERSTBA + 4),
                    mmio_read(g_controller.caps.rtsoff + 0x20u +
                              INT_ERSTBA),
                    mmio_read(g_controller.caps.rtsoff + 0x20u +
                              INT_ERDP + 4),
                    mmio_read(g_controller.caps.rtsoff + 0x20u + INT_ERDP));
        if (g_event_ring != nullptr) {
            const Trb event = read_trb(g_event_ring, g_event_dequeue);
            log::printf("[xhci] diag event[%u]: %08x %08x %08x %08x "
                        "(expect cycle %u)\n",
                        g_event_dequeue, event.dw0, event.dw1, event.dw2,
                        event.dw3, g_event_cycle);
        }
        if (g_command_ring != nullptr) {
            const Trb command_trb = read_trb(g_command_ring, 0);
            log::printf("[xhci] diag cmd[0]: %08x %08x %08x %08x\n",
                        command_trb.dw0, command_trb.dw1, command_trb.dw2,
                        command_trb.dw3);
        }
        // A stuck command blocks every following command (including Disable
        // Slot). Abort the ring, drain the stopped/aborted completion, then
        // restart at the next free slot so callers can recover.
        restart_command_ring_after_timeout();
        return result;
    }
    result.ok = g_command_completion.code == CC_SUCCESS;
    result.code = g_command_completion.code;
    result.slot = g_command_completion.slot;
    result.parameter = g_command_completion.parameter;
    return result;
}

// Disable Slot is the counterpart of Enable Slot. Re-enumeration (and a
// failed Address Device) must return the hardware slot to the free pool,
// otherwise repeated scans exhaust the controller's slot IDs.
void disable_slot(u8 slot_id) {
    if (!g_controller.started || slot_id == 0) return;
    Trb disable{};
    disable.dw3 = (TRB_DISABLE_SLOT << 10) |
                  (static_cast<u32>(slot_id) << 24);
    execute_command(disable);
}

usb::ErrorReason error_from_code(u8 code) {
    switch (code) {
    case CC_SUCCESS:
    case CC_SHORT_PACKET:
        return usb::ErrorReason::None;
    case CC_STALL:
        return usb::ErrorReason::Stall;
    case CC_USB_TRANSACTION:
        return usb::ErrorReason::CRC;
    case CC_TRB_ERROR:
        return usb::ErrorReason::Invalid;
    case CC_ENDPOINT_NOT_ENABLED:
    case CC_SLOT_NOT_ENABLED:
        return usb::ErrorReason::NoDevice;
    case CC_BANDWIDTH:
    case CC_RESOURCE:
        return usb::ErrorReason::BufferError;
    default:
        return usb::ErrorReason::Invalid;
    }
}

bool arm_interrupt(SlotState& slot, usb::Transfer* transfer, u16 length);

void complete_interrupt(SlotState& slot, u8 code, u32 residual) {
    usb::Transfer* transfer = slot.intr_transfer;
    slot.intr_pending = false;
    if (transfer == nullptr) return;

    const u16 requested = slot.intr_len;
    u16 actual = 0;
    if (residual < requested) {
        actual = static_cast<u16>(requested - residual);
    } else if (residual == requested) {
        actual = 0;
    } else {
        actual = requested;
    }
    if (actual > requested) actual = requested;

    if (code != CC_SUCCESS && code != CC_SHORT_PACKET) {
        ++slot.intr_errors;
        transfer->error_reason = error_from_code(code);
        if (slot.intr_errors <= 4) {
            log::printf("[xhci] interrupt endpoint 0x%02x error code=%u\n",
                        slot.intr_endpoint, code);
        }
        if (code == CC_STALL) {
            // A stalled endpoint must be reset before it can make progress.
            // Do not storm the event ring with repeated failed submissions.
            transfer->state = usb::TransferState::Error;
            transfer->error_reason = usb::ErrorReason::Stall;
            slot.intr_transfer = nullptr;
            return;
        }
    }

    if (actual != 0 && transfer->user_data != nullptr &&
        transfer->dma != nullptr) {
        memcpy(transfer->user_data, transfer->dma->virt, actual);
    }
    transfer->actual = actual;
    if (code == CC_SUCCESS || code == CC_SHORT_PACKET) {
        ++transfer->completions;
    }

    if (transfer->continuous &&
        transfer->state == usb::TransferState::Active) {
        if (!arm_interrupt(slot, transfer, requested)) {
            transfer->state = usb::TransferState::Error;
            transfer->error_reason = usb::ErrorReason::Invalid;
            slot.intr_transfer = nullptr;
        }
    } else if (!transfer->continuous) {
        transfer->state = (code == CC_SUCCESS || code == CC_SHORT_PACKET)
                              ? usb::TransferState::Completed
                              : usb::TransferState::Error;
        slot.intr_transfer = nullptr;
    }
}

void handle_transfer_event(const Trb& event) {
    const u8 slot_id = static_cast<u8>((event.dw3 >> 24) & 0xFFu);
    const u8 endpoint = static_cast<u8>((event.dw3 >> 16) & 0x1Fu);
    const u8 code = static_cast<u8>((event.dw2 >> 24) & 0xFFu);
    const u32 residual = event.dw2 & 0xFFFFFFu;
    const u64 trb_phys =
        static_cast<u64>(event.dw0) |
        (static_cast<u64>(event.dw1) << 32);

    SlotState* slot = slot_from_event(slot_id);
    if (slot == nullptr) {
        if (g_unknown_events < 8) {
            ++g_unknown_events;
            log::printf("[xhci] transfer event for unknown slot %u\n",
                        slot_id);
        }
        return;
    }

    if (endpoint == 1 && slot->ctrl_pending) {
        const bool is_setup = trb_phys == slot->ctrl_setup_trb_phys;
        const bool is_data = slot->ctrl_data_trb_phys != 0 &&
                             trb_phys == slot->ctrl_data_trb_phys;
        const bool is_status = trb_phys == slot->ctrl_status_trb_phys;
        if (is_setup || is_data || is_status) {
            // Short packet on the data stage: the transfer is complete for
            // the caller, but the controller will still emit a Status TRB
            // event. Swallow it so it does not become "unowned" on the next
            // control transfer.
            if (is_data && code == CC_SHORT_PACKET &&
                slot->ctrl_status_trb_phys != 0) {
                slot->ctrl_done = true;
                slot->ctrl_code = code;
                slot->ctrl_residual = residual;
                slot->ctrl_swallow_status = true;
                return;
            }
            if (is_status && slot->ctrl_swallow_status) {
                slot->ctrl_swallow_status = false;
                return;
            }
            slot->ctrl_done = true;
            slot->ctrl_code = code;
            slot->ctrl_residual = residual;
            return;
        }
    }

    if (slot->intr_configured && endpoint == slot->intr_dci &&
        slot->intr_pending) {
        // Accept by DCI; we arm one interrupt TRB at a time.
        complete_interrupt(*slot, code, residual);
        return;
    }

    if (g_unknown_events < 8) {
        ++g_unknown_events;
        log::printf("[xhci] unowned transfer event slot=%u ep=%u code=%u "
                    "trb=%08x:%08x\n",
                    slot_id, endpoint, code,
                    static_cast<unsigned>(trb_phys >> 32),
                    static_cast<unsigned>(trb_phys & 0xFFFFFFFFu));
    }
}

void handle_command_completion(const Trb& event) {
    g_command_completion.seen = true;
    g_command_completion.trb_phys =
        static_cast<u64>(event.dw0) |
        (static_cast<u64>(event.dw1) << 32);
    g_command_completion.parameter = event.dw2 & 0xFFFFFFu;
    g_command_completion.code = static_cast<u8>((event.dw2 >> 24) & 0xFFu);
    g_command_completion.slot = static_cast<u8>((event.dw3 >> 24) & 0xFFu);
    asm volatile("mfence" ::: "memory");
}

void handle_port_status_change(const Trb& event) {
    const u8 port_id = static_cast<u8>((event.dw0 >> 24) & 0xFFu);
    if (port_id == 0 || port_id > g_controller.num_ports) return;
    const u8 port = static_cast<u8>(port_id - 1);
    const u32 status = portsc_read(port);
    // Acknowledge the change bits without touching PED/PR (RW1CS/RW1S).
    u32 value = status;
    value &= ~(PORT_PED | PORT_PR | PORT_LWS | PORT_CHANGE);
    value |= status & PORT_CHANGE;
    portsc_write(port, value);
    portsc_read(port);
}

void update_erdp() {
    if (g_event_ring == nullptr) return;
    const u64 pointer =
        g_event_ring->dma_address +
        static_cast<u64>(g_event_dequeue) * sizeof(Trb);
    const u32 low =
        static_cast<u32>(pointer & 0xFFFFFFF0ull) | (1u << 3); // clear EHB
    const u32 high = static_cast<u32>(pointer >> 32);
    rt_write(INT_ERDP + 4, high);
    rt_write(INT_ERDP, low);
}

void process_events() {
    if (g_event_ring == nullptr || g_controller.caps.rtsoff == 0) return;
    if (g_event_busy) return;
    g_event_busy = true;

    for (usize processed = 0; processed < EVENT_RING_TRBS; ++processed) {
        const Trb event = read_trb(g_event_ring, g_event_dequeue);
        asm volatile("mfence" ::: "memory");
        if ((event.dw3 & 1u) != g_event_cycle) break;

        const u32 type = (event.dw3 >> 10) & 0x3Fu;
        switch (type) {
        case TRB_TRANSFER_EVENT:
            handle_transfer_event(event);
            break;
        case TRB_COMMAND_COMPLETION:
            handle_command_completion(event);
            break;
        case TRB_PORT_STATUS_CHANGE:
            handle_port_status_change(event);
            break;
        default:
            if (g_unknown_events < 8) {
                ++g_unknown_events;
                log::printf("[xhci] unknown event type %u\n", type);
            }
            break;
        }

        ++g_event_dequeue;
        if (g_event_dequeue == EVENT_RING_TRBS) {
            g_event_dequeue = 0;
            g_event_cycle ^= 1;
        }
    }

    update_erdp();
    g_event_busy = false;
}

// ---------------------------------------------------------------------------
// Control transfers
// ---------------------------------------------------------------------------

bool reset_ep0(SlotState& slot) {
    if (!slot.used || slot.ep0_ring == nullptr) return false;

    Trb reset;
    reset.dw3 = (TRB_RESET_ENDPOINT << 10) |
                (1u << 16) | // endpoint ID 1 (EP0)
                (static_cast<u32>(slot.slot) << 24);
    CommandCompletion reset_result = execute_command(reset);
    if (!reset_result.ok) {
        log::printf("[xhci] reset endpoint failed (slot %u)\n", slot.slot);
        return false;
    }

    const u64 phys = slot.ep0_ring->dma_address;
    Trb dequeue;
    dequeue.dw0 = 1u | static_cast<u32>(phys & 0xFFFFFFF0ull);
    dequeue.dw1 = static_cast<u32>(phys >> 32);
    dequeue.dw3 = (TRB_SET_TR_DEQUEUE << 10) |
                  (1u << 16) |
                  (static_cast<u32>(slot.slot) << 24);
    CommandCompletion dequeue_result = execute_command(dequeue);
    if (!dequeue_result.ok) {
        log::printf("[xhci] set dequeue failed (slot %u)\n", slot.slot);
        return false;
    }

    memset(slot.ep0_ring->virt, 0, EP_RING_TRBS * sizeof(Trb));
    init_ring(slot.ep0_ring, EP_RING_TRBS);
    slot.ep0_enqueue = 0;
    slot.ep0_cycle = 1;
    slot.ctrl_pending = false;
    slot.ctrl_done = false;
    return true;
}

struct ControlResult {
    bool ok = false;
    bool stall = false;
    u8 code = 0;
};

ControlResult control_transfer(SlotState& slot, u8 request_type, u8 request,
                               u16 value, u16 index, void* data, u16 length) {
    ControlResult result;
    if (!slot.used || slot.ep0_ring == nullptr) return result;

    const bool direction_in = (request_type & 0x80u) != 0;
    dma::Buffer* payload = nullptr;
    if (length != 0) {
        payload = dma::alloc(length, dma::XHCI);
        if (payload == nullptr) {
            log::printf("[xhci] control payload allocation failed\n");
            return result;
        }
        if (!direction_in) {
            if (data != nullptr) {
                memcpy(payload->virt, data, length);
            } else {
                memset(payload->virt, 0, length);
            }
        } else {
            memset(payload->virt, 0, length);
        }
    }

    Trb trbs[3];
    usize count = 0;

    const u32 transfer_type =
        length == 0 ? 0u : (direction_in ? 3u : 2u);
    trbs[count].dw0 = static_cast<u32>(request_type) |
                      (static_cast<u32>(request) << 8) |
                      (static_cast<u32>(value) << 16);
    trbs[count].dw1 = static_cast<u32>(index) |
                      (static_cast<u32>(length) << 16);
    trbs[count].dw2 = 8; // Setup packet length is always 8 bytes.
    trbs[count].dw3 = (TRB_SETUP << 10) | (1u << 6) /* IDT */ |
                      (transfer_type << 16);
    ++count;

    if (length != 0) {
        // Single-TRB data stage: all data is in this TRB, so no max-packet
        // sized packets remain after it (TD Size = 0).
        trbs[count].dw0 = static_cast<u32>(payload->dma_address);
        trbs[count].dw1 = static_cast<u32>(payload->dma_address >> 32);
        trbs[count].dw2 = static_cast<u32>(length);
        trbs[count].dw3 = (TRB_DATA << 10) |
                          (direction_in ? (1u << 16) : 0u);
        ++count;
    }

    const bool status_in = !direction_in || length == 0;
    trbs[count].dw0 = 0;
    trbs[count].dw1 = 0;
    trbs[count].dw2 = 0;
    trbs[count].dw3 = (TRB_STATUS << 10) | (1u << 5) /* IOC */ |
                      (status_in ? (1u << 16) : 0u);
    ++count;

    slot.ctrl_pending = true;
    slot.ctrl_done = false;
    slot.ctrl_swallow_status = false;
    slot.ctrl_setup_trb_phys = 0;
    slot.ctrl_data_trb_phys = 0;
    slot.ctrl_status_trb_phys = 0;
    slot.ctrl_code = 0;
    slot.ctrl_residual = 0;

    u64 trb_phys[3] = {};
    for (usize i = 0; i < count; ++i) {
        if (!ring_enqueue(slot.ep0_ring, EP_RING_TRBS, slot.ep0_enqueue,
                          slot.ep0_cycle, trbs[i], trb_phys[i])) {
            log::printf("[xhci] endpoint ring full (slot %u)\n", slot.slot);
            slot.ctrl_pending = false;
            if (payload != nullptr) dma::free(payload);
            return result;
        }
    }

    // Register the expected transfer before ringing the doorbell so an early
    // event (real hardware can complete before the CPU returns from the MMIO
    // write) is never reported as "unowned".
    slot.ctrl_setup_trb_phys = trb_phys[0];
    if (length != 0) {
        slot.ctrl_data_trb_phys = trb_phys[1];
        slot.ctrl_status_trb_phys = trb_phys[2];
    } else {
        slot.ctrl_status_trb_phys = trb_phys[1];
    }

    asm volatile("mfence" ::: "memory");
    ring_doorbell(slot.slot, 1);

    const u64 deadline = deadline_after_ms(CONTROL_TIMEOUT_MS);
    while (timer::ticks() < deadline) {
        process_events();
        if (slot.ctrl_done) break;
        asm volatile("pause");
    }

    if (!slot.ctrl_done) {
        log::printf("[xhci] control %02x/%02x timed out (slot %u)\n",
                    request_type, request, slot.slot);
        slot.ctrl_pending = false;
        slot.ctrl_swallow_status = false;
        reset_ep0(slot);
        if (payload != nullptr) dma::free(payload);
        return result;
    }

    // Short packet on the data stage completes the transfer for the caller,
    // but the Status TRB still produces its own event. Drain it before
    // releasing ctrl_pending so the next control transfer does not see it as
    // "unowned".
    if (slot.ctrl_swallow_status) {
        const u64 status_deadline = deadline_after_ms(50);
        while (slot.ctrl_swallow_status && timer::ticks() < status_deadline) {
            process_events();
            asm volatile("pause");
        }
        slot.ctrl_swallow_status = false;
    }

    const u8 code = slot.ctrl_code;
    const u32 residual = slot.ctrl_residual;
    slot.ctrl_pending = false;
    slot.ctrl_done = false;

    result.code = code;
    result.ok = code == CC_SUCCESS || code == CC_SHORT_PACKET;
    result.stall = code == CC_STALL;

    if (result.ok && direction_in && length != 0 && data != nullptr) {
        u16 actual = length;
        if (residual <= length) {
            actual = static_cast<u16>(length - residual);
        } else {
            actual = 0;
        }
        if (actual != 0) memcpy(data, payload->virt, actual);
    }

    if (!result.ok) {
        log::printf("[xhci] control %02x/%02x failed code=%u (slot %u)\n",
                    request_type, request, code, slot.slot);
        if (result.stall) reset_ep0(slot);
    }

    if (payload != nullptr) dma::free(payload);
    return result;
}

bool evaluate_ep0(SlotState& slot, u16 max_packet) {
    if (!slot.used || slot.input_context == nullptr ||
        slot.ep0_ring == nullptr) {
        return false;
    }
    // Evaluate Context rewrites the EP0 context from the input context.
    // Preserve the current dequeue pointer/cycle and all required fields
    // (EP type, CErr, Avg TRB length), not just MaxPacketSize.
    const u64 deq = slot.ep0_ring->dma_address +
                    static_cast<u64>(slot.ep0_enqueue) * sizeof(Trb);
    clear_context(slot.input_context, 33);
    set_input_control(slot.input_context, ADD_EP0, 0);
    fill_endpoint_context(slot.input_context, 1, EP_TYPE_CONTROL, max_packet,
                          0, deq, slot.ep0_cycle, 8, 0);

    Trb command;
    command.dw0 = static_cast<u32>(slot.input_context->dma_address);
    command.dw1 = static_cast<u32>(slot.input_context->dma_address >> 32);
    command.dw3 = (TRB_EVALUATE_CONTEXT << 10) |
                  (static_cast<u32>(slot.slot) << 24);
    CommandCompletion result = execute_command(command);
    if (!result.ok) {
        log::printf("[xhci] evaluate context failed code=%u (slot %u)\n",
                    result.code, slot.slot);
        return false;
    }
    slot.ep0_max_packet = max_packet;
    return true;
}

// ---------------------------------------------------------------------------
// Interrupt endpoints
// ---------------------------------------------------------------------------

u8 endpoint_dci(u8 address) {
    const u8 number = static_cast<u8>(address & 0x0Fu);
    const u8 direction = (address & 0x80u) != 0 ? 1u : 0u;
    return static_cast<u8>(number * 2u + direction);
}

u8 interrupt_interval(u8 base_interval, usb::Speed speed) {
    u8 interval = base_interval == 0 ? 1 : base_interval;
    if (speed == usb::Speed::High || speed == usb::Speed::Super) {
        if (interval > 16) interval = 16;
        return static_cast<u8>(interval - 1u);
    }
    // Full/low speed: ceil(log2(interval)) + 2.
    u8 log = 0;
    u8 value = 1;
    while (value < interval && value < 128) {
        value = static_cast<u8>(value << 1);
        ++log;
    }
    return static_cast<u8>(log + 2u);
}

bool configure_interrupt_endpoint(SlotState& slot, const usb::Endpoint& ep) {
    if (!slot.used || slot.input_context == nullptr) return false;
    if ((ep.address & 0x80u) == 0) {
        log::printf("[xhci] only interrupt-IN endpoints are supported\n");
        return false;
    }
    const u8 dci = endpoint_dci(ep.address);
    if (dci == 0 || dci > 30) {
        log::printf("[xhci] invalid endpoint address 0x%02x\n", ep.address);
        return false;
    }
    if (slot.intr_configured) {
        return slot.intr_dci == dci;
    }

    dma::Buffer* ring = runtime_alloc(EP_RING_TRBS * sizeof(Trb));
    if (ring == nullptr) return false;
    init_ring(ring, EP_RING_TRBS);

    const u16 max_packet = ep.max_packet == 0 ? 8 : ep.max_packet;
    const u8 interval = interrupt_interval(
        ep.interval == 0 ? 1 : ep.interval, slot.speed);

    clear_context(slot.input_context, 33);
    set_input_control(slot.input_context, ADD_SLOT | (1u << dci), 0);
    fill_slot_context(slot.input_context, static_cast<u8>(slot.port + 1u),
                      slot.speed_code, dci);
    fill_endpoint_context(slot.input_context, dci, EP_TYPE_INTERRUPT_IN,
                          max_packet, interval, ring->dma_address, 1,
                          max_packet, max_packet);

    Trb command;
    command.dw0 = static_cast<u32>(slot.input_context->dma_address);
    command.dw1 = static_cast<u32>(slot.input_context->dma_address >> 32);
    command.dw3 = (TRB_CONFIGURE_ENDPOINT << 10) |
                  (static_cast<u32>(slot.slot) << 24);
    CommandCompletion result = execute_command(command);
    if (!result.ok) {
        log::printf("[xhci] configure endpoint failed code=%u (slot %u)\n",
                    result.code, slot.slot);
        dma::free(ring);
        return false;
    }

    slot.intr_configured = true;
    slot.intr_dci = dci;
    slot.intr_endpoint = ep.address;
    slot.intr_max_packet = max_packet;
    slot.intr_ring = ring;
    slot.intr_enqueue = 0;
    slot.intr_cycle = 1;
    slot.intr_pending = false;
    slot.intr_trb_phys = 0;
    slot.intr_transfer = nullptr;
    slot.intr_errors = 0;
    return true;
}

bool arm_interrupt(SlotState& slot, usb::Transfer* transfer, u16 length) {
    if (!slot.intr_configured || slot.intr_ring == nullptr ||
        transfer == nullptr || transfer->dma == nullptr || length == 0) {
        return false;
    }

    Trb trb;
    trb.dw0 = static_cast<u32>(transfer->dma->dma_address);
    trb.dw1 = static_cast<u32>(transfer->dma->dma_address >> 32);
    trb.dw2 = static_cast<u32>(length);
    trb.dw3 = (TRB_NORMAL << 10) | (1u << 5) /* IOC */ | (1u << 2) /* ISP */;

    u64 phys = 0;
    if (!ring_enqueue(slot.intr_ring, EP_RING_TRBS, slot.intr_enqueue,
                      slot.intr_cycle, trb, phys)) {
        return false;
    }
    slot.intr_trb_phys = phys;
    slot.intr_transfer = transfer;
    slot.intr_len = length;
    slot.intr_pending = true;
    asm volatile("mfence" ::: "memory");
    ring_doorbell(slot.slot, slot.intr_dci);
    return true;
}

// ---------------------------------------------------------------------------
// Ports
// ---------------------------------------------------------------------------

void clear_port_changes(u8 port) {
    const u32 status = portsc_read(port);
    u32 value = status & ~(PORT_PED | PORT_PR | PORT_LWS | PORT_CHANGE);
    value |= status & PORT_CHANGE;
    portsc_write(port, value);
    portsc_read(port);
}

void power_ports() {
    if (!g_controller.caps.ppc) return;
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        const u32 status = portsc_read(port);
        u32 value = status & ~(PORT_PED | PORT_PR | PORT_LWS | PORT_CHANGE);
        value |= PORT_PP;
        value |= status & PORT_CHANGE;
        portsc_write(port, value);
        portsc_read(port);
    }
    const u64 hz = timer::frequency();
    const u64 deadline =
        timer::ticks() + (hz == 0 ? 1ull : hz) * 20ull / 1000ull + 1ull;
    while (timer::ticks() < deadline) asm volatile("pause");
}

u8 speed_code_for(u8 port) {
    return static_cast<u8>((portsc_read(port) & PORT_SPEED_MASK) >>
                           PORT_SPEED_SHIFT);
}

usb::Speed usb_speed_from_code(u8 code) {
    switch (code) {
    case 1: return usb::Speed::Full;
    case 2: return usb::Speed::Low;
    case 3: return usb::Speed::High;
    case 4: return usb::Speed::Super;
    default: return usb::Speed::Full;
    }
}

const char* speed_label_from_code(u8 code) {
    switch (code) {
    case 1: return "full";
    case 2: return "low";
    case 3: return "high";
    case 4: return "super";
    default: return "unknown";
    }
}

u16 default_ep0_packet(usb::Speed speed) {
    switch (speed) {
    case usb::Speed::Low: return 8;
    // Use the maximum legal FS packet size initially. The first 8-byte
    // descriptor read reveals the real bMaxPacketSize0 and we shrink it via
    // Evaluate Context; starting too small causes babble (code 3) on real HW.
    case usb::Speed::Full: return 64;
    case usb::Speed::High: return 64;
    case usb::Speed::Super: return 512;
    }
    return 8;
}

// ---------------------------------------------------------------------------
// Bring-up / teardown
// ---------------------------------------------------------------------------

bool legacy_handoff() {
    u32 offset = 0;
    const u32 ecp =
        (g_controller.caps.hccparams1 >> HCC_XECP_SHIFT) & HCC_XECP_MASK;
    if (!find_legacy_cap(ecp, offset)) return true;

    g_controller.caps.legacy_supported = true;
    u32 legsup = mmio_read(offset);
    g_controller.caps.bios_owned = (legsup & LEGACY_BIOS_OWNED) != 0;

    if (g_controller.caps.bios_owned) {
        mmio_write(offset, legsup | LEGACY_OS_OWNED);
        const u64 deadline = deadline_after_ms(1000);
        while (timer::ticks() < deadline) {
            if ((mmio_read(offset) & LEGACY_BIOS_OWNED) == 0) break;
            asm volatile("pause");
        }
        if ((mmio_read(offset) & LEGACY_BIOS_OWNED) != 0) {
            log::printf("[xhci] BIOS did not release USB ownership\n");
        }
    }

    legsup = mmio_read(offset);
    g_controller.caps.os_owned = (legsup & LEGACY_OS_OWNED) != 0;
    // Disable all legacy SMI enables and write 1 to the status bits to
    // clear them. The enables are bits 0, 4, 13-16; the RW1C status bits
    // are 28-30.
    const u32 control = (1u << 28) | (1u << 29) | (1u << 30);
    mmio_write(offset + 4, control);
    (void)mmio_read(offset + 4);
    g_controller.legacy_handoff = true;
    return true;
}

bool reset_controller() {
    const u32 command = op_read(OP_USBCMD);
    if ((command & CMD_RS) != 0) {
        op_write(OP_USBCMD, command & ~CMD_RS);
        if (!wait_register(OP_USBSTS, STS_HCH, true, 200)) {
            log::printf("[xhci] controller did not halt\n");
        }
    }

    op_write(OP_USBCMD, CMD_HCRST);
    if (!wait_register(OP_USBCMD, CMD_HCRST, false, RESET_TIMEOUT_MS)) {
        log::printf("[xhci] reset did not self-clear\n");
        return false;
    }
    if (!wait_register(OP_USBSTS, STS_CNR, false, RESET_TIMEOUT_MS)) {
        log::printf("[xhci] controller stayed not-ready after reset\n");
        return false;
    }
    op_write(OP_USBSTS, STS_CLEAR);
    return true;
}

void release_runtime() {
    if (g_command_ring != nullptr) {
        dma::free(g_command_ring);
        g_command_ring = nullptr;
    }
    if (g_event_ring != nullptr) {
        dma::free(g_event_ring);
        g_event_ring = nullptr;
    }
    if (g_erst != nullptr) {
        dma::free(g_erst);
        g_erst = nullptr;
    }
    g_command_enqueue = 0;
    g_command_cycle = 1;
    g_event_dequeue = 0;
    g_event_cycle = 1;
    g_command_completion = CommandCompletion{};
    g_unknown_events = 0;
}

bool prepare_runtime() {
    release_runtime();
    g_command_ring = runtime_alloc(COMMAND_RING_TRBS * sizeof(Trb));
    g_event_ring = runtime_alloc(EVENT_RING_TRBS * sizeof(Trb));
    g_erst = runtime_alloc(16);
    if (g_command_ring == nullptr || g_event_ring == nullptr ||
        g_erst == nullptr) {
        log::printf("[xhci] runtime ring allocation failed\n");
        release_runtime();
        return false;
    }
    init_ring(g_command_ring, COMMAND_RING_TRBS);

    const u64 event_phys = g_event_ring->dma_address;
    auto* erst = static_cast<volatile u32*>(g_erst->virt);
    erst[0] = static_cast<u32>(event_phys);
    erst[1] = static_cast<u32>(event_phys >> 32);
    erst[2] = static_cast<u32>(EVENT_RING_TRBS);
    erst[3] = 0;
    asm volatile("mfence" ::: "memory");

    g_command_enqueue = 0;
    g_command_cycle = 1;
    g_event_dequeue = 0;
    g_event_cycle = 1;
    return true;
}

bool start_controller() {
    const u64 dcbaa = g_controller.dma.dcbaa_phys;
    op_write(OP_DCBAAP, static_cast<u32>(dcbaa));
    op_write(OP_DCBAAP + 4, static_cast<u32>(dcbaa >> 32));

    const u32 max_slots =
        g_controller.caps.max_slots > MAX_SLOTS ? MAX_SLOTS
                                                : g_controller.caps.max_slots;
    op_write(OP_CONFIG, max_slots);

    // CRCR is a 64-bit register: write the low dword (including RCS) first,
    // then the high dword. Controllers latch the full base on the high write.
    const u64 command_ring = g_command_ring->dma_address;
    op_write(OP_CRCR, static_cast<u32>(command_ring & 0xFFFFFFC0ull) | 1u);
    op_write(OP_CRCR + 4, static_cast<u32>(command_ring >> 32));

    // Interrupter 0: segment table size, segment table base, then the event
    // ring dequeue pointer (the architectural programming order).
    rt_write(INT_ERSTSZ, 1);
    // ERSTBA is latched by the high-dword write, so write the low dword
    // (base address) first.
    const u64 erst = g_erst->dma_address;
    rt_write(INT_ERSTBA, static_cast<u32>(erst & 0xFFFFFFC0ull));
    rt_write(INT_ERSTBA + 4, static_cast<u32>(erst >> 32));
    const u64 event_ring = g_event_ring->dma_address;
    rt_write(INT_ERDP + 4, static_cast<u32>(event_ring >> 32));
    rt_write(INT_ERDP, static_cast<u32>(event_ring & 0xFFFFFFF0ull));
    // Polling mode: no interrupt generation, but clear any stale IP bit.
    rt_write(INT_IMAN, 1);

    op_write(OP_USBCMD, CMD_RS);
    if (!wait_register(OP_USBSTS, STS_HCH, false, 500)) {
        log::printf("[xhci] controller did not start\n");
        return false;
    }
    log::printf("[xhci] post-start usbsts=0x%08x\n", op_read(OP_USBSTS));
    g_controller.started = true;
    return true;
}

void stop_hardware() {
    if (g_controller.mmio != nullptr && g_controller.caps.rtsoff != 0) {
        rt_write(INT_IMAN, 1);
    }
    if (g_controller.mmio != nullptr && g_controller.caps.caplength != 0) {
        const u32 command = op_read(OP_USBCMD);
        if ((command & CMD_RS) != 0) {
            op_write(OP_USBCMD, command & ~CMD_RS);
            (void)wait_register(OP_USBSTS, STS_HCH, true, 200);
        }
    }
    g_controller.started = false;
}

// ---------------------------------------------------------------------------
// Probe
// ---------------------------------------------------------------------------

// Defined with the transfer-core bridge at the end of this file. The HCD ops
// table is published during probe(), before those definitions appear.
bool xhci_hcd_submit(usb::Transfer* transfer);
void xhci_hcd_poll(usb::Transfer* transfer);
bool xhci_hcd_cancel(usb::Transfer* transfer);
void assign_controller_ops();

bool xhci_probe(device::Device& dev) {
    if (g_detected) return false; // one controller for now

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
        log::printf("[xhci] %s: BAR0 is not usable MMIO\n", dev.name);
        return false;
    }
    if (bar_size < 0x40 || bar_size > 64u * 1024u * 1024u) {
        log::printf("[xhci] %s: implausible BAR0 size 0x%llx\n", dev.name,
                    static_cast<unsigned long long>(bar_size));
        return false;
    }
    if (!bar_range_valid(bar_phys, bar_size)) {
        log::printf("[xhci] BAR range overflow: 0x%llx + 0x%llx\n",
                    static_cast<unsigned long long>(bar_phys),
                    static_cast<unsigned long long>(bar_size));
        return false;
    }

    log::printf("[xhci] %s: controller at 0x%llx (BAR 0x%llx)\n", dev.name,
                static_cast<unsigned long long>(bar_phys),
                static_cast<unsigned long long>(bar_size));

    const u16 command = pci::config_read16(dev.bus_num, dev.slot, dev.func, 4);
    pci::config_write16(dev.bus_num, dev.slot, dev.func, 4,
                        static_cast<u16>(command | 0x0006)); // memory + BM

    paging::map_device(bar_phys, static_cast<usize>(bar_size));
    const u64 bar_end = bar_phys + bar_size - 1u;
    if (!paging::is_mapped(bar_phys) || !paging::is_mapped(bar_end)) {
        log::printf("[xhci] cannot map MMIO at 0x%llx..0x%llx\n",
                    static_cast<unsigned long long>(bar_phys),
                    static_cast<unsigned long long>(bar_end));
        return false;
    }

    g_controller = usb::xhci::Controller{};
    g_controller.bus = dev.bus_num;
    g_controller.slot = dev.slot;
    g_controller.func = dev.func;
    g_controller.mmio_phys = bar_phys;
    g_controller.mmio_size = static_cast<usize>(bar_size);
    g_controller.mmio = reinterpret_cast<void*>(bar_phys);
    for (usize i = 0; dev.name[i] != '\0' && i < sizeof(g_controller.name) - 1;
         ++i) {
        g_controller.name[i] = dev.name[i];
    }

    if (!audit_capabilities(g_controller.caps)) return false;
    g_controller.context_size = g_controller.caps.context_size;
    g_controller.num_ports = static_cast<u8>(
        g_controller.caps.max_ports > MAX_PORTS ? MAX_PORTS
                                                : g_controller.caps.max_ports);
    if (g_controller.num_ports == 0) return false;

    if (!prepare_dma(g_controller.caps)) {
        log::printf("[xhci] DMA context preparation failed\n");
        release_dma(g_controller.dma);
        return false;
    }

    legacy_handoff();

    if (!reset_controller()) {
        release_dma(g_controller.dma);
        return false;
    }

    if ((op_read(OP_PAGESIZE) & 1u) == 0) {
        log::printf("[xhci] controller does not support 4K pages\n");
        release_dma(g_controller.dma);
        return false;
    }

    if (!prepare_runtime() || !start_controller()) {
        stop_hardware();
        release_runtime();
        release_dma(g_controller.dma);
        return false;
    }

    power_ports();

    g_usb = usb::Controller{};
    g_usb.type = usb::Controller::Type::XHCI;
    g_usb.mmio_phys = g_controller.mmio_phys;
    g_usb.mmio = g_controller.mmio;
    g_usb.num_ports = g_controller.num_ports;
    g_usb.running = true;
    assign_controller_ops();
    static const usb::HcdOps hcd_ops = {&xhci_hcd_submit, &xhci_hcd_poll,
                                        &xhci_hcd_cancel};
    // xHCI has priority over legacy EHCI/UHCI companions.
    usb::register_hcd(&hcd_ops, 2);

    g_detected = true;
    g_controller.initialized = true;
    log::printf("[xhci] %s ready at 0x%llx ports=%u slots=%u ctx=%u "
                "ac64=%s ppc=%s legacy=%s\n",
                g_controller.name,
                static_cast<unsigned long long>(g_controller.mmio_phys),
                g_controller.num_ports, g_controller.caps.max_slots,
                g_controller.context_size,
                g_controller.caps.ac64 ? "yes" : "no",
                g_controller.caps.ppc ? "yes" : "no",
                g_controller.caps.legacy_supported ? "yes" : "no");
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        const u32 status = portsc_read(port);
        if ((status & PORT_CCS) != 0) {
            log::printf("[xhci] port %u: connected=yes enabled=%s speed=%s\n",
                        static_cast<unsigned>(port),
                        (status & PORT_PED) != 0 ? "yes" : "no",
                        speed_label_from_code(speed_code_for(port)));
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

const Controller* controller() { return g_detected ? &g_controller : nullptr; }

const DmaContext* dma_context() {
    return g_detected && g_controller.dma.ready ? &g_controller.dma : nullptr;
}

const usb::Controller* usb_controller() {
    return g_detected && g_controller.started ? &g_usb : nullptr;
}

bool stop() {
    stop_hardware();
    release_runtime();
    release_all_slots();
    release_dma(g_controller.dma);
    g_usb = usb::Controller{};
    g_controller.initialized = false;
    g_controller.started = false;
    g_detected = false;
    g_controller.ports_enabled = 0;
    g_controller.slots_enabled = 0;
    return true;
}

// Returns every active slot to the controller. Used by the enumerator before a
// rescan so already-addressed ports can be addressed again.
void release_devices() {
    for (u8 i = 0; i < MAX_SLOTS; ++i) {
        if (!g_slots[i].used) continue;
        disable_slot(g_slots[i].slot);
        clear_dcbaa(g_slots[i].slot);
        release_slot(g_slots[i]);
    }
    g_controller.slots_enabled = 0;
}

u8 port_count() { return g_controller.num_ports; }

bool port_connected(u8 port) {
    if (port >= g_controller.num_ports) return false;
    return (portsc_read(port) & PORT_CCS) != 0;
}

bool port_enabled(u8 port) {
    if (port >= g_controller.num_ports) return false;
    return (portsc_read(port) & PORT_PED) != 0;
}

const char* port_speed_label(u8 port) {
    if (port >= g_controller.num_ports) return "unknown";
    return speed_label_from_code(speed_code_for(port));
}

usb::Speed port_speed(u8 port) {
    if (port >= g_controller.num_ports) return usb::Speed::Full;
    return usb_speed_from_code(speed_code_for(port));
}

bool reset_port(u8 port) {
    if (!g_controller.started || port >= g_controller.num_ports) return false;

    u32 status = portsc_read(port);
    if ((status & PORT_CCS) == 0) return false;

    clear_port_changes(port);
    if (g_controller.caps.ppc && (status & PORT_PP) == 0) {
        u32 value = status & ~(PORT_PED | PORT_PR | PORT_LWS | PORT_CHANGE);
        value |= PORT_PP;
        portsc_write(port, value);
        portsc_read(port);
        const u64 hz = timer::frequency();
        const u64 deadline =
            timer::ticks() + (hz == 0 ? 1ull : hz) * 20ull / 1000ull + 1ull;
        while (timer::ticks() < deadline) asm volatile("pause");
        status = portsc_read(port);
    }

    if ((status & PORT_PR) != 0) {
        const u64 deadline = deadline_after_ms(RESET_TIMEOUT_MS);
        while (timer::ticks() < deadline) {
            status = portsc_read(port);
            if ((status & PORT_PR) == 0) break;
            asm volatile("pause");
        }
    }

    status = portsc_read(port);
    u32 value = status & ~(PORT_PED | PORT_PR | PORT_LWS | PORT_CHANGE);
    value |= PORT_PR;
    portsc_write(port, value);
    portsc_read(port);

    const u64 deadline = deadline_after_ms(RESET_TIMEOUT_MS);
    bool completed = false;
    while (timer::ticks() < deadline) {
        status = portsc_read(port);
        if ((status & PORT_PR) == 0 && (status & PORT_PRC) != 0) {
            completed = true;
            break;
        }
        asm volatile("pause");
    }

    clear_port_changes(port);
    status = portsc_read(port);
    if (!completed) {
        log::printf("[xhci] port %u reset timed out (portsc=0x%08x)\n",
                    static_cast<unsigned>(port), status);
        return false;
    }

    // TRSTRCY: allow the port to finish recovery before Address Device.
    // Bay Trail and some hub chains need longer than the USB 2.0 minimum.
    const u64 recovery_deadline = deadline_after_ms(PORT_RECOVERY_MS);
    while (timer::ticks() < recovery_deadline) asm volatile("pause");
    status = portsc_read(port);
    if ((status & PORT_CCS) == 0 || (status & PORT_PED) == 0) {
        log::printf("[xhci] port %u not ready after reset (portsc=0x%08x)\n",
                    static_cast<unsigned>(port), status);
        return false;
    }
    return true;
}

bool begin_device(u8 port, usb::Device& device) {
    if (!g_controller.started || port >= g_controller.num_ports) return false;
    if (!port_connected(port)) return false;

    // Do not issue Address Device to a port that dropped out of the enabled
    // state after reset (link bounce / disconnect during recovery).
    const u32 port_status = portsc_read(port);
    if ((port_status & PORT_CCS) == 0 || (port_status & PORT_PED) == 0) {
        log::printf("[xhci] port %u not ready for address (portsc=0x%08x)\n",
                    static_cast<unsigned>(port), port_status);
        return false;
    }

    const u8 speed_code = speed_code_for(port);
    const usb::Speed speed = usb_speed_from_code(speed_code);
    const u16 max_packet = default_ep0_packet(speed);

    Trb enable;
    enable.dw3 = TRB_ENABLE_SLOT << 10;
    CommandCompletion enable_result = execute_command(enable);
    if (!enable_result.ok || enable_result.slot == 0) {
        log::printf("[xhci] enable slot failed code=%u\n", enable_result.code);
        return false;
    }
    const u8 slot_id = enable_result.slot;
    if (slot_id > MAX_SLOTS) {
        log::printf("[xhci] slot %u exceeds driver limit %u\n", slot_id,
                    MAX_SLOTS);
        disable_slot(slot_id);
        return false;
    }

    SlotState& slot = g_slots[slot_id - 1];
    release_slot(slot);
    clear_dcbaa(slot_id);
    slot.input_context = runtime_alloc(
        static_cast<usize>(context_bytes()) * 33u);
    slot.device_context = runtime_alloc(
        static_cast<usize>(context_bytes()) * 32u);
    slot.ep0_ring = runtime_alloc(EP_RING_TRBS * sizeof(Trb));
    if (slot.input_context == nullptr || slot.device_context == nullptr ||
        slot.ep0_ring == nullptr) {
        clear_dcbaa(slot_id);
        release_slot(slot);
        disable_slot(slot_id);
        log::printf("[xhci] slot %u allocation failed\n", slot_id);
        return false;
    }
    init_ring(slot.ep0_ring, EP_RING_TRBS);

    clear_context(slot.input_context, 33);
    set_input_control(slot.input_context, ADD_SLOT | ADD_EP0, 0);
    fill_slot_context(slot.input_context, static_cast<u8>(port + 1u),
                      speed_code, 1);
    fill_endpoint_context(slot.input_context, 1, EP_TYPE_CONTROL, max_packet, 0,
                          slot.ep0_ring->dma_address, 1, 8, 0);

    auto* dcbaa = static_cast<volatile u64*>(g_controller.dma.dcbaa->virt);
    dcbaa[slot_id] = slot.device_context->dma_address;
    asm volatile("mfence" ::: "memory");

    // Two-step Address Device (Intel/Bay Trail stability): BSR=1 initializes
    // the slot/context without touching the bus; BSR=0 then performs the
    // actual SET_ADDRESS transaction.
    Trb address_bsr;
    address_bsr.dw0 = static_cast<u32>(slot.input_context->dma_address);
    address_bsr.dw1 = static_cast<u32>(slot.input_context->dma_address >> 32);
    address_bsr.dw3 = (TRB_ADDRESS_DEVICE << 10) | (1u << 9) /* BSR */ |
                      (static_cast<u32>(slot_id) << 24);
    CommandCompletion bsr_result = execute_command(address_bsr);
    if (!bsr_result.ok) {
        log::printf("[xhci] address device (BSR) failed code=%u (slot %u)\n",
                    bsr_result.code, slot_id);
        clear_dcbaa(slot_id);
        release_slot(slot);
        disable_slot(slot_id);
        return false;
    }

    // Give the controller a moment to settle the Default-state context before
    // the bus-visible Address Device step (helps on low-speed/Bay Trail ports).
    const u64 bsr_settle = deadline_after_ms(PORT_RECOVERY_MS);
    while (timer::ticks() < bsr_settle) asm volatile("pause");

    Trb address;
    address.dw0 = static_cast<u32>(slot.input_context->dma_address);
    address.dw1 = static_cast<u32>(slot.input_context->dma_address >> 32);
    address.dw3 = (TRB_ADDRESS_DEVICE << 10) |
                  (static_cast<u32>(slot_id) << 24);
    CommandCompletion address_result = execute_command(address);
    if (!address_result.ok) {
        log::printf("[xhci] address device failed code=%u (slot %u)\n",
                    address_result.code, slot_id);
        clear_dcbaa(slot_id);
        release_slot(slot);
        disable_slot(slot_id);
        return false;
    }

    u8 assigned = static_cast<u8>(ctx_read(slot.device_context, 0, 3) & 0xFFu);
    if (assigned == 0) assigned = slot_id;

    slot.used = true;
    slot.slot = slot_id;
    slot.port = port;
    slot.speed_code = speed_code;
    slot.speed = speed;
    slot.ep0_max_packet = max_packet;
    slot.ep0_enqueue = 0;
    slot.ep0_cycle = 1;

    device.address = assigned;
    device.speed = speed;
    device.max_packet0 = max_packet;
    g_controller.slots_enabled = static_cast<u8>(
        g_controller.slots_enabled + 1u >= MAX_SLOTS
            ? MAX_SLOTS
            : g_controller.slots_enabled + 1u);

    log::printf("[xhci] port %u: slot %u address %u speed=%s mps0=%u\n",
                static_cast<unsigned>(port), slot_id, assigned,
                speed_label_from_code(speed_code), max_packet);
    return true;
}

void print() {
    if (!g_detected) {
        log::printf("xhci: no xHCI controller\n");
        return;
    }
    const auto& c = g_controller;
    const auto& cap = c.caps;
    log::printf("xhci: %s at 0x%llx (size=0x%llx)\n", c.name,
                static_cast<unsigned long long>(c.mmio_phys),
                static_cast<unsigned long long>(c.mmio_size));
    log::printf("  version=0x%04x caplength=0x%x state=%s context=%u\n",
                cap.hciversion, cap.caplength,
                c.started ? "running" : "stopped", c.context_size);
    log::printf("  slots=%u intrs=%u ports=%u scratchpad=%u pages=%u\n",
                cap.max_slots, cap.max_interrupters, cap.max_ports,
                cap.max_scratchpad,
                static_cast<unsigned>(c.dma.page_count));
    log::printf("  dboff=0x%x rtsoff=0x%x ac64=%s csz=%s ppc=%s "
                "hccparams2=%s\n",
                cap.dboff, cap.rtsoff, cap.ac64 ? "yes" : "no",
                cap.csz ? "yes" : "no", cap.ppc ? "yes" : "no",
                cap.hccparams2_available ? "yes" : "no");
    log::printf("  legacy=%s bios_owned=%s os_owned=%s\n",
                cap.legacy_supported ? "yes" : "no",
                cap.bios_owned ? "yes" : "no",
                cap.os_owned ? "yes" : "no");
    log::printf("  DMA: dcbaa=0x%llx scratchpad=0x%llx align=%llu "
                "maxaddr=0x%llx\n",
                static_cast<unsigned long long>(c.dma.dcbaa_phys),
                static_cast<unsigned long long>(c.dma.scratchpad_phys),
                static_cast<unsigned long long>(c.dma.alignment),
                static_cast<unsigned long long>(c.dma.max_address));
    log::printf("  slots enabled=%u, ports enabled=%u\n",
                static_cast<unsigned>(c.slots_enabled),
                static_cast<unsigned>(c.ports_enabled));
}

void dump_ports() {
    if (!g_detected) {
        log::printf("xhci: no xHCI controller\n");
        return;
    }
    for (u8 port = 0; port < g_controller.num_ports; ++port) {
        const u32 status = portsc_read(port);
        log::printf("[xhci] port %u: connected=%s enabled=%s speed=%s "
                    "portsc=0x%08x\n",
                    static_cast<unsigned>(port),
                    (status & PORT_CCS) != 0 ? "yes" : "no",
                    (status & PORT_PED) != 0 ? "yes" : "no",
                    speed_label_from_code(speed_code_for(port)), status);
    }
}

// ---------------------------------------------------------------------------
// Transfer core bridge
// ---------------------------------------------------------------------------

namespace {

bool xhci_control_op(usb::Controller&, usb::Device& device, u8 request_type,
                     u8 request, u16 value, u16 index, void* data,
                     u16 length) {
    SlotState* slot = find_slot(device);
    if (slot == nullptr) {
        log::printf("[xhci] control: no slot for address %u\n",
                    device.address);
        return false;
    }
    ControlResult result =
        control_transfer(*slot, request_type, request, value, index, data,
                         length);
    if (!result.ok && result.code == 0) {
        // A timed-out control transfer already triggered reset_ep0() and a
        // fresh dequeue pointer.  One retry recovers slow real devices and
        // late event-ring completions without looping forever on a stall.
        log::printf("[xhci] control %02x/%02x retrying on slot %u\n",
                    request_type, request, slot->slot);
        result = control_transfer(*slot, request_type, request, value, index,
                                  data, length);
    }
    return result.ok;
}

bool xhci_get_descriptor_op(usb::Controller& hc, usb::Device& device,
                            u8 type, u8 index, void* data, u16 length) {
    return xhci_control_op(hc, device, 0x80, 0x06,
                           static_cast<u16>((type << 8) | index), 0, data,
                           length);
}

bool xhci_set_address_op(usb::Controller&, usb::Device& device, u8) {
    SlotState* slot = find_slot(device);
    if (slot == nullptr) return false;
    // xHCI already addressed the device in begin_device(); the hardware
    // address is the slot ID. The generic enumerator's requested address is
    // intentionally ignored.
    device.address = slot->slot;
    if (device.max_packet0 != 0 &&
        device.max_packet0 != slot->ep0_max_packet &&
        (device.speed == usb::Speed::Full ||
         device.speed == usb::Speed::Low)) {
        if (!evaluate_ep0(*slot, device.max_packet0)) return false;
    }
    return true;
}

bool xhci_set_configuration_op(usb::Controller& hc, usb::Device& device,
                               u8 configuration) {
    if (!xhci_control_op(hc, device, 0x00, 0x09, configuration, 0, nullptr,
                         0)) {
        return false;
    }
    device.configured = true;
    return true;
}

bool xhci_submit_interrupt_in_op(usb::Controller&, usb::Device&,
                                 usb::Endpoint&, void*, u16) {
    // The HID driver uses the controller-independent transfer core
    // (usb::transfer_submit) on xHCI; this legacy per-controller hook is
    // intentionally unsupported.
    return false;
}

bool xhci_poll_interrupt_op(usb::Controller&, usb::Endpoint&, void*, u16*) {
    return false;
}

bool xhci_hcd_submit(usb::Transfer* transfer) {
    if (transfer == nullptr || transfer->device == nullptr) return false;

    SlotState* slot = find_slot(*transfer->device);
    if (slot == nullptr) {
        log::printf("[xhci] transfer: no slot for address %u\n",
                    transfer->device->address);
        return false;
    }

    if (transfer->type == usb::TransferType::Control) {
        ControlResult result = control_transfer(
            *slot, transfer->request_type, transfer->request,
            transfer->value, transfer->index, transfer->user_data,
            transfer->length);
        transfer->actual = result.ok ? transfer->length : 0;
        transfer->state = result.ok
                              ? usb::TransferState::Completed
                              : (result.stall ? usb::TransferState::Stalled
                                              : usb::TransferState::Error);
        transfer->error_reason =
            result.ok ? usb::ErrorReason::None : error_from_code(result.code);
        return true;
    }

    if (transfer->type == usb::TransferType::Interrupt) {
        if (!configure_interrupt_endpoint(*slot, transfer->endpoint)) {
            return false;
        }
        if (!arm_interrupt(*slot, transfer, transfer->length)) {
            return false;
        }
        transfer->hcd = slot;
        return true;
    }
    return false;
}

void xhci_hcd_poll(usb::Transfer* transfer) {
    process_events();
    if (transfer == nullptr || transfer->type != usb::TransferType::Interrupt) {
        return;
    }
    auto* slot = static_cast<SlotState*>(transfer->hcd);
    if (slot == nullptr || !slot->used) {
        transfer->state = usb::TransferState::Error;
        transfer->error_reason = usb::ErrorReason::NoDevice;
        return;
    }
    if (!slot->intr_pending && slot->intr_transfer == transfer &&
        transfer->state == usb::TransferState::Active &&
        transfer->continuous) {
        if (!arm_interrupt(*slot, transfer, transfer->length)) {
            transfer->state = usb::TransferState::Error;
            transfer->error_reason = usb::ErrorReason::Invalid;
            slot->intr_transfer = nullptr;
        }
    }
}

bool xhci_hcd_cancel(usb::Transfer* transfer) {
    if (transfer == nullptr) return false;
    auto* slot = static_cast<SlotState*>(transfer->hcd);
    if (slot != nullptr && slot->intr_transfer == transfer) {
        slot->intr_pending = false;
        slot->intr_transfer = nullptr;
    }
    transfer->hcd = nullptr;
    return true;
}

void assign_controller_ops() {
    g_usb.control = &xhci_control_op;
    g_usb.get_descriptor = &xhci_get_descriptor_op;
    g_usb.set_address = &xhci_set_address_op;
    g_usb.set_configuration = &xhci_set_configuration_op;
    g_usb.submit_interrupt_in = &xhci_submit_interrupt_in_op;
    g_usb.poll_interrupt = &xhci_poll_interrupt_op;
}

} // namespace

bool probe(device::Device& dev) { return xhci_probe(dev); }

void register_driver() {
    // xHCI is USB base class 0x0c, subclass 0x03, prog-if 0x30. The
    // prog-if check in xhci_probe() keeps EHCI/UHCI functions untouched.
    static drivers::Driver driver = {"xhci", device::DeviceClass::Other,
                                     device::ANY_ID, device::ANY_ID,
                                     &probe};
    drivers::register_driver(driver);
}

bool selftest() {
    bool ok = true;

    // HCSPARAMS2: scratchpad count = High[25:21] << 5 | Low[31:27]; the
    // SPR bit (26) must not leak into the count.
    const u32 one_low = 1u << 27;
    const u32 one_high = 1u << 21;
    const u32 spr = 1u << 26;
    if (decode_scratchpad_count(0) != 0 ||
        decode_scratchpad_count(one_low) != 1 ||
        decode_scratchpad_count(one_high) != 32 ||
        decode_scratchpad_count(one_low | one_high) != 33 ||
        decode_scratchpad_count(one_low | one_high | spr) != 33) {
        log::printf("[xhci] selftest: HCSPARAMS2 decode FAILED\n");
        ok = false;
    }

    // HCCPARAMS2 is only readable when CAPLENGTH covers 0x1C and the
    // interface version is at least 1.00.
    if (!hccparams2_available(0x20, 0x0100) ||
        hccparams2_available(0x1C, 0x0100) ||
        hccparams2_available(0x20, 0x0096)) {
        log::printf("[xhci] selftest: HCCPARAMS2 gating FAILED\n");
        ok = false;
    }

    // BAR range arithmetic must reject 64-bit wraparound.
    if (!bar_range_valid(0x1000, 0x1000) ||
        bar_range_valid(0xFFFFFFFFFFFFFFF0ull, 0x20) ||
        bar_range_valid(0x1000, 0)) {
        log::printf("[xhci] selftest: BAR range check FAILED\n");
        ok = false;
    }

    log::printf("[xhci] selftest: %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

} // namespace xhci
} // namespace usb

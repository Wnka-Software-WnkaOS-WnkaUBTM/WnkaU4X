/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"
#include "drivers/usb.h"
#include "mm/dma.h"

// Controller-independent USB transfer core. It owns transfer lifetime,
// DMA buffers, timeouts, cancellation and callback delivery. Host controller
// drivers only provide hardware-specific submit/poll/cancel operations.
namespace usb {

enum class TransferType : u8 { Control, Bulk, Interrupt, Isochronous };
enum class TransferState : u8 {
    Free,
    Queued,
    Active,
    Completed,
    Stalled,
    Error,
    Cancelled,
    TimedOut,
};

const char* transfer_state_name(TransferState state);

enum class ErrorReason : u8 {
    None,
    Stall,
    Timeout,
    CRC,
    Babble,
    BufferError,
    BitStuff,
    Cancelled,
    NoDevice,
    Invalid,
};
const char* error_reason_name(ErrorReason reason);

struct Transfer {
    TransferState state = TransferState::Free;
    TransferType type = TransferType::Control;
    Device* device = nullptr;
    Endpoint endpoint;
    u8 request_type = 0;
    u8 request = 0;
    u16 value = 0;
    u16 index = 0;
    void* user_data = nullptr;   // caller buffer (kernel virtual)
    u16 length = 0;
    u16 actual = 0;
    ErrorReason error_reason = ErrorReason::None;
    // Continuous interrupt endpoints stay Active across reports. The HCD
    // increments `completions` for every delivered report; the core invokes
    // the callback once per increment without reaping the transfer.
    bool continuous = false;
    u32 completions = 0;
    u32 delivered = 0;
    u64 submitted = 0;
    u64 deadline = 0;            // absolute ticks, 0 = no timeout
    void (*callback)(Transfer*, void*) = nullptr;
    void* context = nullptr;
    dma::Buffer* dma = nullptr;  // owned by the core
    void* hcd = nullptr;         // opaque controller descriptor
    Transfer* next = nullptr;
};

// Host-controller operations. Registered once by the active HCD.
struct HcdOps {
    bool (*submit)(Transfer*);
    void (*poll)(Transfer*);
    bool (*cancel)(Transfer*);
};
// Controllers register their HCD operations once. A controller with a higher
// priority (xHCI = 2, EHCI/UHCI = 1) is not replaced by a later, lower-priority
// probe; this keeps xHCI as the preferred controller on laptops that expose
// both xHCI and legacy EHCI/UHCI companions.
void register_hcd(const HcdOps* ops, u8 priority = 1);
bool hcd_registered();

// Core lifetime management. All transfers come from a fixed pool.
constexpr usize MAX_TRANSFERS = 16;
void transfers_init();
Transfer* transfer_alloc();
void transfer_free(Transfer* transfer);

// Submits a transfer. timeout_ms == 0 means no timeout. Returns false if the
// transfer cannot be queued (invalid state, no HCD, allocation failure).
bool transfer_submit(Transfer* transfer, u32 timeout_ms);

// Cancels an active transfer. The callback is invoked with state Cancelled.
bool transfer_cancel(Transfer* transfer);

// Drives all active transfers: asks the HCD for progress, enforces timeouts,
// frees DMA buffers and dispatches callbacks exactly once.
void transfers_poll();

// Convenience synchronous control transfer. Uses the core and an internal
// callback; returns true only on Completed with no error.
bool control_sync(Device& device, u8 request_type, u8 request, u16 value,
                  u16 index, void* data, u16 length, u32 timeout_ms);

// Self-test: verifies state machine, timeout and cleanup without hardware.
bool transfer_selftest();

} // namespace usb
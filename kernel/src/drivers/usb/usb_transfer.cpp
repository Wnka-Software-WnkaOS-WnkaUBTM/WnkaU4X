/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb_transfer.h"
#include "core/log.h"
#include "core/string.h"

namespace {

usb::Transfer g_transfers[usb::MAX_TRANSFERS];
const usb::HcdOps* g_hcd = nullptr;
u8 g_hcd_priority = 0;
volatile u32 g_core_lock = 0;

void core_lock() {
    while (__sync_lock_test_and_set(&g_core_lock, 1u) != 0) {
        asm volatile("pause");
    }
}

void core_unlock() {
    __sync_lock_release(&g_core_lock);
}

struct CoreGuard {
    CoreGuard() { core_lock(); }
    ~CoreGuard() { core_unlock(); }
};

bool is_terminal(usb::TransferState state) {
    switch (state) {
        case usb::TransferState::Completed:
        case usb::TransferState::Stalled:
        case usb::TransferState::Error:
        case usb::TransferState::Cancelled:
        case usb::TransferState::TimedOut:
            return true;
        default:
            return false;
    }
}

void cleanup(usb::Transfer* transfer) {
    if (transfer->dma != nullptr) {
        dma::free(transfer->dma);
        transfer->dma = nullptr;
    }
    transfer->user_data = nullptr;
    transfer->hcd = nullptr;
    transfer->next = nullptr;
}

void sync_callback(usb::Transfer*, void*) {
    // Synchronous transfers are driven directly by control_sync().
}

} // namespace

namespace usb {

const char* transfer_state_name(TransferState state) {
    switch (state) {
        case TransferState::Free: return "free";
        case TransferState::Queued: return "queued";
        case TransferState::Active: return "active";
        case TransferState::Completed: return "completed";
        case TransferState::Stalled: return "stalled";
        case TransferState::Error: return "error";
        case TransferState::Cancelled: return "cancelled";
        case TransferState::TimedOut: return "timeout";
    }
    return "?";
}

const char* error_reason_name(ErrorReason reason) {
    switch (reason) {
        case ErrorReason::None: return "none";
        case ErrorReason::Stall: return "stall";
        case ErrorReason::Timeout: return "timeout";
        case ErrorReason::CRC: return "crc/timeout";
        case ErrorReason::Babble: return "babble";
        case ErrorReason::BufferError: return "buffer-error";
        case ErrorReason::BitStuff: return "bitstuff";
        case ErrorReason::Cancelled: return "cancelled";
        case ErrorReason::NoDevice: return "no-device";
        case ErrorReason::Invalid: return "invalid";
    }
    return "?";
}

void register_hcd(const HcdOps* ops, u8 priority) {
    if (ops == nullptr) return;
    if (g_hcd != nullptr && priority < g_hcd_priority) return;
    g_hcd = ops;
    g_hcd_priority = priority;
}

bool hcd_registered() { return g_hcd != nullptr; }

void transfers_init() {
    for (auto& transfer : g_transfers) {
        transfer = Transfer{};
    }
}

Transfer* transfer_alloc() {
    core_lock();
    Transfer* result = nullptr;
    for (auto& transfer : g_transfers) {
        if (transfer.state == TransferState::Free) {
            transfer = Transfer{};
            transfer.state = TransferState::Queued;
            result = &transfer;
            break;
        }
    }
    core_unlock();
    return result;
}

// Internal cancel; caller must hold g_core_lock.
bool cancel_locked(Transfer* transfer) {
    if (transfer == nullptr) return false;
    if (transfer->state != TransferState::Active &&
        transfer->state != TransferState::Queued) {
        return false;
    }
    if (g_hcd != nullptr && g_hcd->cancel != nullptr) {
        g_hcd->cancel(transfer);
    }
    const auto callback = transfer->callback;
    void* context = transfer->context;
    transfer->state = TransferState::Cancelled;
    transfer->error_reason = ErrorReason::Cancelled;
    cleanup(transfer);
    if (callback != nullptr) callback(transfer, context);
    return true;
}

void transfer_free(Transfer* transfer) {
    if (transfer == nullptr) return;
    core_lock();
    if (transfer->state == TransferState::Active ||
        transfer->state == TransferState::Queued) {
        cancel_locked(transfer);
    }
    cleanup(transfer);
    *transfer = Transfer{};
    core_unlock();
}

bool transfer_submit(Transfer* transfer, u32 timeout_ms) {
    CoreGuard guard;
    if (transfer == nullptr || g_hcd == nullptr) return false;
    if (transfer->state != TransferState::Queued) return false;
    if (transfer->length > 4096) return false;

    if (transfer->length != 0) {
        transfer->dma = dma::alloc(transfer->length, dma::UHCI);
        if (transfer->dma == nullptr) {
            transfer->state = TransferState::Error;
            return false;
        }
    }

    transfer->error_reason = usb::ErrorReason::None;
    transfer->completions = 0;
    transfer->delivered = 0;
    transfer->submitted = timer::ticks();
    transfer->deadline = timeout_ms == 0
        ? 0
        : transfer->submitted +
          static_cast<u64>(timer::frequency() == 0 ? 1 : timer::frequency()) *
              timeout_ms / 1000ull +
          1;

    if (!g_hcd->submit(transfer)) {
        cleanup(transfer);
        transfer->state = TransferState::Error;
        return false;
    }
    // The HCD may complete a synchronous transfer during submit().
    if (transfer->state == TransferState::Queued) {
        transfer->state = TransferState::Active;
    }
    return true;
}

bool transfer_cancel(Transfer* transfer) {
    core_lock();
    const bool result = cancel_locked(transfer);
    core_unlock();
    return result;
}

void transfers_poll() {
    CoreGuard guard;
    if (g_hcd == nullptr) return;
    for (auto& transfer : g_transfers) {
        if (transfer.state != TransferState::Active) continue;

        g_hcd->poll(&transfer);

        // Continuous endpoints stay Active; every completed report is
        // delivered to the callback without reaping the transfer.
        if (transfer.continuous &&
            transfer.completions > transfer.delivered) {
            const auto report_callback = transfer.callback;
            void* report_context = transfer.context;
            transfer.delivered = transfer.completions;
            if (report_callback != nullptr) {
                report_callback(&transfer, report_context);
            }
            continue;
        }

        const u64 now = timer::ticks();
        if (transfer.state == TransferState::Active &&
            transfer.deadline != 0 && now >= transfer.deadline) {
            transfer.state = TransferState::TimedOut;
            transfer.error_reason = ErrorReason::Timeout;
            if (g_hcd->cancel != nullptr) g_hcd->cancel(&transfer);
        }
        if (!is_terminal(transfer.state)) continue;

        // Let the HCD remove its schedule entry before the core frees DMA.
        if (transfer.hcd != nullptr && g_hcd->cancel != nullptr) {
            g_hcd->cancel(&transfer);
        }
        const auto callback = transfer.callback;
        void* context = transfer.context;
        dma::Buffer* dma_buffer = transfer.dma;
        transfer.dma = nullptr;
        if (callback != nullptr) callback(&transfer, context);
        if (dma_buffer != nullptr) dma::free(dma_buffer);
        transfer.hcd = nullptr;
        transfer.state = TransferState::Free;
    }
}

bool control_sync(Device& device, u8 request_type, u8 request, u16 value,
                  u16 index, void* data, u16 length, u32 timeout_ms) {
    Transfer* transfer = transfer_alloc();
    if (transfer == nullptr) return false;
    transfer->type = TransferType::Control;
    transfer->device = &device;
    transfer->request_type = request_type;
    transfer->request = request;
    transfer->value = value;
    transfer->index = index;
    transfer->user_data = data;
    transfer->length = length;
    transfer->callback = &sync_callback;

    if (!transfer_submit(transfer, timeout_ms)) {
        transfer->state = TransferState::Free;
        return false;
    }

    const u64 deadline = transfer->deadline == 0
        ? transfer->submitted + timer::frequency() * 2ull
        : transfer->deadline;
    while (transfer->state == TransferState::Active &&
           timer::ticks() < deadline) {
        transfers_poll();
        asm volatile("pause");
    }
    const bool ok = transfer->state == TransferState::Completed;
    if (transfer->state != TransferState::Free) {
        transfer_free(transfer);
    }
    return ok;
}

bool transfer_selftest() {
    // Pool and lifecycle test. Hardware-dependent paths are exercised by
    // the UHCI enumeration and HID tests, not by this unit check.
    Transfer* first = transfer_alloc();
    Transfer* second = transfer_alloc();
    bool ok = first != nullptr && second != nullptr && first != second &&
              first->state == TransferState::Queued;
    if (!ok) {
        log::printf("[usb-transfer] pool allocation FAILED\n");
        return false;
    }
    transfer_free(first);
    transfer_free(second);
    Transfer* reused = transfer_alloc();
    ok = reused == first;
    log::printf("[usb-transfer] pool reuse %s, state names %s/%s\n",
                ok ? "ok" : "FAILED",
                transfer_state_name(TransferState::Active),
                transfer_state_name(TransferState::TimedOut));
    if (reused != nullptr) transfer_free(reused);
    return ok;
}

} // namespace usb
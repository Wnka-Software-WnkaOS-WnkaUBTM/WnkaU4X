/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb_hid.h"
#include "arch/arch.h"
#include "core/log.h"
#include "core/string.h"
#include "drivers/usb_transfer.h"
#include "sys/input.h"

namespace {

usb::hid::Report g_reports[4];
bool g_report_used[4] = {};

bool has_report(const usb::Device& device) {
    for (const auto& report : g_reports) {
        if (report.device == &device) return true;
    }
    return false;
}

} // namespace

namespace usb {
namespace hid {

void report_callback(usb::Transfer* transfer, void* context) {
    auto* report = static_cast<Report*>(context);
    // Continuous transfers stay Active; a positive actual length signals a
    // completed report.
    if (transfer->actual == 0) return;
    const u16 bytes = transfer->actual <= 8 ? transfer->actual : 8;
    memcpy(report->bytes, transfer->user_data, bytes);
    report->length = bytes;
    report->completed = true;
}

bool submit_report(Device& device, Endpoint& endpoint, Report& report) {
    usb::Transfer* transfer = usb::transfer_alloc();
    if (transfer == nullptr) return false;
    transfer->type = usb::TransferType::Interrupt;
    transfer->continuous = true;
    transfer->device = &device;
    transfer->endpoint = endpoint;
    transfer->user_data = report.bytes;
    transfer->length = report.length;
    transfer->callback = &report_callback;
    transfer->context = &report;
    if (!usb::transfer_submit(transfer, 0)) {
        usb::transfer_free(transfer);
        return false;
    }
    report.device = &device;
    report.transfer = transfer;
    return true;
}

bool init(Controller&, Device& device, Report& report) {
    // Idempotent: the login/shell auto-poll may already have armed this device.
    // Re-arming would create a second QH for the same endpoint and split the
    // interrupt transfers' data toggle.
    for (auto& existing : g_reports) {
        if (existing.device == &device) {
            report = existing;
            return true;
        }
    }

    u8 interface_number = 0;
    u8 protocol = 0;
    Endpoint endpoint;
    if (!find_hid_interface(device, interface_number, protocol, endpoint)) {
        log::printf("[hid] no boot HID interface on %04x:%04x\n",
                    device.vendor, device.product);
        return false;
    }
    if (!device.configured &&
        !usb::control_sync(device, 0x00, 0x09, 1, 0, nullptr, 0, 100)) {
        return false;
    }
    device.configured = true;
    if (!usb::control_sync(device, 0x21, 0x0B, 0, interface_number,
                           nullptr, 0, 100) ||
        !usb::control_sync(device, 0x21, 0x0A, 0, interface_number,
                           nullptr, 0, 100)) {
        log::printf("[hid] boot setup failed\n");
        return false;
    }

    u8 slot = 0;
    for (; slot < 4; ++slot) {
        if (!g_report_used[slot]) {
            g_report_used[slot] = true;
            break;
        }
    }
    if (slot == 4) return false;

    Report& target = g_reports[slot];
    target.protocol = protocol;
    target.length = protocol == 1 ? 8 : 4;
    target.completed = false;
    if (!submit_report(device, endpoint, target)) {
        g_report_used[slot] = false;
        return false;
    }
    report = target;
    log::printf("[hid] boot %s on %04x:%04x, endpoint=0x%02x\n",
                protocol == 1 ? "keyboard" : "mouse", device.vendor,
                device.product, endpoint.address);
    return true;
}

void reset() {
    for (auto& report : g_reports) {
        if (report.transfer != nullptr) {
            usb::transfer_free(static_cast<usb::Transfer*>(report.transfer));
        }
        report = Report{};
    }
    for (auto& used : g_report_used) used = false;
}

bool poll(Controller&, Device& device, Report& report) {
    usb::transfers_poll();
    u8 interface_number = 0;
    u8 protocol = 0;
    Endpoint endpoint;
    if (!find_hid_interface(device, interface_number, protocol, endpoint)) {
        return false;
    }
    Report* canonical = nullptr;
    for (auto& candidate : g_reports) {
        if (candidate.device == &device) {
            canonical = &candidate;
            break;
        }
    }
    if (canonical == nullptr || !canonical->completed) return false;
    canonical->completed = false;
    memcpy(report.bytes, canonical->bytes, 8);
    report.length = canonical->length;
    report.protocol = canonical->protocol;
    return report.length != 0;
}

// Publishes a boot keyboard report as individual key down/up events. No PS/2
// state is touched here; the input subsystem owns that translation.
bool publish_keyboard(const Report& report) {
    if (report.protocol != 1 || report.length < 7) return false;
    u8 current[8] = {};
    memcpy(current, report.bytes, report.length < 8 ? report.length : 8);
    static u8 previous[8] = {};
    static bool first = true;

    for (u8 bit = 0; bit < 8; ++bit) {
        const bool now = (current[0] & (1u << bit)) != 0;
        const bool before = first ? false
            : (previous[0] & (1u << bit)) != 0;
        if (now == before) continue;
        input::Event event;
        event.type = input::Type::Key;
        event.encoding = input::Encoding::HIDUsage;
        event.code = bit;
        event.down = now;
        event.modifiers = current[0];
        input::publish(event);
    }
    for (u8 i = 2; i < 8; ++i) {
        const u8 usage = current[i];
        if (usage == 0) continue;
        bool was_down = false;
        if (!first) {
            for (u8 j = 2; j < 8; ++j) {
                if (previous[j] == usage) {
                    was_down = true;
                    break;
                }
            }
        }
        if (was_down) continue;
        input::Event event;
        event.type = input::Type::Key;
        event.encoding = input::Encoding::HIDUsage;
        event.code = usage;
        event.down = true;
        event.modifiers = current[0];
        input::publish(event);
    }
    if (!first) {
        for (u8 i = 2; i < 8; ++i) {
            const u8 old = previous[i];
            if (old == 0) continue;
            bool still_down = false;
            for (u8 j = 2; j < 8; ++j) {
                if (current[j] == old) still_down = true;
            }
            if (still_down) continue;
            input::Event event;
            event.type = input::Type::Key;
            event.encoding = input::Encoding::HIDUsage;
            event.code = old;
            event.down = false;
            event.modifiers = current[0];
            input::publish(event);
        }
    }
    memcpy(previous, current, 8);
    first = false;
    return true;
}

void publish_mouse(const Report& report) {
    if (report.protocol != 2 || report.length < 3) return;
    input::Event event;
    event.type = input::Type::Pointer;
    event.buttons = static_cast<u8>(report.bytes[0] & 0x07);
    event.dx = static_cast<i8>(report.bytes[1]);
    // USB HID boot mouse: positive Y is down; kernel/PS2 convention here is
    // positive Y = up (xserver subtracts dy), so invert.
    event.dy = static_cast<i8>(-static_cast<i8>(report.bytes[2]));
    input::publish(event);
}

// Compatibility wrappers kept for existing callers.
bool inject_keyboard(const Report& report) { return publish_keyboard(report); }
void inject_mouse(const Report& report) { publish_mouse(report); }

// Blocking-input helper: enumerates once, initializes boot HID devices, then
// delivers every pending report. Called from the login/shell wait loops so a
// USB keyboard works without an explicit `hid` command. Also performs periodic
// USB hotplug polling (PnP) so newly plugged keyboards/mice are picked up.
void poll_input() {
    Controller* controller = active_controller();
    if (controller == nullptr || !controller->running) return;

    static u64 next_hotplug_at = 0;
    const u64 now = timer::ticks();
    const u64 hz = timer::frequency();
    const u64 interval = hz == 0 ? 100 : hz; // ~1 second

    if (device_count() == 0) {
        static u64 retry_at = 0;
        if (retry_at != 0 && now < retry_at) return;
        if (usb::enumerate(*controller) == 0) {
            retry_at = now + interval;
            return;
        }
        retry_at = 0;
        next_hotplug_at = now + interval;
    } else if (next_hotplug_at == 0 || now >= next_hotplug_at) {
        // PnP: pick up newly plugged devices and handle disconnects.
        (void)usb::poll_hotplug(*controller);
        next_hotplug_at = now + interval;
    }

    for (usize i = 0; i < device_count(); ++i) {
        Device* device = const_cast<Device*>(device_at(i));
        if (device == nullptr || has_report(*device)) continue;
        u8 interface_number = 0;
        u8 protocol = 0;
        Endpoint endpoint;
        if (!find_hid_interface(*device, interface_number, protocol,
                                endpoint)) {
            continue;
        }
        Report scratch;
        init(*controller, *device, scratch);
    }

    for (usize i = 0; i < device_count(); ++i) {
        Device* device = const_cast<Device*>(device_at(i));
        if (device == nullptr) continue;
        Report report;
        if (!poll(*controller, *device, report)) continue;
        if (report.protocol == 1) {
            inject_keyboard(report);
        } else {
            inject_mouse(report);
        }
    }
    input::dispatch();
}

} // namespace hid
} // namespace usb
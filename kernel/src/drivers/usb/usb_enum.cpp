/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb.h"
#include "arch/arch.h"
#include "core/log.h"
#include "sysdev/sysdev.h"
#include "drivers/usb_ehci.h"
#include "drivers/usb_xhci.h"
#include "drivers/usb_hid.h"

namespace {

constexpr u8 MAX_DEVICES = 8;

usb::Device g_devices[MAX_DEVICES];
usize g_count = 0;

bool port_connected(const usb::Controller& hc, u8 port) {
    if (hc.type == usb::Controller::Type::XHCI) {
        return usb::xhci::port_connected(port);
    }
    if (hc.type == usb::Controller::Type::EHCI) {
        return usb::ehci::port_connected(port);
    }
    return usb::uhci::port_connected(port);
}

bool port_reset(const usb::Controller& hc, u8 port) {
    if (hc.type == usb::Controller::Type::XHCI) {
        return usb::xhci::reset_port(port);
    }
    if (hc.type == usb::Controller::Type::EHCI) {
        return usb::ehci::reset_port(port);
    }
    return usb::uhci::reset_port(port);
}

usb::Speed port_speed(const usb::Controller& hc, u8 port) {
    if (hc.type == usb::Controller::Type::XHCI) {
        return usb::xhci::port_speed(port);
    }
    if (hc.type != usb::Controller::Type::EHCI) return usb::Speed::Full;
    switch (usb::ehci::port_speed(port)) {
    case usb::ehci::PortSpeed::Low: return usb::Speed::Low;
    case usb::ehci::PortSpeed::High: return usb::Speed::High;
    default: return usb::Speed::Full;
    }
}

void delay_ms(u32 ms) {
    const u32 hz = timer::frequency();
    if (hz == 0) return;
    const u64 target = timer::ticks() + static_cast<u64>(hz) * ms / 1000ull + 1;
    while (timer::ticks() < target) asm volatile("pause");
}

} // namespace

namespace usb {

usize device_count() { return g_count; }
const Device* device_at(usize index) {
    return index < g_count ? &g_devices[index] : nullptr;
}

bool port_has_device(u8 port) {
    for (usize i = 0; i < g_count; ++i) {
        if (g_devices[i].port == port) return true;
    }
    return false;
}

bool enumerate_port(Controller& hc, u8 port, u8& next_address) {
    if (g_count >= MAX_DEVICES) return false;
    if (!port_connected(hc, port)) return false;

    log::printf("[usb] port %u: device connected\n",
                static_cast<unsigned>(port));
    if (!port_reset(hc, port)) {
        log::printf("[usb] port %u: reset failed\n",
                    static_cast<unsigned>(port));
        return false;
    }
    delay_ms(20);

    Device dev;
    dev.port = port;
    if (hc.type == Controller::Type::XHCI) {
        // xHCI addresses the device through Address Device before any
        // descriptor transfer; the slot ID becomes the USB address.  Real
        // controllers occasionally reject or time out the first SET_ADDRESS
        // after a reset (link training / slow device).  Retry from a clean
        // port state instead of losing the device for the whole session.
        bool addressed = false;
        for (u8 attempt = 0; attempt < 3 && !addressed; ++attempt) {
            if (attempt != 0) {
                delay_ms(50);
                if (!port_reset(hc, port)) continue;
                delay_ms(20);
            }
            addressed = xhci::begin_device(port, dev);
            if (!addressed) {
                log::printf("[usb] port %u: xHCI address attempt %u failed\n",
                            static_cast<unsigned>(port),
                            static_cast<unsigned>(attempt + 1));
            }
        }
        if (!addressed) {
            log::printf("[usb] port %u: xHCI address device failed\n",
                        static_cast<unsigned>(port));
            return false;
        }
    } else {
        dev.address = 0;
        dev.max_packet0 = 8;
        dev.speed = port_speed(hc, port);
    }

    u8 descriptor[18] = {};
    if (!hc.get_descriptor(hc, dev, 1, 0, descriptor, 8)) {
        log::printf("[usb] port %u: cannot read initial descriptor\n",
                    static_cast<unsigned>(port));
        return false;
    }
    // SuperSpeed descriptors encode bMaxPacketSize0 as an exponent (9);
    // USB 2.x descriptors carry the byte count directly.
    if (dev.speed == Speed::Super) {
        const u8 exponent = descriptor[7];
        dev.max_packet0 = static_cast<u16>(
            exponent <= 9 && exponent != 0 ? (1u << exponent) : 512u);
    } else {
        dev.max_packet0 = descriptor[7];
    }
    if (!hc.get_descriptor(hc, dev, 1, 0, descriptor, 18)) {
        log::printf("[usb] port %u: cannot read full descriptor\n",
                    static_cast<unsigned>(port));
        return false;
    }
    dev.vendor = static_cast<u16>(descriptor[8] |
                                  (descriptor[9] << 8));
    dev.product = static_cast<u16>(descriptor[10] |
                                   (descriptor[11] << 8));

    if (!hc.set_address(hc, dev, next_address)) {
        log::printf("[usb] port %u: set address failed\n",
                    static_cast<unsigned>(port));
        return false;
    }
    delay_ms(5);
    ++next_address;

    u8 config_header[9] = {};
    if (!hc.get_descriptor(hc, dev, 2, 0, config_header, 9) ||
        config_header[0] < 9) {
        log::printf("[usb] port %u: no configuration descriptor\n",
                    static_cast<unsigned>(port));
        return false;
    }
    const u16 total = static_cast<u16>(config_header[2] |
                                       (config_header[3] << 8));
    if (total < 9 || total > 512) return false;
    u8 config[512] = {};
    if (!hc.get_descriptor(hc, dev, 2, 0, config, total) ||
        !parse_configuration(config, total, dev)) {
        log::printf("[usb] port %u: invalid configuration\n",
                    static_cast<unsigned>(port));
        return false;
    }

    g_devices[g_count++] = dev;
    char name[24] = {};
    const char prefix[] = "usb";
    usize name_pos = 0;
    for (usize k = 0; k < sizeof(prefix) - 1; ++k) name[name_pos++] = prefix[k];
    name[name_pos++] = static_cast<char>('0' + g_count - 1);
    name[name_pos] = '\0';
    const char* cls = dev.interface_count != 0 &&
                      dev.interfaces[0].class_code == 0x03
        ? "input" : "other";
    const char* controller_name = "uhci";
    if (hc.type == Controller::Type::EHCI) controller_name = "ehci";
    if (hc.type == Controller::Type::XHCI) controller_name = "xhci";
    sysdev::register_usb_device(name, dev.vendor, dev.product, cls,
                                controller_name);
    log::printf("[usb] port %u: %04x:%04x addr=%u mps0=%u\n",
                static_cast<unsigned>(port), dev.vendor, dev.product,
                dev.address, dev.max_packet0);
    return true;
}

usize enumerate(Controller& hc) {
    // A rescan must start from a clean bus: cancel interrupt queues first,
    // then return active xHCI slots to the controller. Without this a second
    // enumeration would queue transfers against stale addresses and xHCI
    // would reject Address Device for every already-addressed port.
    hid::reset();
    if (hc.type == Controller::Type::XHCI) xhci::release_devices();

    g_count = 0;
    u8 next_address = 1;
    usize ports = 0;
    if (hc.type == Controller::Type::UHCI) ports = uhci::port_count();
    if (hc.type == Controller::Type::EHCI) ports = ehci::port_count();
    if (hc.type == Controller::Type::XHCI) ports = xhci::port_count();

    for (usize port = 0; port < ports && g_count < MAX_DEVICES; ++port) {
        (void)enumerate_port(hc, static_cast<u8>(port), next_address);
    }
    return g_count;
}

usize poll_hotplug(Controller& hc) {
    usize ports = 0;
    if (hc.type == Controller::Type::UHCI) ports = uhci::port_count();
    if (hc.type == Controller::Type::EHCI) ports = ehci::port_count();
    if (hc.type == Controller::Type::XHCI) ports = xhci::port_count();

    // Disconnect detection: if any known device's port is no longer connected,
    // do a full rescan so xHCI slots/UHCI addresses are released cleanly.
    bool disconnected = false;
    for (usize i = 0; i < g_count; ++i) {
        const u8 p = g_devices[i].port;
        if (p == 0xFF) continue;
        if (!port_connected(hc, p)) {
            log::printf("[usb] hotplug: device removed from port %u\n",
                        static_cast<unsigned>(p));
            disconnected = true;
            break;
        }
    }
    if (disconnected) {
        // Full rescan handles slot/address cleanup and HID reset.
        // poll_input() will re-initialize HID for remaining devices.
        return enumerate(hc);
    }

    // Connect detection: enumerate newly connected ports incrementally.
    usize added = 0;
    u8 next_address = 1;
    for (usize i = 0; i < g_count; ++i) {
        if (g_devices[i].address >= next_address) {
            next_address = static_cast<u8>(g_devices[i].address + 1);
        }
    }
    if (next_address == 0) next_address = 1;

    for (usize port = 0; port < ports && g_count < MAX_DEVICES; ++port) {
        const u8 p = static_cast<u8>(port);
        if (!port_connected(hc, p)) continue;
        if (port_has_device(p)) continue;
        log::printf("[usb] hotplug: new device on port %u\n",
                    static_cast<unsigned>(p));
        if (enumerate_port(hc, p, next_address)) ++added;
    }

    // poll_input() will initialize HID for newly added devices.
    return added;
}

Controller* active_controller() {
    if (xhci::usb_controller() != nullptr) {
        return const_cast<Controller*>(xhci::usb_controller());
    }
    if (ehci::usb_controller() != nullptr) {
        return const_cast<Controller*>(ehci::usb_controller());
    }
    if (uhci::controller() != nullptr) {
        return const_cast<Controller*>(uhci::controller());
    }
    return nullptr;
}

} // namespace usb
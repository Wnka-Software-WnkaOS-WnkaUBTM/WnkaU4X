/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/usb.h"
#include "core/log.h"

namespace {

constexpr u8 DESC_DEVICE = 0x01;
constexpr u8 DESC_CONFIGURATION = 0x02;
constexpr u8 DESC_INTERFACE = 0x04;
constexpr u8 DESC_ENDPOINT = 0x05;
constexpr u8 DESC_HID = 0x21;

u16 read16(const u8* p) {
    return static_cast<u16>(p[0] | (static_cast<u16>(p[1]) << 8));
}

} // namespace

namespace usb {

bool parse_configuration(const u8* data, u16 length, Device& device) {
    if (data == nullptr || length < 9) return false;
    if (data[0] != 9 || data[1] != DESC_CONFIGURATION) return false;

    const u16 total = read16(data + 2);
    if (total < 9 || total > length) return false;

    u16 offset = data[0];
    usize interface_index = 0;
    while (offset + 2 <= total) {
        const u8 descriptor_length = data[offset];
        const u8 descriptor_type = data[offset + 1];
        if (descriptor_length < 2) return false;
        if (offset + descriptor_length > total) return false;

        if (descriptor_type == DESC_INTERFACE && descriptor_length >= 9) {
            if (interface_index < sizeof(device.interfaces) /
                                       sizeof(device.interfaces[0])) {
                auto& iface = device.interfaces[interface_index];
                iface.number = data[offset + 2];
                iface.alt = data[offset + 3];
                iface.endpoint_count = 0;
                iface.class_code = data[offset + 5];
                iface.subclass = data[offset + 6];
                iface.protocol = data[offset + 7];
                ++interface_index;
            }
        } else if (descriptor_type == DESC_ENDPOINT &&
                   descriptor_length >= 7 && interface_index != 0) {
            auto& iface = device.interfaces[interface_index - 1];
            if (iface.endpoint_count <
                sizeof(iface.endpoints) / sizeof(iface.endpoints[0])) {
                auto& ep = iface.endpoints[iface.endpoint_count];
                ep.address = data[offset + 2];
                const u8 attributes = data[offset + 3];
                const bool interrupt = (attributes & 3u) == 3u;
                ep.interrupt_in = interrupt && (ep.address & 0x80u) != 0;
                ep.max_packet = static_cast<u8>(read16(data + offset + 4) & 0x7FF);
                ep.interval = data[offset + 6];
                ++iface.endpoint_count;
            }
        }
        offset = static_cast<u16>(offset + descriptor_length);
    }

    device.interface_count = static_cast<u8>(interface_index);
    // A valid configuration does not have to contain HID; storage and other
    // class devices are described by their interface descriptors alone.
    return true;
}

bool find_hid_interface(const Device& device, u8& interface_out,
                        u8& protocol_out, Endpoint& endpoint_out) {
    for (u8 i = 0; i < device.interface_count; ++i) {
        const Interface& iface = device.interfaces[i];
        if (iface.class_code != 0x03 || iface.subclass != 0x01) continue;
        if (iface.protocol != 1 && iface.protocol != 2) continue;
        for (u8 j = 0; j < iface.endpoint_count; ++j) {
            if (iface.endpoints[j].interrupt_in) {
                interface_out = iface.number;
                protocol_out = iface.protocol;
                endpoint_out = iface.endpoints[j];
                return true;
            }
        }
    }
    return false;
}

} // namespace usb
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "device/driver.h"
#include "core/log.h"
#include "core/string.h"

namespace {

drivers::Driver g_drivers[drivers::MAX_DRIVERS];
usize g_count = 0;

bool matches(const drivers::Driver& d, const device::Device& dev) {
    if (d.match_class != dev.cls) return false;
    if (d.match_vendor != drivers::ANY_ID && d.match_vendor != dev.vendor_id) return false;
    if (d.match_device != drivers::ANY_ID && d.match_device != dev.device_id) return false;
    return true;
}

} // namespace

namespace drivers {

void init() {
    g_count = 0;
    for (usize i = 0; i < MAX_DRIVERS; ++i) {
        g_drivers[i].name[0] = '\0';
        g_drivers[i].probe = nullptr;
    }
}

bool register_driver(const Driver& driver) {
    if (g_count >= MAX_DRIVERS || driver.probe == nullptr) return false;
    g_drivers[g_count] = driver;
    g_drivers[g_count].name[sizeof(g_drivers[g_count].name) - 1] = '\0';
    ++g_count;
    return true;
}

usize count() { return g_count; }

const Driver* at(usize index) {
    return index < g_count ? &g_drivers[index] : nullptr;
}

usize probe_all() {
    usize attached = 0;
    for (usize i = 0; i < device::count(); ++i) {
        device::Device* dev = const_cast<device::Device*>(device::at(i));
        if (dev == nullptr || dev->driver != nullptr) continue;

        for (usize j = 0; j < g_count; ++j) {
            if (!matches(g_drivers[j], *dev)) continue;
            if (g_drivers[j].probe(*dev)) {
                dev->driver = &g_drivers[j];
                log::printf("[drivers] %s claimed by '%s'\n", dev->name, g_drivers[j].name);
                ++attached;
                break;
            }
        }
    }
    return attached;
}

} // namespace drivers

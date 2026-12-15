/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "device/device.h"

namespace drivers {

// Driver lives in device:: (the registry stores a pointer to it).
using device::Driver;
using device::ANY_ID;

constexpr usize MAX_DRIVERS = 16;

void init();
// Adds a driver to the manager; returns false if the table is full.
bool register_driver(const Driver& driver);
usize count();
const Driver* at(usize index);

// Runs probe() of every registered driver over every driverless device and
// attaches the first driver that claims the device. Returns how many
// devices got a driver attached.
usize probe_all();

} // namespace drivers

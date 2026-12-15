/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"

namespace kernel {

const wnk::BootInfo& bootinfo();
const wnk::CpuHardwareInfo* cpu_hardware();
const wnk::BootStats* boot_stats();

} // namespace kernel

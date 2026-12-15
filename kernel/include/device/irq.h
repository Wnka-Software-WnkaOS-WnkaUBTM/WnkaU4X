/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "core/types.h"
#include "device/msi.h"
#include "device/msix.h"

// Unified interrupt selection for one PCI function. Preference order:
// MSI-X, then MSI, then INTx. Every mode keeps its own exact restore state.
namespace pci_irq {

enum class Mode : u8 { None, INTx, MSI, MSI_X };

struct State {
    bool active = false;
    Mode mode = Mode::None;
    u8 bus = 0;
    u8 slot = 0;
    u8 func = 0;
    u8 irq_line = 0;
    u16 original_command = 0;
    msi::State msi_state;
    msix::State msix_state;
};

const char* mode_name(Mode mode);

// Tries MSI-X, then MSI, then INTx. Returns false only if no mode could be
// enabled. On success `state` describes the active mode.
bool enable(u8 bus, u8 slot, u8 func, idt::Handler handler, State& state);

// Restores the exact previous state (register values, handlers, vectors).
bool disable(State& state);

// Verification: enables the best available mode, checks it is active and
// restorable, then disables. Reports the selected mode.
bool selftest();

} // namespace pci_irq
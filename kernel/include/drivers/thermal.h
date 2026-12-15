/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// ACPI thermal information.  Implements a deliberately limited, bounded AML
// evaluator: Name/Method objects with integer constants and Return statements.
// There is NO general AML support (no arithmetic, named references, control
// methods with arguments, etc.); unsupported constructs are skipped safely.
namespace thermal {

struct Zone {
    bool found = false;
    char name[8] = {};
    bool has_tmp = false;
    bool has_crt = false;
    bool has_hot = false;
    bool has_psv = false;
    // Values are stored in tenths of Kelvin, as returned by ACPI.
    u64 tmp = 0;
    u64 crt = 0;
    u64 hot = 0;
    u64 psv = 0;
};

void detect();
usize zone_count();
const Zone& zone(usize index);
void print();

} // namespace thermal
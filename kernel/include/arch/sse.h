/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Enables SSE/SSE2 for the hand-written copy/fill routines.
//
// The C++ code is built with -mno-sse, so the compiler never emits XMM
// instructions.  Only the assembly helpers use them, and task switches save
// and restore the 512-byte FXSAVE area (see task/switch.S).  x86_64 always
// has SSE2, so no CPUID check is needed.
namespace sse {

void init();
bool enabled();

} // namespace sse

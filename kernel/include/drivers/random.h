/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Hardware random numbers via RDRAND/RDSEED, with an xorshift64* fallback for
// CPUs without those instructions (QEMU's default CPU may lack RDSEED).
namespace random {

// True when the CPU advertises RDRAND / RDSEED via CPUID.
bool rdrand_available();
bool rdseed_available();

// Fills `out` with one random 64-bit value.  Falls back to a TSC-seeded
// xorshift generator when the hardware instruction is unavailable.
bool next(u64& out);
bool seed(u64& out);

// Human-readable source name, e.g. "RDRAND" or "xorshift64 (fallback)".
const char* source();

// ChaCha20 stream keyed from RDSEED/RDRAND.  Unlike next()/seed() this never
// falls back to the weak xorshift generator: it returns false when no hardware
// entropy is available, so callers cannot mistake weak bytes for secure ones.
bool secure_bytes(void* buffer, usize length);

// "ChaCha20(RDSEED)" / "ChaCha20(RDRAND)", or nullptr when unavailable.
const char* secure_source();

} // namespace random
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Minimal freestanding SHA-2 implementations used for account password
// hashes.  Both functions are one-shot and never allocate memory.
namespace crypto {

void sha256(const void* data, usize length, u8 out[32]);
void sha512(const void* data, usize length, u8 out[64]);

} // namespace crypto

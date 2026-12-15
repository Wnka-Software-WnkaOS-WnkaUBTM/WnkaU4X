/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Assembly helpers implemented in src/graphics/copy.S.  They use SSE2 and are
// only safe after sse::init() has enabled CR4.OSFXSR; callers must check
// sse::enabled() first.
extern "C" void graphics_copy_row_sse2(void* dst, const void* src, usize bytes);
extern "C" void graphics_fill_row_sse2(u32* dst, usize pixels, u32 color);

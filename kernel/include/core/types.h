/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include <cstdint>
#include <cstddef>

using u8  = std::uint8_t;
using i8  = std::int8_t;
using u16 = std::uint16_t;
using i16 = std::int16_t;
using u32 = std::uint32_t;
using i32 = std::int32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;
using usize = std::size_t;
using isize = std::ptrdiff_t;

#define WNK_NORETURN [[noreturn]]
#define WNK_PACKED __attribute__((packed))
#define WNK_ALIGNED(n) __attribute__((aligned(n)))
#define WNK_INLINE inline __attribute__((always_inline))
#define WNK_UNUSED(x) (void)(x)

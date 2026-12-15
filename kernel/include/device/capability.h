/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace pci {

// Configuration space reachable through mechanism #1 is 256 bytes.
constexpr u16 CONFIG_SPACE_SIZE = 0x100;

// Config-space reader used by the capability walker. `offset` is dword
// aligned on every call; the implementation returns the whole dword.
using ConfigReader = u32 (*)(u8 bus, u8 slot, u8 func, u8 offset, void* ctx);

// Walks a capability list starting at `start`. Rejects out-of-bounds,
// misaligned and cyclic lists. Returns true and sets `offset_out` when the
// requested capability id is found. Pure logic: no hardware access, so the
// same code is used by the kernel and by the host-side unit test.
inline bool capability_walk(ConfigReader read, void* ctx, u8 start, u8 id,
                            u8& offset_out) {
    if (read == nullptr || start < 0x40 || start >= CONFIG_SPACE_SIZE) {
        return false;
    }

    bool visited[CONFIG_SPACE_SIZE] = {};
    u8 offset = start;
    for (unsigned steps = 0; steps < CONFIG_SPACE_SIZE; ++steps) {
        if (offset < 0x40 || offset >= CONFIG_SPACE_SIZE) return false;
        if ((offset & 3u) != 0) return false; // dword-aligned entries only
        if (visited[offset]) return false;    // cycle
        visited[offset] = true;

        const u32 id_word =
            read(0, 0, 0, static_cast<u8>(offset & 0xFCu), ctx);
        const u8 cap_id =
            static_cast<u8>(id_word >> ((offset & 3u) * 8u));

        const u8 next_offset = static_cast<u8>(offset + 1);
        const u32 next_word =
            read(0, 0, 0, static_cast<u8>(next_offset & 0xFCu), ctx);
        const u8 next =
            static_cast<u8>(next_word >> ((next_offset & 3u) * 8u));

        if (cap_id == id) {
            offset_out = offset;
            return true;
        }
        if (next == 0) return false; // end of list
        offset = next;
    }
    return false; // iteration bound exceeded
}

} // namespace pci
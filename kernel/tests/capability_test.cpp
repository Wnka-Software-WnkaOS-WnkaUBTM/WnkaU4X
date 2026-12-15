/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
// Host-side unit test for the pure capability-list walker.
// Build: g++ -std=c++20 -Ikernel/include kernel/tests/capability_test.cpp -o /tmp/capability_test
#include "device/capability.h"

#include <cstdio>

namespace {

u8 g_config[256];

u32 read_config(u8, u8, u8, u8 offset, void*) {
    const u32 base = offset & 0xFCu;
    return static_cast<u32>(g_config[base]) |
           (static_cast<u32>(g_config[base + 1]) << 8) |
           (static_cast<u32>(g_config[base + 2]) << 16) |
           (static_cast<u32>(g_config[base + 3]) << 24);
}

void set_entry(u8 offset, u8 id, u8 next) {
    g_config[offset] = id;
    g_config[offset + 1] = next;
}

int failures = 0;

void check(bool condition, const char* name) {
    std::printf("%-38s %s\n", name, condition ? "PASS" : "FAIL");
    if (!condition) ++failures;
}

} // namespace

int main() {
    // Normal chain: MSI at 0x40, MSI-X at 0x48, end.
    for (u8& byte : g_config) byte = 0;
    set_entry(0x40, 0x05, 0x48);
    set_entry(0x48, 0x11, 0x00);
    u8 found = 0;
    check(pci::capability_walk(&read_config, nullptr, 0x40, 0x05, found) &&
              found == 0x40, "find first capability (MSI)");
    found = 0;
    check(pci::capability_walk(&read_config, nullptr, 0x40, 0x11, found) &&
              found == 0x48, "find second capability (MSI-X id only)");
    found = 0;
    check(!pci::capability_walk(&read_config, nullptr, 0x40, 0x03, found),
          "absent capability returns false");

    // Cycle: 0x40 -> 0x48 -> 0x40. Searching for an absent id must terminate
    // via the visited bitmap instead of looping forever. Finding an id that
    // exists earlier in the list is still a valid early success.
    set_entry(0x48, 0x11, 0x40);
    found = 0;
    check(!pci::capability_walk(&read_config, nullptr, 0x40, 0x03, found),
          "cyclic list terminates for absent id");
    found = 0;
    check(pci::capability_walk(&read_config, nullptr, 0x40, 0x11, found) &&
              found == 0x48, "early success in cyclic list is valid");

    // Out-of-bounds and misaligned starts.
    check(!pci::capability_walk(&read_config, nullptr, 0x20, 0x05, found),
          "start below 0x40 rejected");
    check(!pci::capability_walk(&read_config, nullptr, 0xFC, 0x05, found),
          "start at 0xFC with bad next rejected");
    check(!pci::capability_walk(&read_config, nullptr, 0xFF, 0x05, found),
          "misaligned start rejected");
    check(!pci::capability_walk(nullptr, nullptr, 0x40, 0x05, found),
          "null reader rejected");

    // Next pointer out of config space.
    for (u8& byte : g_config) byte = 0;
    set_entry(0x40, 0x01, 0xFE);
    set_entry(0xFE, 0x05, 0x00);
    found = 0;
    check(!pci::capability_walk(&read_config, nullptr, 0x40, 0x05, found),
          "out-of-bounds next rejected");

    // Misaligned next pointer.
    for (u8& byte : g_config) byte = 0;
    set_entry(0x40, 0x01, 0x45);
    check(!pci::capability_walk(&read_config, nullptr, 0x40, 0x05, found),
          "misaligned next rejected");

    std::printf("\n%s (%d failures)\n", failures == 0 ? "ALL PASS" : "FAILED",
                failures);
    return failures == 0 ? 0 : 1;
}
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// CPUID feature/identity driver.  Fills a snapshot once at boot; the shell
// command `cpuid` prints it.  This complements the bootloader-supplied CPU
// info by adding family/model/stepping and individual feature flags.
namespace cpu {

struct Info {
    char vendor[13] = {};
    char brand[64] = {};
    u32 family = 0;
    u32 model = 0;
    u32 stepping = 0;
    u32 signature = 0;
    u32 feature_edx = 0;
    u32 feature_ecx = 0;
    u32 max_leaf = 0;
    u32 max_extended = 0;
};

void detect();
const Info& info();

bool has_fpu();
bool has_sse();
bool has_sse2();
bool has_sse3();
bool has_avx();

void print();

} // namespace cpu
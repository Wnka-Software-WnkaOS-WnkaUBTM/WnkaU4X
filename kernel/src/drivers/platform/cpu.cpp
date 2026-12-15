/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/cpu.h"
#include "core/log.h"
#include "core/string.h"

namespace {

struct Registers {
    u32 eax;
    u32 ebx;
    u32 ecx;
    u32 edx;
};

Registers cpuid(u32 leaf, u32 subleaf = 0) {
    Registers r;
    asm volatile("cpuid"
                 : "=a"(r.eax), "=b"(r.ebx), "=c"(r.ecx), "=d"(r.edx)
                 : "a"(leaf), "c"(subleaf));
    return r;
}

void copy_vendor(char* dst, u32 ebx, u32 edx, u32 ecx) {
    const u32 words[3] = {ebx, edx, ecx};
    usize pos = 0;
    for (u32 word : words) {
        for (int i = 0; i < 4 && pos < 12; ++i) {
            dst[pos++] = static_cast<char>((word >> (i * 8)) & 0xFFu);
        }
    }
    dst[pos] = '\0';
}

cpu::Info g_info;
bool g_detected = false;

} // namespace

namespace cpu {

void detect() {
    if (g_detected) return;
    g_detected = true;

    const Registers max = cpuid(0);
    g_info.max_leaf = max.eax;
    copy_vendor(g_info.vendor, max.ebx, max.edx, max.ecx);

    const Registers version = cpuid(1);
    g_info.signature = version.eax;
    g_info.feature_edx = version.edx;
    g_info.feature_ecx = version.ecx;

    u32 family = (version.eax >> 8) & 0x0Fu;
    u32 model = (version.eax >> 4) & 0x0Fu;
    const u32 stepping = version.eax & 0x0Fu;
    const u32 ext_family = (version.eax >> 20) & 0xFFu;
    const u32 ext_model = (version.eax >> 16) & 0x0Fu;
    if (family == 0x0F) family += ext_family;
    if (family == 0x06 || family == 0x0F) model += ext_model << 4;
    g_info.family = family;
    g_info.model = model;
    g_info.stepping = stepping;

    const Registers ext_max = cpuid(0x80000000);
    g_info.max_extended = ext_max.eax;
    if (g_info.max_extended >= 0x80000004) {
        usize pos = 0;
        for (u32 leaf = 0x80000002; leaf <= 0x80000004; ++leaf) {
            const Registers r = cpuid(leaf);
            const u32 words[4] = {r.eax, r.ebx, r.ecx, r.edx};
            for (u32 word : words) {
                for (int i = 0; i < 4 && pos < sizeof(g_info.brand) - 1; ++i) {
                    g_info.brand[pos++] = static_cast<char>((word >> (i * 8)) & 0xFFu);
                }
            }
        }
        g_info.brand[pos] = '\0';
    }
    if (g_info.brand[0] == '\0') {
        memcpy(g_info.brand, g_info.vendor, sizeof(g_info.vendor));
    }
}

const Info& info() {
    detect();
    return g_info;
}

bool has_fpu() { return (info().feature_edx & (1u << 0)) != 0; }
bool has_sse() { return (info().feature_edx & (1u << 25)) != 0; }
bool has_sse2() { return (info().feature_edx & (1u << 26)) != 0; }
bool has_sse3() { return (info().feature_ecx & (1u << 0)) != 0; }
bool has_avx() { return (info().feature_ecx & (1u << 28)) != 0; }

void print() {
    const Info& i = info();
    log::printf("Vendor    : %s\n", i.vendor);
    log::printf("Brand     : %s\n", i.brand);
    log::printf("Family    : %u  Model: %u  Stepping: %u\n",
                static_cast<unsigned>(i.family),
                static_cast<unsigned>(i.model),
                static_cast<unsigned>(i.stepping));
    log::printf("Signature : 0x%08x  max leaf: 0x%x  ext: 0x%x\n",
                i.signature, i.max_leaf, i.max_extended);
    log::printf("Features  :");
    if (has_fpu()) log::printf(" FPU");
    if (has_sse()) log::printf(" SSE");
    if (has_sse2()) log::printf(" SSE2");
    if (has_sse3()) log::printf(" SSE3");
    if ((i.feature_ecx & (1u << 9)) != 0) log::printf(" SSSE3");
    if ((i.feature_ecx & (1u << 19)) != 0) log::printf(" SSE4.1");
    if ((i.feature_ecx & (1u << 20)) != 0) log::printf(" SSE4.2");
    if (has_avx()) log::printf(" AVX");
    if ((i.feature_edx & (1u << 28)) != 0) log::printf(" HTT");
    if ((i.feature_edx & (1u << 11)) != 0) log::printf(" SYSENTER");
    if ((i.feature_ecx & (1u << 30)) != 0) log::printf(" RDRAND");
    log::printf("\n");
}

} // namespace cpu
/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "core/string.h"
#include "smp/smp.h"

namespace {

struct WNK_PACKED GdtEntry {
    u16 limit_low;
    u16 base_low;
    u8 base_mid;
    u8 access;
    u8 granularity;
    u8 base_high;
};
static_assert(sizeof(GdtEntry) == 8);

struct WNK_PACKED GdtPointer {
    u16 limit;
    u64 base;
};

// 64-bit TSS; RSP0 is the kernel stack used by interrupts from ring 3.
struct WNK_PACKED TaskStateSegment {
    u32 reserved0;
    u64 rsp0;
    u64 rsp1;
    u64 rsp2;
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3;
    u16 iomap_base;
};
static_assert(sizeof(TaskStateSegment) == 104);

// Seven ordinary descriptors, then two 8-byte slots per processor TSS.
constexpr int GDT_ENTRIES = 7 + 2 * static_cast<int>(gdt::MAX_CPUS);
constexpr int BSP_TSS_INDEX = 7;

GdtEntry g_gdt[GDT_ENTRIES];
GdtPointer g_gdt_ptr;
alignas(16) TaskStateSegment g_tss[gdt::MAX_CPUS];

void set_entry(int index, u32 base, u32 limit, u8 access, u8 flags) {
    GdtEntry entry;
    entry.limit_low   = static_cast<u16>(limit & 0xFFFF);
    entry.base_low    = static_cast<u16>(base & 0xFFFF);
    entry.base_mid    = static_cast<u8>((base >> 16) & 0xFF);
    entry.access      = access;
    entry.granularity = static_cast<u8>(((limit >> 16) & 0x0F) | (flags & 0xF0));
    entry.base_high   = static_cast<u8>((base >> 24) & 0xFF);
    g_gdt[index] = entry;
}

// A TSS descriptor occupies two 8-byte GDT slots in 64-bit mode.
void set_tss_entry(int index, u64 base, u32 limit) {
    GdtEntry low;
    low.limit_low   = static_cast<u16>(limit & 0xFFFF);
    low.base_low    = static_cast<u16>(base & 0xFFFF);
    low.base_mid    = static_cast<u8>((base >> 16) & 0xFF);
    low.access      = 0x89; // present, ring 0, available 64-bit TSS
    low.granularity = static_cast<u8>((limit >> 16) & 0x0F);
    low.base_high   = static_cast<u8>((base >> 24) & 0xFF);

    u8 raw[16] = {};
    memcpy(raw, &low, sizeof(low));
    u32 upper = static_cast<u32>(base >> 32);
    memcpy(raw + 8, &upper, sizeof(upper));
    memcpy(reinterpret_cast<u8*>(&g_gdt[index]), raw, sizeof(raw));
}

void load_gdt() {
    asm volatile(
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq .Lgdt_reload_%=(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        ".Lgdt_reload_%=:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%ss\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        :
        : "m"(g_gdt_ptr)
        : "rax", "memory");
}

} // namespace

namespace gdt {

void init() {
    set_entry(0, 0, 0, 0, 0);
    set_entry(1, 0, 0xFFFFF, 0x9A, 0xA0); // 64-bit ring-0 code (L=1, D=0)
    set_entry(2, 0, 0xFFFFF, 0x92, 0xC0); // ring-0 data (L=0, D/B=1)
    set_entry(3, 0, 0xFFFFF, 0xF2, 0xC0); // ring-3 data (int 0x80 path)
    set_entry(4, 0, 0xFFFFF, 0xFA, 0xA0); // 64-bit ring-3 code
    // sysretq derives CS = STAR[63:48] + 0x13 and SS = STAR[63:48] + 0x0b.
    // With STAR[63:48] = 0x23 that is CS=0x33, SS=0x2b: valid ring-3
    // descriptors must exist at those selectors, otherwise the next interrupt
    // faults with #GP(0x30) when iretq reloads CS.  Keep the legacy
    // 0x23/0x1b selectors too, so the int 0x80 ABI stays unchanged.
    set_entry(5, 0, 0xFFFFF, 0xF2, 0xC0); // ring-3 data for sysretq (0x2b)
    set_entry(6, 0, 0xFFFFF, 0xFA, 0xA0); // ring-3 code for sysretq (0x33)

    memset(&g_tss[0], 0, sizeof(g_tss[0]));
    g_tss[0].iomap_base = static_cast<u16>(sizeof(g_tss[0]));
    set_tss_entry(BSP_TSS_INDEX, reinterpret_cast<u64>(&g_tss[0]),
                  sizeof(g_tss[0]) - 1);

    g_gdt_ptr.limit = static_cast<u16>(sizeof(g_gdt) - 1);
    g_gdt_ptr.base  = reinterpret_cast<u64>(&g_gdt[0]);

    load_gdt();
    const u16 selector = static_cast<u16>(BSP_TSS_INDEX * 8);
    asm volatile("ltr %0" : : "r"(selector));
}

void init_ap(u32 index, u64 rsp0) {
    if (index == 0 || index >= MAX_CPUS) return;

    TaskStateSegment& tss = g_tss[index];
    memset(&tss, 0, sizeof(tss));
    tss.rsp0 = rsp0;
    tss.iomap_base = static_cast<u16>(sizeof(tss));

    // The GDT pointer is written by the BSP before any AP is released.
    set_tss_entry(BSP_TSS_INDEX + static_cast<int>(index) * 2,
                  reinterpret_cast<u64>(&tss), sizeof(tss) - 1);

    // The AP still runs with the firmware's GDTR.  Reload the kernel GDT and
    // install its own TSS selector; the Busy bit is now per-processor.  MOV to
    // GS resets its hidden base to the descriptor base, so restore the %gs
    // pointer to this CPU's per-CPU state immediately afterwards.
    const u64 gs_base = smp::current_cpu()->self;
    load_gdt();
    const u16 selector = static_cast<u16>((BSP_TSS_INDEX + index * 2) * 8);
    asm volatile("ltr %0" : : "r"(selector));
    smp::set_gs_base(gs_base);
}

void set_kernel_stack(u64 rsp0) {
    // Every CPU has its own TSS descriptor; writing RSP0 into the shared BSP
    // one would leave ring-3 interrupts on an AP using the wrong stack.
    const u32 index = smp::current_cpu_index();
    if (index >= gdt::MAX_CPUS) return;
    g_tss[index].rsp0 = rsp0;
    smp::current_cpu()->kernel_stack_top = rsp0;
}

} // namespace gdt

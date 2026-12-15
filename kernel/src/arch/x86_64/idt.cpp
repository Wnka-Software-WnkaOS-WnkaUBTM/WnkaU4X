/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/io.h"
#include "core/log.h"
#include "core/panic.h"
#include "drivers/apic.h"
#include "smp/smp.h"
#include "task/task.h"
#include "user/user.h"

#define WNK_ISR_LIST(X) \
    X(0)  X(1)  X(2)  X(3)  X(4)  X(5)  X(6)  X(7) \
    X(8)  X(9)  X(10) X(11) X(12) X(13) X(14) X(15) \
    X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) \
    X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) \
    X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) \
    X(40) X(41) X(42) X(43) X(44) X(45) X(46) X(47)

#define WNK_MSI_ISR_LIST(X) \
    X(192) X(193) X(194) X(195) X(196) X(197) X(198) X(199) \
    X(200) X(201) X(202) X(203) X(204) X(205) X(206) X(207) \
    X(208) X(209) X(210) X(211) X(212) X(213) X(214) X(215) \
    X(216) X(217) X(218) X(219) X(220) X(221) X(222) X(223) \
    X(224) X(225) X(226) X(227) X(228) X(229) X(230) X(231) \
    X(232) X(233) X(234) X(235) X(236) X(237) X(238) X(239) \
    X(240) X(241) X(242) X(243) X(244) X(245) X(246) X(247) \
    X(248) X(249) X(250) X(251) X(252) X(253) X(254) X(255)

extern "C" {
#define WNK_DECL_ISR(n) void isr_##n();
WNK_ISR_LIST(WNK_DECL_ISR)
#undef WNK_DECL_ISR
void isr_80();
void isr_81();
void isr_128();
void isr_default();
#define WNK_DECL_TEST_ISR(n) void isr_##n();
WNK_DECL_TEST_ISR(64) WNK_DECL_TEST_ISR(65) WNK_DECL_TEST_ISR(66) WNK_DECL_TEST_ISR(67)
WNK_DECL_TEST_ISR(68) WNK_DECL_TEST_ISR(69) WNK_DECL_TEST_ISR(70) WNK_DECL_TEST_ISR(71)
#undef WNK_DECL_TEST_ISR
#define WNK_DECL_MSI_ISR(n) void isr_##n();
WNK_MSI_ISR_LIST(WNK_DECL_MSI_ISR)
#undef WNK_DECL_MSI_ISR
}

namespace {

struct WNK_PACKED IdtEntry {
    u16 offset_low;
    u16 selector;
    u8 ist;
    u8 type_attr;
    u16 offset_mid;
    u32 offset_high;
    u32 zero;
};
static_assert(sizeof(IdtEntry) == 16);

struct WNK_PACKED IdtPointer {
    u16 limit;
    u64 base;
};

IdtEntry g_idt[256];
IdtPointer g_idt_ptr;

using Stub = void (*)();

Stub const g_stubs[48] = {
#define WNK_STUB_ENTRY(n) isr_##n,
    WNK_ISR_LIST(WNK_STUB_ENTRY)
#undef WNK_STUB_ENTRY
};

Stub const g_test_stubs[8] = {
    isr_64, isr_65, isr_66, isr_67, isr_68, isr_69, isr_70, isr_71,
};

Stub const g_msi_stubs[idt::MSI_VECTOR_COUNT] = {
#define WNK_STUB_ENTRY(n) isr_##n,
    WNK_MSI_ISR_LIST(WNK_STUB_ENTRY)
#undef WNK_STUB_ENTRY
};

idt::Handler g_handlers[256] = {};
bool g_msi_vector_used[idt::MSI_VECTOR_COUNT] = {};
idt::Handler g_msi_handlers[idt::MSI_VECTOR_COUNT] = {};
idt::Handler g_pic_handlers[16] = {};

const char* exception_name(u64 vector) {
    static const char* const names[32] = {
        "#DE divide error",        "#DB debug",
        "NMI",                     "#BP breakpoint",
        "#OF overflow",            "#BR bound range",
        "#UD invalid opcode",      "#NM device not available",
        "#DF double fault",        "coprocessor segment overrun",
        "#TS invalid TSS",         "#NP segment not present",
        "#SS stack fault",         "#GP general protection",
        "#PF page fault",          "reserved",
        "#MF x87 floating point",  "#AC alignment check",
        "#MC machine check",       "#XM SIMD floating point",
        "#VE virtualization",      "#CP control protection",
        "reserved",                "reserved",
        "reserved",                "reserved",
        "reserved",                "reserved",
        "#HV hypervisor",          "#VC VMM communication",
        "#SX security",            "reserved",
    };
    return vector < 32 ? names[vector] : "unknown";
}

void set_gate(int vector, Stub stub, u8 ist, u8 dpl) {
    IdtEntry& e = g_idt[vector];
    u64 address = reinterpret_cast<u64>(stub);
    e.offset_low  = static_cast<u16>(address & 0xFFFF);
    e.selector    = 0x08;
    e.ist         = ist;
    e.type_attr   = static_cast<u8>(0x8E | (dpl << 5)); // interrupt gate
    e.offset_mid  = static_cast<u16>((address >> 16) & 0xFFFF);
    e.offset_high = static_cast<u32>((address >> 32) & 0xFFFFFFFF);
    e.zero        = 0;
}

} // namespace

namespace idt {

void init() {
    for (int i = 0; i < 256; ++i) set_gate(i, isr_default, 0, 0);
    for (int i = 0; i < 48; ++i) set_gate(i, g_stubs[i], 0, 0);
    set_gate(128, isr_128, 0, 3);
    for (int i = 0; i < 8; ++i) set_gate(64 + i, g_test_stubs[i], 0, 0);
    set_gate(smp::IPI_VECTOR, isr_80, 0, 0);
    set_gate(smp::SCHED_TIMER_VECTOR, isr_81, 0, 0);
    for (int i = 0; i < idt::MSI_VECTOR_COUNT; ++i) {
        set_gate(idt::MSI_VECTOR_BASE + i, g_msi_stubs[i], 0, 0);
    }

    g_idt_ptr.limit = static_cast<u16>(sizeof(g_idt) - 1);
    g_idt_ptr.base  = reinterpret_cast<u64>(&g_idt[0]);
    reload();
}

void reload() {
    asm volatile("lidt %0" : : "m"(g_idt_ptr) : "memory");
}

bool register_handler(u8 vector, Handler handler) {
    if (vector < 64 || vector > 71 || handler == nullptr) return false;
    g_handlers[vector] = handler;
    return true;
}

void unregister_handler(u8 vector) {
    if (vector >= 64 && vector <= 71) g_handlers[vector] = nullptr;
}

bool handler_installed(u8 vector) {
    return vector >= 64 && vector <= 71 && g_handlers[vector] != nullptr;
}

u8 allocate_msi_vectors(u8 count) {
    if (count == 0 || count > MSI_VECTOR_COUNT) return 0;
    for (u8 base = 0; base <= MSI_VECTOR_COUNT - count; ++base) {
        bool available = true;
        for (u8 i = 0; i < count; ++i) {
            if (g_msi_vector_used[base + i]) {
                available = false;
                break;
            }
        }
        if (!available) continue;
        for (u8 i = 0; i < count; ++i) g_msi_vector_used[base + i] = true;
        return static_cast<u8>(MSI_VECTOR_BASE + base);
    }
    return 0;
}

u8 allocate_msi_vectors_aligned(u8 count) {
    if (count == 0 || (count & (count - 1)) != 0 ||
        count > MSI_VECTOR_COUNT) {
        return 0;
    }
    // Stepping by `count` keeps the base naturally aligned to the block size.
    for (u8 base = 0; base < MSI_VECTOR_COUNT; base += count) {
        bool available = true;
        for (u8 i = 0; i < count; ++i) {
            if (g_msi_vector_used[base + i]) {
                available = false;
                break;
            }
        }
        if (!available) continue;
        for (u8 i = 0; i < count; ++i) g_msi_vector_used[base + i] = true;
        return static_cast<u8>(MSI_VECTOR_BASE + base);
    }
    return 0;
}

void release_msi_vectors(u8 base, u8 count) {
    if (base < MSI_VECTOR_BASE ||
        base >= MSI_VECTOR_BASE + MSI_VECTOR_COUNT || count == 0 ||
        count > MSI_VECTOR_COUNT) {
        return;
    }
    const u8 index = static_cast<u8>(base - MSI_VECTOR_BASE);
    if (index + count > MSI_VECTOR_COUNT) return;
    for (u8 i = 0; i < count; ++i) {
        g_msi_vector_used[index + i] = false;
        g_msi_handlers[index + i] = nullptr;
    }
}

bool register_msi_handler(u8 vector, Handler handler) {
    if (handler == nullptr || vector < MSI_VECTOR_BASE ||
        vector >= MSI_VECTOR_BASE + MSI_VECTOR_COUNT) {
        return false;
    }
    g_msi_handlers[vector - MSI_VECTOR_BASE] = handler;
    return true;
}

void unregister_msi_handler(u8 vector) {
    if (vector < MSI_VECTOR_BASE ||
        vector >= MSI_VECTOR_BASE + MSI_VECTOR_COUNT) {
        return;
    }
    g_msi_handlers[vector - MSI_VECTOR_BASE] = nullptr;
}

bool register_pic_handler(u8 irq, Handler handler) {
    if (irq >= 16 || handler == nullptr || g_pic_handlers[irq] != nullptr) {
        return false;
    }
    g_pic_handlers[irq] = handler;
    return true;
}

void unregister_pic_handler(u8 irq) {
    if (irq < 16) g_pic_handlers[irq] = nullptr;
}

} // namespace idt

extern "C" void isr_dispatch(InterruptFrame* frame) {
    if (frame->vector >= 64 && frame->vector <= 71) {
        const idt::Handler handler = g_handlers[frame->vector];
        if (handler != nullptr) {
            handler(frame);
            return;
        }
    }
    if (frame->vector == 128) {
        user::handle_syscall(frame);
        return;
    }

    if (frame->vector == smp::IPI_VECTOR) {
        smp::on_ipi();
        apic::eoi();
        return;
    }

    // APs use their local APIC timer for preemption; the PIT remains the
    // global clock and keeps driving the BSP tick.
    if (frame->vector == smp::SCHED_TIMER_VECTOR) {
        task::tick();
        apic::eoi();
        return;
    }

    // MSI vectors are delivered by the LAPIC, never by the PIC. The handler
    // writes LAPIC EOI itself; a spurious delivery still needs an EOI so the
    // APIC does not stay stuck in-service.
    if (frame->vector >= idt::MSI_VECTOR_BASE &&
        frame->vector < idt::MSI_VECTOR_BASE + idt::MSI_VECTOR_COUNT) {
        const idt::Handler handler =
            g_msi_handlers[frame->vector - idt::MSI_VECTOR_BASE];
        if (handler != nullptr) handler(frame);
        else apic::eoi();
        return;
    }

    if (frame->vector < 32) {
        u64 cr2 = 0;
        if (frame->vector == 14) {
            asm volatile("mov %%cr2, %0" : "=r"(cr2));
        }
        if ((frame->cs & 3) == 3 && user::active()) {
            user::fault(frame->vector, frame->error, frame->rip, cr2);
            return;
        }
        panic_report::halt_frame(static_cast<panic_report::Code>(
                              static_cast<u32>(panic_report::DIVIDE_BY_ZERO) +
                              static_cast<u32>(frame->vector)),
                          frame,
                          "CPU exception %llu (%s), error=%llu, cr2=0x%llx",
               static_cast<unsigned long long>(frame->vector),
               exception_name(frame->vector),
               static_cast<unsigned long long>(frame->error),
               static_cast<unsigned long long>(cr2));
    }

    if (frame->vector >= 32 && frame->vector < 48) {
        const u8 irq = static_cast<u8>(frame->vector - 32);
        if (irq == 0) timer::on_irq();
        else if (irq == 1) keyboard::on_irq();
        else if (irq < 16 && g_pic_handlers[irq] != nullptr) {
            g_pic_handlers[irq](frame);
        }
        pic::send_eoi(irq);
        return;
    }

    panic_report::halt_frame(panic_report::UNEXPECTED_INTERRUPT, frame,
                      "unexpected interrupt vector %llu at rip=0x%llx",
           static_cast<unsigned long long>(frame->vector),
           static_cast<unsigned long long>(frame->rip));
}

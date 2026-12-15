/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/panic.h"
#include "arch/arch.h"
#include "arch/io.h"
#include "arch/paging.h"
#include "console/console.h"
#include "core/log.h"
#include "smp/smp.h"
#include <cstdarg>

namespace {

// Replace with the real documentation site when it is deployed.  The code is
// appended so the final URL points directly at the matching explanation.
constexpr const char* PANIC_URL = "https://wnkaos.example/panic/";

const char* const kCodeNames[panic_report::CODE_COUNT] = {
    "GENERIC_PANIC",          "DIVIDE_BY_ZERO",         "DEBUG_EXCEPTION",
    "NMI",                    "BREAKPOINT",             "OVERFLOW",
    "BOUND_RANGE",            "INVALID_OPCODE",         "DEVICE_NOT_AVAILABLE",
    "DOUBLE_FAULT",           "COPROCESSOR_OVERRUN",    "INVALID_TSS",
    "SEGMENT_NOT_PRESENT",    "STACK_SEGMENT_FAULT",    "GENERAL_PROTECTION",
    "PAGE_FAULT",             "RESERVED_15",            "FPU_EXCEPTION",
    "ALIGNMENT_CHECK",        "MACHINE_CHECK",          "SIMD_EXCEPTION",
    "VIRTUALIZATION_EXCEPTION", "CONTROL_PROTECTION",   "RESERVED_22",
    "RESERVED_23",            "RESERVED_24",            "RESERVED_25",
    "RESERVED_26",            "RESERVED_27",            "HYPERVISOR_EXCEPTION",
    "VMM_COMMUNICATION",      "SECURITY_EXCEPTION",     "RESERVED_31",
    "HEAP_CORRUPTION",        "HEAP_EXHAUSTION",        "INVALID_FREE",
    "STACK_SMASHING",         "PAGING_ERROR",           "BAD_BOOTINFO",
    "WATCHDOG_FAILURE",       "PURE_VIRTUAL_CALL",      "UNEXPECTED_INTERRUPT",
    "USER_FAULT",             "SYSCALL_FAILURE",        "VFS_FAILURE",
    "ELF_LOAD_FAILURE",       "SMP_FAILURE",            "SCHEDULER_FAILURE",
    "TIMER_FAILURE",          "APIC_FAILURE",           "DEVICE_FAILURE",
    "USB_FAILURE",            "STORAGE_FAILURE",        "DESCRIPTOR_FAILURE",
    "MEMORY_MAP_FAILURE",     "INITRD_FAILURE",         "MODULE_FAILURE",
    "LDSSFWO_FAILURE",        "SECURITY_FAILURE",       "UNREACHABLE_STATE",
};

const char* const kReasons[panic_report::CODE_COUNT] = {
    "Unspecified kernel panic; no precise component reported.",
    "Integer division by zero.",
    "Debug exception triggered.",
    "Non-maskable interrupt reported.",
    "INT3 executed in kernel mode.",
    "INTO detected signed overflow.",
    "BOUND operand outside limits.",
    "CPU could not decode instruction.",
    "x87/SIMD state unavailable.",
    "Double fault while handling exception.",
    "Legacy x87 segment limit violated.",
    "Invalid TSS descriptor or stack.",
    "Required segment not present.",
    "Stack access violated segment limit.",
    "Memory/privilege rule violated.",
    "Address unmapped or protection violated.",
    "Reserved vector 15.",
    "Unmasked x87 FPU error.",
    "Misaligned memory access.",
    "CPU detected hardware fault.",
    "Unmasked SSE/AVX exception.",
    "Virtualization instruction failed.",
    "Indirect branch/shadow stack check failed.",
    "Reserved vector 22.",
    "Reserved vector 23.",
    "Reserved vector 24.",
    "Reserved vector 25.",
    "Reserved vector 26.",
    "Reserved vector 27.",
    "VMM event could not be handled.",
    "Hypercall interface fault.",
    "CPU security policy violation.",
    "Reserved vector 31.",
    "Heap header or payload overwritten.",
    "Kernel allocator could not allocate.",
    "Bad pointer or double free in kfree().",
    "Stack canary detected buffer overflow.",
    "Page-table or identity mapping failed.",
    "WnkaBTIN validation failed.",
    "Required watchdog heartbeat missed.",
    "Abstract virtual method invoked.",
    "Interrupt had no expected handler.",
    "Unrecoverable user exception reached kernel.",
    "Syscall path detected invalid state.",
    "Filesystem operation failed.",
    "User ELF validation/load failed.",
    "WnkaBTIN handoff or AP startup failed.",
    "Per-CPU scheduler state inconsistent.",
    "Timer source could not be programmed.",
    "LAPIC/IOAPIC configuration failed.",
    "Core platform device fatal error.",
    "USB/HID transfer failed.",
    "AHCI/block I/O fatal error.",
    "File descriptor invariant violated.",
    "Firmware memory map unusable.",
    "InitRD missing or corrupt.",
    "Module validation or load failed.",
    "LDSSFWO shim state invalid.",
    "Access-control check failed.",
    "Execution reached impossible state.",
};

static_assert(sizeof(kCodeNames) / sizeof(kCodeNames[0]) == panic_report::CODE_COUNT);
static_assert(sizeof(kReasons) / sizeof(kReasons[0]) == panic_report::CODE_COUNT);

u32 code_index(panic_report::Code code) {
    const u32 value = static_cast<u32>(code);
    if (value < panic_report::FIRST_CODE || value > panic_report::LAST_CODE) {
        return 0;
    }
    return value - panic_report::FIRST_CODE;
}

const char* code_name(panic_report::Code code) {
    return kCodeNames[code_index(code)];
}

const char* code_reason(panic_report::Code code) {
    return kReasons[code_index(code)];
}

bool contains(const char* text, const char* needle) {
    if (text == nullptr || needle == nullptr) return false;
    for (; *text != '\0'; ++text) {
        const char* t = text;
        const char* n = needle;
        while (*n != '\0' && *t == *n) {
            ++t;
            ++n;
        }
        if (*n == '\0') return true;
    }
    return false;
}

panic_report::Code code_from_message(const char* message) {
    if (contains(message, "heap corruption")) return panic_report::HEAP_CORRUPTION;
    if (contains(message, "out of heap memory")) return panic_report::HEAP_EXHAUSTION;
    if (contains(message, "double free") || contains(message, "invalid block")) {
        return panic_report::INVALID_FREE;
    }
    if (contains(message, "stack smashing")) return panic_report::STACK_SMASHING;
    if (contains(message, "paging:")) return panic_report::PAGING_ERROR;
    if (contains(message, "WnkaBTIN")) return panic_report::BAD_BOOTINFO;
    if (contains(message, "watchdog")) return panic_report::WATCHDOG_FAILURE;
    if (contains(message, "pure_virtual")) return panic_report::PURE_VIRTUAL_CALL;
    return panic_report::GENERIC_PANIC;
}

u64 read_cr0() {
    u64 value = 0;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

u64 read_cr2() {
    u64 value = 0;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

u64 read_cr3() {
    u64 value = 0;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

u64 read_cr4() {
    u64 value = 0;
    asm volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

u64 read_dr(u8 index) {
    u64 value = 0;
    switch (index) {
        case 0: asm volatile("mov %%dr0, %0" : "=r"(value)); break;
        case 1: asm volatile("mov %%dr1, %0" : "=r"(value)); break;
        case 2: asm volatile("mov %%dr2, %0" : "=r"(value)); break;
        case 3: asm volatile("mov %%dr3, %0" : "=r"(value)); break;
        // DR4/DR5 are architecturally reserved when CR4.DE=1 and a read
        // raises #GP, so capture_state() handles them without touching them.
        case 6: asm volatile("mov %%dr6, %0" : "=r"(value)); break;
        default: asm volatile("mov %%dr7, %0" : "=r"(value)); break;
    }
    return value;
}

struct MachineState {
    u64 rip;
    u64 rsp;
    u64 rbp;
    u64 rflags;
    u64 cs;
    u32 cpl;
    u32 cpu;
    u64 cr0;
    u64 cr2;
    u64 cr3;
    u64 cr4;
    u64 dr[8];
};

MachineState capture_state(const InterruptFrame* frame) {
    MachineState state = {};
    if (frame != nullptr) {
        state.rip = frame->rip;
        state.rsp = frame->rsp;
        state.rbp = frame->rbp;
        state.rflags = frame->rflags;
        state.cs = frame->cs;
        state.cpl = static_cast<u32>(frame->cs & 3);
    } else {
        asm volatile("mov %%rsp, %0" : "=r"(state.rsp));
        asm volatile("mov %%rbp, %0" : "=r"(state.rbp));
        asm volatile("pushfq\n\tpopq %0" : "=r"(state.rflags));
        u16 cs = 0;
        asm volatile("mov %%cs, %0" : "=r"(cs));
        state.cs = cs;
        state.cpl = cs & 3;
        state.rip = reinterpret_cast<u64>(__builtin_return_address(0));
    }
    state.cpu = smp::current_cpu_index();
    state.cr0 = read_cr0();
    state.cr2 = read_cr2();
    state.cr3 = read_cr3();
    state.cr4 = read_cr4();
    state.dr[0] = read_dr(0);
    state.dr[1] = read_dr(1);
    state.dr[2] = read_dr(2);
    state.dr[3] = read_dr(3);
    state.dr[6] = read_dr(6);
    state.dr[7] = read_dr(7);
    // With CR4.DE=1, DR4/DR5 are reserved.  With DE=0 they alias DR6/DR7.
    const bool de_enabled = (state.cr4 & (1u << 2)) != 0;
    state.dr[4] = de_enabled ? 0 : state.dr[6];
    state.dr[5] = de_enabled ? 0 : state.dr[7];
    return state;
}

bool high_half(u64 address) {
    return address >= 0xffff800000000000ULL;
}

// paging::is_mapped() only accepts low canonical addresses.  Kernel stacks
// live in the high half, which maps the same physical pages, so check the
// sign-extended low alias instead.
bool mapped_kernel(u64 address) {
    return paging::is_mapped(high_half(address)
                                 ? (address - paging::KERNEL_VMA)
                                 : address);
}

void dump_stack(const MachineState& state) {
    log::printf("stack :");
    if (!high_half(state.rsp)) {
        log::printf(" rsp=0x%llx invalid\n",
                    static_cast<unsigned long long>(state.rsp));
        return;
    }
    for (int i = -2; i < 2; ++i) {
        if ((i + 2) != 0 && ((i + 2) % 2) == 0) log::printf("\n       ");
        const u64 address = state.rsp + static_cast<u64>(i) * 8;
        if (!mapped_kernel(address) || !mapped_kernel(address + 7)) {
            log::printf(" 0x%llx:unmapped", static_cast<unsigned long long>(address));
            continue;
        }
        const u64 value = *reinterpret_cast<const u64*>(address);
        log::printf(" 0x%llx:0x%llx", static_cast<unsigned long long>(address),
                    static_cast<unsigned long long>(value));
    }
    log::printf("\n");
}

void dump_frame_chain(const MachineState& state) {
    log::printf("frames:");
    if (!high_half(state.rbp)) {
        log::printf(" rbp=0x%llx invalid\n",
                    static_cast<unsigned long long>(state.rbp));
        return;
    }
    u64 frame_address = state.rbp;
    for (int i = 0; i < 1; ++i) {
        if (!mapped_kernel(frame_address) ||
            !mapped_kernel(frame_address + 15)) {
            log::printf(" rbp=0x%llx unmapped",
                        static_cast<unsigned long long>(frame_address));
            break;
        }
        const u64* base = reinterpret_cast<const u64*>(frame_address);
        log::printf("%s rbp=0x%llx ret=0x%llx", i == 0 ? "" : " ->",
                    static_cast<unsigned long long>(frame_address),
                    static_cast<unsigned long long>(base[1]));
        const u64 next = base[0];
        if (!high_half(next) || next == frame_address) break;
        frame_address = next;
    }
    log::printf("\n");
}

[[noreturn]] void vhalt(panic_report::Code code, const InterruptFrame* frame,
                        const char* fmt, va_list ap) {
    interrupts_disable();
    // One clean report is easier to read than a timestamp on every line.
    log::timestamp(false);
    const MachineState state = capture_state(frame);

    log::printf("\n!!! KERNEL PANIC !!!\n:-(\n");
    log::printf("CPU%u CPL%u rip=0x%llx\n", state.cpu, state.cpl,
                static_cast<unsigned long long>(state.rip));
    log::printf("Error code: %u (%s)\n",
                static_cast<unsigned>(static_cast<u32>(code)), code_name(code));
    log::printf("Reason for a halt: %s\n", code_reason(code));
    log::printf("Context: ");
    log::vprintf(fmt, ap);
    log::printf("\n");

    if (frame != nullptr) {
        log::printf("regs  : rax=%llx rbx=%llx rcx=%llx\n",
                    static_cast<unsigned long long>(frame->rax),
                    static_cast<unsigned long long>(frame->rbx),
                    static_cast<unsigned long long>(frame->rcx));
        log::printf("        rdx=%llx rsi=%llx rdi=%llx\n",
                    static_cast<unsigned long long>(frame->rdx),
                    static_cast<unsigned long long>(frame->rsi),
                    static_cast<unsigned long long>(frame->rdi));
        log::printf("        r8=%llx r9=%llx r10=%llx r11=%llx\n",
                    static_cast<unsigned long long>(frame->r8),
                    static_cast<unsigned long long>(frame->r9),
                    static_cast<unsigned long long>(frame->r10),
                    static_cast<unsigned long long>(frame->r11));
        log::printf("        r12=%llx r13=%llx r14=%llx r15=%llx\n",
                    static_cast<unsigned long long>(frame->r12),
                    static_cast<unsigned long long>(frame->r13),
                    static_cast<unsigned long long>(frame->r14),
                    static_cast<unsigned long long>(frame->r15));
    } else {
        log::printf("regs  : no interrupt frame\n");
    }
    log::printf("addr  : rsp=%llx rbp=%llx flags=%llx\n",
                static_cast<unsigned long long>(state.rsp),
                static_cast<unsigned long long>(state.rbp),
                static_cast<unsigned long long>(state.rflags));
    log::printf("ctl   : cr0=%llx cr2=%llx cr3=%llx cr4=%llx\n",
                static_cast<unsigned long long>(state.cr0),
                static_cast<unsigned long long>(state.cr2),
                static_cast<unsigned long long>(state.cr3),
                static_cast<unsigned long long>(state.cr4));
    log::printf("dbg   : dr0=%llx dr1=%llx dr2=%llx dr3=%llx\n",
                static_cast<unsigned long long>(state.dr[0]),
                static_cast<unsigned long long>(state.dr[1]),
                static_cast<unsigned long long>(state.dr[2]),
                static_cast<unsigned long long>(state.dr[3]));
    log::printf("        dr6=%llx dr7=%llx%s\n",
                static_cast<unsigned long long>(state.dr[6]),
                static_cast<unsigned long long>(state.dr[7]),
                (state.cr4 & (1u << 2)) != 0 ? " (dr4/5 reserved)" : "");
    dump_stack(state);
    dump_frame_chain(state);

    log::printf("The system encountered an error; more details can be found at:\n");
    log::printf("  %s%u\n", PANIC_URL,
                static_cast<unsigned>(static_cast<u32>(code)));
    log::printf("System halt\n");
    console::flush();
    for (;;) cpu_halt();
}

} // namespace

namespace panic_report {

[[noreturn]] void halt(Code code, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vhalt(code, nullptr, fmt, ap);
    va_end(ap);
}

[[noreturn]] void halt_frame(Code code, const InterruptFrame* frame,
                             const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vhalt(code, frame, fmt, ap);
    va_end(ap);
}

} // namespace panic_report

[[noreturn]] void panicf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vhalt(code_from_message(fmt), nullptr, fmt, ap);
    va_end(ap);
}

[[noreturn]] void panic(const char* message) {
    panic_report::halt(code_from_message(message), "%s", message);
}

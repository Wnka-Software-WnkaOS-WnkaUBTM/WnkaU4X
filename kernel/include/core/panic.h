/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include <cstdarg>

struct InterruptFrame;

// Stable panic IDs.  Keeping them in one enum makes the on-screen report and
// the future error-code lookup page use the same numbers.
namespace panic_report {

enum Code : u32 {
    GENERIC_PANIC          = 50,
    DIVIDE_BY_ZERO         = 51,
    DEBUG_EXCEPTION        = 52,
    NMI                    = 53,
    BREAKPOINT             = 54,
    OVERFLOW               = 55,
    BOUND_RANGE            = 56,
    INVALID_OPCODE         = 57,
    DEVICE_NOT_AVAILABLE   = 58,
    DOUBLE_FAULT           = 59,
    COPROCESSOR_OVERRUN    = 60,
    INVALID_TSS            = 61,
    SEGMENT_NOT_PRESENT    = 62,
    STACK_SEGMENT_FAULT    = 63,
    GENERAL_PROTECTION     = 64,
    PAGE_FAULT             = 65,
    RESERVED_15            = 66,
    FPU_EXCEPTION          = 67,
    ALIGNMENT_CHECK        = 68,
    MACHINE_CHECK          = 69,
    SIMD_EXCEPTION         = 70,
    VIRTUALIZATION_EXCEPTION = 71,
    CONTROL_PROTECTION     = 72,
    RESERVED_22            = 73,
    RESERVED_23            = 74,
    RESERVED_24            = 75,
    RESERVED_25            = 76,
    RESERVED_26            = 77,
    RESERVED_27            = 78,
    HYPERVISOR_EXCEPTION   = 79,
    VMM_COMMUNICATION      = 80,
    SECURITY_EXCEPTION     = 81,
    RESERVED_31            = 82,
    HEAP_CORRUPTION        = 83,
    HEAP_EXHAUSTION        = 84,
    INVALID_FREE           = 85,
    STACK_SMASHING         = 86,
    PAGING_ERROR           = 87,
    BAD_BOOTINFO           = 88,
    WATCHDOG_FAILURE       = 89,
    PURE_VIRTUAL_CALL      = 90,
    UNEXPECTED_INTERRUPT   = 91,
    USER_FAULT             = 92,
    SYSCALL_FAILURE        = 93,
    VFS_FAILURE            = 94,
    ELF_LOAD_FAILURE       = 95,
    SMP_FAILURE            = 96,
    SCHEDULER_FAILURE      = 97,
    TIMER_FAILURE          = 98,
    APIC_FAILURE           = 99,
    DEVICE_FAILURE         = 100,
    USB_FAILURE            = 101,
    STORAGE_FAILURE        = 102,
    DESCRIPTOR_FAILURE     = 103,
    MEMORY_MAP_FAILURE     = 104,
    INITRD_FAILURE         = 105,
    MODULE_FAILURE         = 106,
    LDSSFWO_FAILURE        = 107,
    SECURITY_FAILURE       = 108,
    UNREACHABLE_STATE      = 109,
};

constexpr u32 FIRST_CODE = 50;
constexpr u32 LAST_CODE = 109;
constexpr u32 CODE_COUNT = LAST_CODE - FIRST_CODE + 1;

[[noreturn]] __attribute__((format(printf, 2, 3)))
void halt(Code code, const char* fmt, ...);

[[noreturn]] __attribute__((format(printf, 3, 4)))
void halt_frame(Code code, const InterruptFrame* frame, const char* fmt, ...);

} // namespace panic_report

[[noreturn]] __attribute__((format(printf, 1, 2))) void panicf(const char* fmt, ...);
[[noreturn]] void panic(const char* message);

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "fs/procfs.h"
#include "arch/arch.h"
#include "boot/kernel.h"
#include "core/version.h"
#include "fs/vfs.h"
#include "mm/mm.h"
#include "module/kmodd.h"
#include "smp/smp.h"

namespace procfs {

namespace {

bool append_text(u8* buffer, usize capacity, usize& pos, const char* text) {
    while (*text != '\0') {
        if (pos >= capacity) return false;
        buffer[pos++] = static_cast<u8>(*text++);
    }
    return true;
}

bool append_decimal(u8* buffer, usize capacity, usize& pos, u64 value) {
    char digits[20];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    } while (value != 0);

    if (count > capacity - pos) return false;
    while (count != 0) buffer[pos++] = static_cast<u8>(digits[--count]);
    return true;
}

// BootInfo stores CPU strings in fixed-size NUL/padded arrays.
bool append_fixed(u8* buffer, usize capacity, usize& pos,
                  const u8* text, usize length) {
    while (length != 0 && (text[length - 1] == 0 || text[length - 1] == ' ')) {
        --length;
    }
    for (usize i = 0; i < length; ++i) {
        if (pos >= capacity) return false;
        buffer[pos++] = text[i];
    }
    return true;
}

// A single line, matching the shape of Linux /proc/version closely enough for
// fprintf/fgets-style consumers.  The release/build strings are the same ones
// reported by uname(2).
usize generate_version(u8* buffer, usize capacity) {
    usize pos = 0;
    if (!append_text(buffer, capacity, pos, "Linux version ") ||
        !append_text(buffer, capacity, pos, version::RELEASE) ||
        !append_text(buffer, capacity, pos, " (") ||
        !append_text(buffer, capacity, pos, version::BUILD) ||
        !append_text(buffer, capacity, pos, ") x86_64\n")) {
        return 0;
    }
    return pos;
}

// Linux exposes "%.2f %.2f\n": uptime, then idle time.  fscanf("%lf") in the
// test program consumes the first field; the second stays available as 0.00.
usize generate_uptime(u8* buffer, usize capacity) {
    const u64 nanoseconds = timer::ticks_ns();
    const u64 seconds = nanoseconds / 1000000000ull;
    const u64 hundredths = (nanoseconds % 1000000000ull) / 10000000ull;

    usize pos = 0;
    if (!append_decimal(buffer, capacity, pos, seconds) ||
        !append_text(buffer, capacity, pos, ".") ||
        !append_decimal(buffer, capacity, pos, hundredths / 10) ||
        !append_decimal(buffer, capacity, pos, hundredths % 10) ||
        !append_text(buffer, capacity, pos, " 0.00\n")) {
        return 0;
    }
    return pos;
}

// Minimal fields consumed by fetch-style programs: model name, core count and
// a vendor line.  Values come from the untouched BootInfo CPU description.
usize generate_cpuinfo(u8* buffer, usize capacity) {
    const wnk::CpuHardwareInfo* cpu = kernel::cpu_hardware();
    const u8* vendor = reinterpret_cast<const u8*>("Wnka");
    usize vendor_length = 4;
    const u8* brand = reinterpret_cast<const u8*>("Wnka CPU");
    usize brand_length = 8;
    u64 features = 0;
    if (cpu != nullptr) {
        vendor = cpu->vendor;
        vendor_length = sizeof(cpu->vendor);
        brand = cpu->brand;
        brand_length = sizeof(cpu->brand);
        features = cpu->features;
    }
    const u64 cpus = smp::online_cpus();

    usize pos = 0;
    if (!append_text(buffer, capacity, pos, "processor\t: 0\n") ||
        !append_text(buffer, capacity, pos, "vendor_id\t: ") ||
        !append_fixed(buffer, capacity, pos, vendor, vendor_length) ||
        !append_text(buffer, capacity, pos, "\nmodel name\t: ") ||
        !append_fixed(buffer, capacity, pos, brand, brand_length) ||
        !append_text(buffer, capacity, pos, "\nsiblings\t: ") ||
        !append_decimal(buffer, capacity, pos, cpus) ||
        !append_text(buffer, capacity, pos, "\ncpu cores\t: ") ||
        !append_decimal(buffer, capacity, pos, cpus) ||
        !append_text(buffer, capacity, pos, "\nflags\t\t: ") ||
        !append_decimal(buffer, capacity, pos, features) ||
        !append_text(buffer, capacity, pos, "\n")) {
        return 0;
    }
    // Linux repeats a processor entry for every CPU; fetch tools count those
    // lines instead of reading the "siblings" field.
    for (u64 cpu_id = 1; cpu_id < cpus; ++cpu_id) {
        if (!append_text(buffer, capacity, pos, "processor\t: ") ||
            !append_decimal(buffer, capacity, pos, cpu_id) ||
            !append_text(buffer, capacity, pos, "\n")) {
            return 0;
        }
    }
    return pos;
}

// sysinfo(2) and fetch tools both expect the usual MemTotal/MemFree keys.
usize generate_meminfo(u8* buffer, usize capacity) {
    const u64 total_kb = static_cast<u64>(phys::total_pages()) * 4;
    const u64 free_kb = static_cast<u64>(phys::free_pages()) * 4;

    usize pos = 0;
    if (!append_text(buffer, capacity, pos, "MemTotal:        ") ||
        !append_decimal(buffer, capacity, pos, total_kb) ||
        !append_text(buffer, capacity, pos, " kB\nMemFree:         ") ||
        !append_decimal(buffer, capacity, pos, free_kb) ||
        !append_text(buffer, capacity, pos, " kB\nMemAvailable:    ") ||
        !append_decimal(buffer, capacity, pos, free_kb) ||
        !append_text(buffer, capacity, pos, " kB\n")) {
        return 0;
    }
    return pos;
}

} // namespace

void init() {
    vfs::add_dynamic_file("/proc/version", generate_version);
    vfs::add_dynamic_file("/proc/uptime", generate_uptime);
    vfs::add_dynamic_file("/proc/modules", kmodd::generate_proc);
    vfs::add_dynamic_file("/proc/cpuinfo", generate_cpuinfo);
    vfs::add_dynamic_file("/proc/meminfo", generate_meminfo);
}

} // namespace procfs

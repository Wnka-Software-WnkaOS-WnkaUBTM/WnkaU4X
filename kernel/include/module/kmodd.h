/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"
#include "core/types.h"

// KmodD consumes raw module blobs supplied by WnkaUBTM through BootInfo.
// It is deliberately not LDSSFWO/LSSFWO: no Linux module syscall is emulated.
// The accepted payload is the small WKMOD binary format documented in
// docs/KMODD.md and built with GNU as + ld + tools/build-kmods.sh.
namespace kmodd {

constexpr u32 ABI_VERSION = 1;
constexpr usize MAX_MODULES = 8; // matches WnkaUBTM's MAX_MODULES

// Stable ABI passed to every module entry point in %rdi.  Offsets are part of
// the contract; the GNU as module calls the log callback through +16.
struct WNK_PACKED Context {
    u64 abi_version;
    u64 handle;
    u64 log; // void (*)(const char* text, u64 length)
    u64 reserved[5];
};
static_assert(sizeof(Context) == 64);

// Scans BootInfo, validates all ranges and starts the daemon task.  Must run
// after paging/phys/heap and after sysdev::init(), so modules can register
// drivers during load.
void init(const wnk::BootInfo& bi);

usize count();
usize loaded_count();
usize pending_count();
int daemon_pid();

bool name_at(usize index, char* buffer, usize capacity);
// state is one of "pending", "loaded", "failed" or "other".
bool describe(usize index, char* name, usize name_capacity,
              char* state, usize state_capacity, u64* size, i64* result);
usize find(const char* name);

bool load(usize index);
bool unload(usize index);
// Completed synchronously by the daemon, but also callable from the shell.
void process_pending();

// Copies the textual answer produced by the module's optional info callback.
bool module_info(usize index, char* buffer, usize capacity, usize* written);

// Read-only /proc/modules generator.
usize generate_proc(u8* buffer, usize capacity);

} // namespace kmodd

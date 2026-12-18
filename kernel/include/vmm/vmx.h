/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

namespace vmm {

// True when the current CPU advertises Intel VMX (CPUID.1:ECX.VMX).
bool available();

// Enable VMX on the calling CPU and load a fresh VMCS.  Must be called with
// interrupts disabled and only from the BSP for now.
bool init();

// Run a minimal 64-bit guest that loads a magic value into RAX and executes
// VMCALL.  Returns true when the VM exit was caused by that hypercall with the
// expected value.  Used by `vmm selftest` and tools/test-vmx.sh.
bool selftest();

// Leave VMX operation on the calling CPU.
void shutdown();

} // namespace vmm

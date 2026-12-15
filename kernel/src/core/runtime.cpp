/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/io.h"
#include "mm/mm.h"
#include "core/panic.h"

// C++ runtime glue for a freestanding kernel.

void* operator new(usize size) {
    void* p = heap::kmalloc(size);
    if (p == nullptr) panic("operator new: out of heap memory");
    return p;
}

void* operator new[](usize size) {
    void* p = heap::kmalloc(size);
    if (p == nullptr) panic("operator new[]: out of heap memory");
    return p;
}

void operator delete(void* p) noexcept { heap::kfree(p); }
void operator delete[](void* p) noexcept { heap::kfree(p); }
void operator delete(void* p, usize) noexcept { heap::kfree(p); }
void operator delete[](void* p, usize) noexcept { heap::kfree(p); }

extern "C" void __cxa_pure_virtual() {
    panic("__cxa_pure_virtual");
}

extern "C" int __cxa_atexit(void (*)(void*), void*, void*) {
    return 0;
}

extern "C" void __cxa_finalize(void*) {}

extern "C" int __cxa_guard_acquire(u64*) { return 1; }
extern "C" void __cxa_guard_release(u64*) {}
extern "C" void __cxa_guard_abort(u64*) {}

extern "C" void __stack_chk_fail() {
    panic("stack smashing detected");
}

void* __dso_handle = nullptr;

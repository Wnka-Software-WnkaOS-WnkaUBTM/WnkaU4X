/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Tiny kernel spinlock.  Interrupts are disabled for the critical section and
// the previous RFLAGS value is stored in the lock itself, so the same lock can
// be used from any CPU without per-CPU storage.  No recursion, no blocking.
struct SpinLock {
    volatile bool locked = false;
    u64 flags = 0;
};

inline void spinlock_lock(SpinLock* lock) {
    u64 flags;
    asm volatile("pushfq\n\tpopq %0\n\tcli" : "=r"(flags) : : "memory");
    while (__atomic_test_and_set(&lock->locked, __ATOMIC_ACQUIRE)) {
        asm volatile("pause" : : : "memory");
    }
    lock->flags = flags;
}

inline void spinlock_unlock(SpinLock* lock) {
    const u64 flags = lock->flags;
    __atomic_clear(&lock->locked, __ATOMIC_RELEASE);
    asm volatile("pushq %0\n\tpopfq" : : "r"(flags) : "memory");
}

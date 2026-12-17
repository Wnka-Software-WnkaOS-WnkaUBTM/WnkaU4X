/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/io.h"
#include "core/log.h"
#include "task/task.h"
#include "user/syscall.h"
#include "user/user.h"

namespace {

constexpr u32 PIT_FREQUENCY = 1193182;
constexpr u16 PIT_CHANNEL0  = 0x40;
constexpr u16 PIT_COMMAND   = 0x43;

volatile u64 g_ticks = 0;
u32 g_hz = 100;

} // namespace

namespace timer {

void init(u32 hz) {
    if (hz == 0) hz = 100;
    g_hz = hz;
    u32 divisor = PIT_FREQUENCY / hz;
    if (divisor == 0) divisor = 1;
    if (divisor > 0xFFFF) divisor = 0xFFFF;

    outb(PIT_COMMAND, 0x36); // channel 0, lo/hi byte, mode 3, binary
    outb(PIT_CHANNEL0, static_cast<u8>(divisor & 0xFF));
    outb(PIT_CHANNEL0, static_cast<u8>((divisor >> 8) & 0xFF));
    pic::unmask(0);
}

u64 ticks() {
    return g_ticks;
}

u32 frequency() {
    return g_hz;
}

u64 ticks_ns() {
    return ticks() * 1000000000 / frequency();
}

u64 read_tsc() {
    unsigned lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}

void on_irq() {
    g_ticks = g_ticks + 1;
    // While a user program runs, ^C terminates it.  In the shell the flag is
    // left pending so the shell input loop can act on it (kill background
    // jobs) instead of the timer silently consuming it.
    // With a PTY-attached shell, Ctrl+C travels as 0x03 through the terminal
    // and is handled there.  Never terminate an arbitrary active user process
    // (xserver, TinyWM or the terminal host) from the timer in that case.
    if (user::active() && keyboard::check_ctrl_c() &&
        __atomic_load_n(&syscall::g_shell_bridge_count, __ATOMIC_ACQUIRE) == 0) {
        log::printf("\n^C received, terminating user process.\n");
        user::terminate(-130);
    }
    // User programs are real tasks now: their address spaces and TLS live in
    // the scheduler state, so they must be preempted like any other task.
    task::tick();
}

} // namespace timer

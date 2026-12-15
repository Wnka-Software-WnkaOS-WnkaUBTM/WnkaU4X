/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "task/task.h"

// Software watchdog subsystem.  Clients register a heartbeat deadline; the
// watchdog checks deadlines from the PIT tick but only logs there.  A panic
// is deferred to the shell loop, so no complex work happens in IRQ context.
// The first missed deadline is never fatal.
namespace watchdog {

enum class Mode : u8 {
    Monitor,
    Panic,
};

struct Info {
    bool enabled = false;
    Mode mode = Mode::Monitor;
    u32 timeout_ms = 5000;
    u32 missed_count = 0;
    u32 client_count = 0;
    u32 panic_reports = 0;
};

void init();
bool enable();
void disable();
void set_timeout(u32 milliseconds);
void set_mode(Mode mode);
bool set_client_timeout(i32 client, u32 milliseconds);

// Returns a client id (>= 0) or -1.  Client 0 is reserved for the shell.
i32 register_client(const char* name, u32 timeout_ms);
bool kick(i32 client);
bool unregister(i32 client);

// Called from the PIT handler: compares deadlines and logs, nothing more.
void check();

// Called from the shell loop: raises a panic only after repeated confirmed
// misses and only in panic mode.
void handle_pending();

// Regression check: registers a client that is already expired, verifies
// detection, then removes it.  Returns true when detection worked.
bool self_test();

// Realistic hang test: starts a task that stops kicking its heartbeat client.
// The watchdog detects the missed deadline from the PIT tick.  Call
// stop_hang_test() to kill the task and remove the client.
i32 start_hang_test(u32 timeout_ms, task::Pid& pid_out);
void stop_hang_test();
bool hang_test_active();

// Panic-mode verification.  panic_mode_test() simulates the shell stopping
// its heartbeat, verifies that repeated misses arm the deferred panic, then
// restores state (non-destructive).  panic_fire() runs the same sequence and
// actually invokes handle_pending(), so it halts the machine.
bool panic_mode_test();
void panic_fire();
bool panic_pending();

const Info& info();
void print();

} // namespace watchdog
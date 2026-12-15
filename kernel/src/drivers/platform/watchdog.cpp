/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/watchdog.h"
#include "arch/arch.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/string.h"
#include "task/task.h"

namespace {

constexpr i32 MAX_CLIENTS = 16;
constexpr u32 CONFIRM_MISSES = 3;

struct Client {
    bool used = false;
    char name[32] = {};
    u32 timeout_ms = 0;
    u64 last_kick = 0;
    u64 last_report = 0;
    bool timed_out = false;
};

Client g_clients[MAX_CLIENTS];
watchdog::Info g_info;
bool g_panic_pending = false;
bool g_initialized = false;
i32 g_test_client = -1;
task::Pid g_test_pid = -1;

void hang_test_task() {
    // Deliberately never kicks its watchdog client: this is a real task whose
    // heartbeat stops, not a fabricated timestamp.
    for (;;) {
        if (task::kill_pending()) break;
        task::sleep_ticks(1);
    }
    task::exit(0);
}

u64 now_ms() {
    const u64 hz = timer::frequency();
    if (hz == 0) return 0;
    return timer::ticks() * 1000 / hz;
}

} // namespace

namespace watchdog {

void init() {
    if (g_initialized) return;
    g_initialized = true;
    // Shell heartbeat: the shell kicks it on every command.
    g_clients[0].used = true;
    memcpy(g_clients[0].name, "shell", 6);
    g_clients[0].timeout_ms = g_info.timeout_ms;
    g_clients[0].last_kick = now_ms();
    g_info.client_count = 1;
}

bool enable() {
    init();
    g_info.enabled = true;
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        g_clients[i].last_kick = now_ms();
        g_clients[i].last_report = 0;
        g_clients[i].timed_out = false;
    }
    g_info.missed_count = 0;
    g_info.panic_reports = 0;
    return true;
}

void disable() {
    g_info.enabled = false;
    g_panic_pending = false;
}

void set_timeout(u32 milliseconds) {
    if (milliseconds < 50) milliseconds = 50;
    g_info.timeout_ms = milliseconds;
    g_clients[0].timeout_ms = milliseconds;
}

void set_mode(Mode mode) { g_info.mode = mode; }

bool set_client_timeout(i32 client_id, u32 milliseconds) {
    if (client_id < 0 || client_id >= MAX_CLIENTS ||
        !g_clients[client_id].used || milliseconds == 0) {
        return false;
    }
    g_clients[client_id].timeout_ms = milliseconds;
    return true;
}

i32 register_client(const char* name, u32 timeout_ms) {
    init();
    if (timeout_ms == 0 || name == nullptr) return -1;
    for (int i = 1; i < MAX_CLIENTS; ++i) {
        if (g_clients[i].used) continue;
        Client& client = g_clients[i];
        client.used = true;
        usize pos = 0;
        while (pos + 1 < sizeof(client.name) && name[pos] != '\0') {
            client.name[pos] = name[pos];
            ++pos;
        }
        client.name[pos] = '\0';
        client.timeout_ms = timeout_ms;
        client.last_kick = now_ms();
        client.last_report = 0;
        client.timed_out = false;
        ++g_info.client_count;
        return i;
    }
    return -1;
}

bool kick(i32 client_id) {
    if (client_id < 0 || client_id >= MAX_CLIENTS ||
        !g_clients[client_id].used) {
        return false;
    }
    g_clients[client_id].last_kick = now_ms();
    g_clients[client_id].last_report = 0;
    if (g_clients[client_id].timed_out) {
        g_clients[client_id].timed_out = false;
        log::printf("[watchdog] client '%s' recovered\n",
                    g_clients[client_id].name);
    }
    return true;
}

bool unregister(i32 client_id) {
    if (client_id <= 0 || client_id >= MAX_CLIENTS ||
        !g_clients[client_id].used) {
        return false;
    }
    g_clients[client_id] = Client{};
    --g_info.client_count;
    return true;
}

void check() {
    if (!g_info.enabled) return;
    const u64 now = now_ms();
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        Client& client = g_clients[i];
        if (!client.used || client.timeout_ms == 0) continue;
        if (now - client.last_kick < client.timeout_ms) continue;
        // Report at most once per timeout period: the PIT calls check()
        // 100 times per second, so a naive counter would run away.
        bool due = client.last_report == 0 ||
                         now - client.last_report >= client.timeout_ms;
        if (!client.timed_out) {
            client.timed_out = true;
            due = true;
        }
        if (due) {
            client.last_report = now;
            if (g_info.missed_count < 1000) ++g_info.missed_count;
            log::printf("[watchdog] client '%s' missed heartbeat "
                        "(%u ms timeout)\n",
                        client.name, client.timeout_ms);
            if (g_info.missed_count >= CONFIRM_MISSES &&
                g_info.mode == Mode::Panic) {
                ++g_info.panic_reports;
                g_panic_pending = true;
            }
        }
        // Keep the deadline in the past without growing the time delta.
        client.last_kick = now - client.timeout_ms;
    }
}

void handle_pending() {
    if (!g_panic_pending || g_info.mode != Mode::Panic) return;
    g_panic_pending = false;
    panic("watchdog: confirmed repeated heartbeat failure");
}

bool self_test() {
    const i32 client = register_client("selftest", 1);
    if (client < 0) return false;
    const u64 start = now_ms();
    while (now_ms() - start < 5) {
        asm volatile("hlt" : : : "memory");
    }
    const bool was_enabled = g_info.enabled;
    g_info.enabled = true;
    const u32 before = g_info.missed_count;
    check();
    check(); // second call marks the first miss as confirmed
    const bool detected = g_clients[client].timed_out &&
                          g_info.missed_count > before;
    g_info.missed_count = before;
    g_clients[client].last_report = 0;
    unregister(client);
    g_info.enabled = was_enabled;
    log::printf("[watchdog] self-test: %s\n", detected ? "detected" : "FAILED");
    return detected;
}

i32 start_hang_test(u32 timeout_ms, task::Pid& pid_out) {
    if (g_test_client >= 0) return -1;
    const i32 client = register_client("hangtest", timeout_ms == 0 ? 200 : timeout_ms);
    if (client < 0) return -1;
    task::Task* task = task::create(hang_test_task, task::Priority::Low);
    if (task == nullptr) {
        unregister(client);
        return -1;
    }
    g_test_client = client;
    g_test_pid = task->pid;
    pid_out = task->pid;
    log::printf("[watchdog] hang test: task %d, client '%s', timeout %u ms\n",
                g_test_pid, g_clients[client].name,
                g_clients[client].timeout_ms);
    return client;
}

void stop_hang_test() {
    if (g_test_client < 0) return;
    if (g_test_pid >= 0) task::kill(g_test_pid);
    kick(g_test_client);
    unregister(g_test_client);
    g_test_client = -1;
    g_test_pid = -1;
    log::printf("[watchdog] hang test stopped\n");
}

bool hang_test_active() { return g_test_client >= 0; }

bool panic_pending() { return g_panic_pending; }

static bool arm_panic_from_shell_stall() {
    init();
    const bool was_enabled = g_info.enabled;
    if (!was_enabled) enable();
    set_mode(Mode::Panic);

    // Simulate the shell no longer servicing its watchdog client.
    Client& shell = g_clients[0];
    shell.last_kick = now_ms() - g_info.timeout_ms - 1;
    shell.timed_out = false;
    shell.last_report = 0;
    g_info.missed_count = 0;

    for (u32 i = 0; i < CONFIRM_MISSES; ++i) {
        shell.last_report = 0; // each call represents a new timeout period
        check();
    }
    return g_panic_pending;
}

bool panic_mode_test() {
    const bool armed = arm_panic_from_shell_stall();
    log::printf("[watchdog] panic-mode test: %s "
                "(shell heartbeat stopped, %u confirmed misses)\n",
                armed ? "panic armed" : "FAILED", g_info.missed_count);
    // Restore a healthy state without raising the panic.
    g_panic_pending = false;
    set_mode(Mode::Monitor);
    kick(0);
    g_info.missed_count = 0;
    g_info.panic_reports = 0;
    return armed;
}

void panic_fire() {
    init();
    if (!arm_panic_from_shell_stall()) {
        log::printf("[watchdog] panic-fire: failed to arm\n");
        return;
    }
    handle_pending();
}

const Info& info() {
    init();
    return g_info;
}

void print() {
    init();
    log::printf("Watchdog   : %s, mode=%s, timeout=%u ms, clients=%u\n",
                g_info.enabled ? "enabled" : "disabled",
                g_info.mode == Mode::Monitor ? "monitor" : "panic",
                g_info.timeout_ms,
                static_cast<unsigned>(g_info.client_count));
    log::printf("Misses     : %u (confirmed misses required for panic: %u)\n",
                g_info.missed_count, CONFIRM_MISSES);
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (!g_clients[i].used) continue;
        log::printf("  [%d] %-12s timeout=%-6u %s\n", i, g_clients[i].name,
                    g_clients[i].timeout_ms,
                    g_clients[i].timed_out ? "TIMED OUT" : "ok");
    }
}

} // namespace watchdog
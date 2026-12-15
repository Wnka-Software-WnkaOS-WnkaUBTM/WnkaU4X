/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace diskops {

struct State {
    bool active = false;
    const char* name = nullptr;
    u32 percent = 0;
    u64 done = 0;
    u64 total = 0;
    bool shutdown_pending = false; // poweroff/reboot requested while active
    bool shutdown_reboot = false;
};

void begin(const char* name, u64 total);
void progress(u64 done, u64 total);
void end();
bool active();
State snapshot();
void request_shutdown(bool reboot);
bool shutdown_requested();
bool shutdown_is_reboot();
void clear_shutdown_request();
// Polls input during a long disk operation; sets pending shutdown on Ctrl+P
// (poweroff) or Ctrl+R (reboot). Safe to call frequently.
void poll_shutdown_hotkey();

// RAII guard for disk operations.
struct Guard {
    bool owned = false;
    explicit Guard(const char* name, u64 total) {
        if (!active()) {
            begin(name, total);
            owned = true;
        }
    }
    void finish() {
        if (owned) {
            end();
            owned = false;
        }
    }
    ~Guard() { finish(); }
};

} // namespace diskops

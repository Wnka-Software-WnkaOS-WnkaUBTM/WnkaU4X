/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "types.h"

namespace wpm {

struct Options {
    bool yes = false;
    bool logs = true;       // -l / default on
    bool no_logs = false;   // -dl
    bool auto_update = false; // -aru
    bool disable_auto_update = false; // -daru
    const char* auto_update_day = nullptr;
};

void run(int argc, char** argv);

} // namespace wpm

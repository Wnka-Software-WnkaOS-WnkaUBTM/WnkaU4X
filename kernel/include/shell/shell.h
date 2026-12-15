/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace shell {

WNK_NORETURN void run();

// Runs the same command engine with input/output bound to the calling task's
// PTY (installed by SYS_WNKA_SHELL).  Returns when `exit` is typed so the
// syscall can unwind the terminal child.
void run_attached();

} // namespace shell

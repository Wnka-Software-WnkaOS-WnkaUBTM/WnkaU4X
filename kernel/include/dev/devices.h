/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

// LSSFWO device namespace (/dev/null, /dev/zero, /dev/urandom, /dev/rtc,
// /dev/tty).  These are VFS device nodes, not ports of Linux drivers.
namespace vfs {
struct Node;
}

namespace devices {

void init();
bool is_tty_node(const vfs::Node* node);

} // namespace devices

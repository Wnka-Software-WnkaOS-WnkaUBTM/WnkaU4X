/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

// Minimal proc-style virtual files exposed through the normal VFS paths.
namespace procfs {

// Registers /proc/version, /proc/uptime, /proc/modules, /proc/cpuinfo and
// /proc/meminfo as read-only dynamic files.  Their definitions survive root
// switches, so every VFS root exposes the same paths.
void init();

} // namespace procfs

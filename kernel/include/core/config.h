/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Minimal key=value configuration files stored in the VFS.
//
// Each line is `key=value`; blank lines and lines starting with '#' are
// ignored.  Values are trimmed of surrounding whitespace.  Reading and
// writing go through the VFS, so initrd configs are loaded read-only until
// they are edited (then copy-on-write keeps the change in RAM).

namespace config {

// Registry of the system configuration files known to `config list`.
usize known_count();
const char* known_path(usize index);

// Reads `key` from `path`.  Returns false when the file, key or buffer is
// missing/too small.  Unknown keys do not modify `out`.
bool read_value(const char* path, const char* key, char* out, usize capacity);

// Typed helpers with fallbacks for missing files or invalid values.
bool read_bool(const char* path, const char* key, bool fallback);
i32 read_int(const char* path, const char* key, i32 fallback);

// Rewrites `key=value` in `path`, appending it when absent or replacing the
// existing assignment.  Other keys and comments are preserved.  The change
// lives in the VFS (RAM) only.
bool write_value(const char* path, const char* key, const char* value);

// Prints every known config file and whether it exists.
void list();

} // namespace config

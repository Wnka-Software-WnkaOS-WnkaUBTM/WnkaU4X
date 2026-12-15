/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

// Full-screen console text editor for WKernelU4X.
//
// Opens `path` from the VFS (a missing file starts a new buffer) and returns
// true if the buffer was saved at least once, false if the user quit without
// saving.  The editor uses only console text output, so it works with or
// without a graphical framebuffer.
namespace editor {

bool run(const char* path);

} // namespace editor
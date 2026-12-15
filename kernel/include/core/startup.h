/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

namespace startup {

// Detect an installed WnkaOS on disk (GPT p2 DATA with /INSTALLED marker)
// and switch the VFS root to that partition.  Skipped on live installation
// media (/install_files/payload present).  Returns true when root was switched.
bool adopt_installed_root();

} // namespace startup

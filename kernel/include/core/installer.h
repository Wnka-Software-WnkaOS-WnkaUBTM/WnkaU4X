/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "core/users.h"

namespace installer {

// Smallest target accepted by the installer.  The 128 MiB installation media
// is intentionally below this threshold, so it cannot be selected as a target.
constexpr u64 MIN_TARGET_SECTORS = (256ull * 1024 * 1024) / 512;

// Progress callback: phase text and a percentage in 0..100.
using ProgressFn = void (*)(const char* phase, u32 percent, void* context);

// One account requested by the installation wizard.  The password is used
// only while the record is being written; only its salted hash is stored.
struct AccountSpec {
    users::Level level;
    const char* name;
    const char* password;
    bool active = false;
};

struct Options {
    bool dry_run = false;
    bool update_esp = true;
    bool update_data = true;
    bool keep_cfg = true;   // when updating data: keep existing /cfg if present
    bool backup = true;     // backup key ESP files before overwrite
    bool verbose = true;
    u32 esp_part = 1;
    u32 data_part = 2;
};

// Explains why `block_index` cannot be used as an installation target.
// Returns true when the disk is usable and leaves `reason` empty.
bool check_target(usize block_index, char* reason, usize capacity);

// Installs the system from /install_files/payload to the given block device:
// GPT with a 128 MiB ESP (p1) and a data partition (p2), FAT32 on both,
// bootloader/kernel/initrd/boot.cfg on the ESP.  When `accounts` is non-null,
// those records are created on the data partition under /sys/users.
bool install(usize block_index, ProgressFn progress, void* context,
             const AccountSpec* accounts = nullptr, usize account_count = 0,
             u32 data_partitions = 1, const Options* options = nullptr);

// Updates an existing installed system on the given block device without
// repartitioning/formatting. Mounts existing ESP/data partitions,
// updates selected components. Preserves /sys/users and user data.
bool update(usize block_index, ProgressFn progress, void* context,
            const Options* options = nullptr);

} // namespace installer

/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// System accounts and path-based access control.
//
// Accounts live on the persistent data partition under /sys/users.  Each
// access level has its own group directory:
//
//   /sys/users/root/<name>.usr
//   /sys/users/user/<name>.usr
//   /sys/users/lite-user/<name>.usr
//   /sys/users/sys_acc/<name>.usr      (wss / TrustedInstaller-like account)
//
// The record is salted: SHA-256 for root/user/lite-user, SHA-512 for wss.
// wss passwords are exactly 12 characters; the other levels need at least 8.
//
// The active-user config lives at:
//   /sys/users/config/users/configu.cfg
// (relative to the installed data volume root; after p2 becomes / it is the
// same absolute path).
namespace users {

enum class Level : u32 {
    LiteUser = 0,
    User = 1,
    Root = 2,
    Wss = 3, // system security service account; unrestricted
};

enum class Access : u32 {
    Read,
    Write,
    Execute,
    Admin,
};

constexpr usize NAME_CAPACITY = 32;
constexpr usize PASSWORD_CAPACITY = 64;
constexpr const char* STORE_PATH = "/sys/users";
constexpr const char* STORE_MARKER = ".wnka-users";
constexpr const char* HOME_DIRECTORY = "home";
constexpr const char* CONFIG_PATH = "/sys/users/config/users/configu.cfg";

struct Session {
    Level level;
    bool authenticated;
    char name[NAME_CAPACITY];
};

// The active console session.  Before login it is an unauthenticated root
// session, which keeps the live installer media usable without accounts.
Session& session();
void initialize();

const char* level_name(Level level);
const char* level_group(Level level);
bool level_from_name(const char* text, Level& out);

// Active account-store base.  Normally /sys/users.  For old installs where
// records live at the volume root (/.wnka-users), this returns "/".
const char* store_base();

// True when the persistent store is mounted and contains at least one account.
bool accounts_present();

// Mounts the data partition at /sys/users when it carries account records, or
// accepts the current root when it already contains accounts (installed root).
// Tries partition 2 on every block device so the boot disk is found without
// relying on firmware device paths.  Returns true when a store is available.
bool mount_store();

// Loads /sys/users/config/users/configu.cfg (active user/group/shell).  Safe
// to call before authentication; returns false when missing/invalid.
bool load_boot_config();
bool has_boot_config();
const char* configured_user();
Level configured_level();
const char* configured_shell();

// Expands the configured shell template into a prompt prefix (no trailing
// space).  %u -> username, %g -> group.  If no %u and the username is not
// already present, the username is appended.  Empty/missing template uses
// '#' for root/wss and '~' for user/lite-user.
void format_prompt(const char* user, Level level, const char* shell_template,
                   char* out, usize capacity);

// Verifies a password and, on success, replaces the active session.
bool login(const char* name, const char* password);

// Interactive login on the text console.  Returns immediately when the
// system has no accounts (live media).  When a valid active-user config is
// present, asks only for that user's password.
bool login_prompt();

// Creates an account below `base` (runtime: /sys/users, installer: the
// mounted target data partition).  Returns false and fills `error` on
// validation or I/O failure.
bool create_account(const char* base, Level level, const char* name,
                    const char* password, char* error, usize capacity);

// Path-based policy used by the VFS.  `path` may be relative.
bool check_path(const char* path, Access access);
bool can_access(Level level, const char* user, const char* path, Access access);

// Shell helpers: true when the current session has at least `minimum`.
bool require(Level minimum);

// Prints the accounts below `base`; returns the number found.
usize list_accounts(const char* base);

} // namespace users

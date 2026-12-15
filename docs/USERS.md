<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# User accounts and access levels

WnkaOS has four access levels.  Three of them are ordinary user accounts;
`wss` is the Wnka Security System account, the kernel's own safety service
(comparable to Windows TrustedInstaller).  It runs in ring 0, is not meant for
interactive use, and can inspect or delete everything, including files that
`root` may not touch.

| Level       | Group directory          | Password hash | Minimum password | Intended use |
|-------------|--------------------------|---------------|------------------|--------------|
| `lite-user` | `/sys/users/lite-user/`  | SHA-256       | 8 characters     | least privilege: own home and non-critical nodes |
| `user`      | `/sys/users/user/`       | SHA-256       | 8 characters     | normal account, own home plus writable `/tmp`, `/mnt`, `/data` |
| `root`      | `/sys/users/root/`       | SHA-256       | 8 characters     | administrative account, almost everything except protected system files |
| `wss`       | `/sys/users/sys_acc/`    | SHA-512       | exactly 12 chars  | security service account, unrestricted |

Passwords are never stored in clear text.  Each record stores a 16-byte random
salt and the SHA-2 digest of `salt || password`.  `wss` uses SHA-512 and is the
only level with a fixed password length (exactly 12 characters); the other
levels use SHA-256 and accept at least 8 characters.

## Record format

An account is a plain text file `<name>.usr` in its group directory:

```
name=alice
level=root
alg=sha256
salt=<32 hex characters>
hash=<64 or 128 hex characters>
```

The store root carries a `.wnka-users` marker.  On an installed system the
account store lives on the DATA partition (GPT p2) under `/sys/users/`.  After
boot the kernel switches root to p2, so the same path is visible as
`/sys/users/...` on the running system.

## Active user config

The installer writes the active login configuration to:

```
/sys/users/config/users/configu.cfg
```

Format:

```
# WnkaOS active user configuration
GROUP=root
USER=alice
SHELL=#
```

Rules:

- `GROUP` is the access level/group: `root`, `user`, `lite-user`, `sys_acc`
  (`wss` is also accepted).  Case-insensitive.
- `USER` is the active account name.
- `SHELL` is the prompt prefix/template.  `%u` expands to the user name and
  `%g` expands to the group name.  If the template contains no `%u` and does
  not already contain the user name, the user name is appended.
- The final prompt is `<expanded>> ` (a trailing space is added by the shell).
  Examples: `SHELL=~` + user `alice` => `~alice> `; `SHELL=#alice` => `#alice> `.
- Default prefix when `SHELL` is empty: `#` for `root`/`wss`, `~` for
  `user`/`lite-user`.

The config is loaded at boot before authentication because a non-root session
may not read `/sys/users`.  If the config is absent, invalid, or names a missing
account, the normal `login:` / `password:` prompt is used (no lockout).

## Boot flow

1. The kernel starts with an unauthenticated internal `root` session.
2. `startup::adopt_installed_root()` detects live install media
   (`/install_files/payload`).  On live media it keeps the ramdisk root.  On an
   installed disk it finds GPT p2 (basic data) with the installed marker
   (`INSTALLED` in raw FAT, visible as `/installed` through the VFS), mounts it
   as the VFS root, and the system runs from the disk.
3. `users::mount_store()` accepts accounts already present on the current root
   (new layout under `/sys/users`, or old root-level stores for backward
   compatibility).  It is skipped on live install media.
4. `users::load_boot_config()` caches `/sys/users/config/users/configu.cfg`.
5. `shell::run()` calls `users::login_prompt()`.  When accounts exist and a
   valid active-user config is present, the shell asks only for that user's
   password.  Otherwise it asks for `login:` and `password:`.  Without accounts
   (live media / `install -y` with no `-u`) it starts the shell immediately.

## Path policy

`vfs` asks `users::check_path()` before every read, write, create, remove,
rename, mount or `switch_root`.  The effective rules are:

- `wss`: allowed everywhere.
- own home (`/home/<name>` or `/sys/users/home/<name>`): full access.
- system trees (`/bin`, `/lib`, `/lib64`, `/boot`, `/EFI`, `/sys`, `/proc`,
  `/kernel`, `/usr`): readable and executable by everyone, writable only by
  `wss`.
- `/root` and other users' homes: `root` and `wss` only.
- `/sys/users` (account database): `root` and `wss`; the `sys_acc` subtree is
  `wss` only.
- `/log`: readable by everyone, writable by `root`/`wss`.
- `/tmp`, `/mnt`, `/data`, `/media`: writable by `user` and above.
- everything else: read for everyone, write for `root`/`wss`.

The live/kernel session before login is unrestricted; this is required for
installation and bootstrapping and is not available after a real login.

## Shell commands

| Command | Description |
|---------|-------------|
| `users [base]` | list accounts in the active store (or an explicit base) |
| `useradd <level> <name> <password> [store]` | create an account |
| `login <name> [password]` | authenticate; prompts for the password when omitted |
| `logout` | drop the current login and return to the login prompt |
| `whoami` | show the active name and level |

Examples:

```
useradd root alice correcthorse
useradd lite-user bob hunter22
useradd wss guard 123456789012
```

`wss` accepts only one account per store.  The 12-character rule is enforced
before any file is written.

## Installer

`installer::install()` takes an optional array of `installer::AccountSpec`
records.  The console command supports creating accounts during installation:

```
install sda -y -u root:alice:rootpass123 -u user:bob:bobpass123 -a alice
```

Options:

- `-u level:name:password` - create an account (repeatable, max 8).  Levels:
  `root`, `user`, `lite-user`, `wss` (`sys_acc` accepted).
- `-a name` - active login user (default: first created account).

When running `install` without `-y`, the console asks for confirmation, then
interactively prompts for accounts in the same `level:name:password` format
(empty line finishes) and selects the active user.

`install sda -y` with no `-u` keeps working and installs with no accounts; the
installer prints a warning and the installed system boots without a login
prompt.

During installation the target DATA partition (p2) receives:

- `/sys/users/<group>/<name>.usr` account records
- `/sys/users/.wnka-users` marker
- `/sys/users/config/users/configu.cfg` active-user config
- `/bin/*` and support trees (`/tcc`, `/wblibc`, `/cfg`, `/etc`) copied from the
  live system
- `/sys/programs.version` marker

## Current limitations

- Home directories live in the account store (`/sys/users/home/<name>`).
- There is no password-change command yet.
- Per-user file ownership is path-based; the VFS node stores a mode but not a
  numeric uid.
- Old installs with root-level account records (before the `/sys/users` layout
  change) are accepted for login when mounted as root; new installs use the
  `/sys/users/...` layout.

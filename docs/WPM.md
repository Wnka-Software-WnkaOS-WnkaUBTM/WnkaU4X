<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# WPM (Wnka Packet Manager) — v0.01 (initial)

## Package format

Supported container (v0.01): **tar/ustar** (`.wpk` recommended, `.tar` also works).

Package contents:
- `package.wpkinf` (required) — package metadata (key=value)
- main install payload/files (binaries/scripts/assets)
- optional extra archives referenced by metadata

## .wpkinf (Wnka Packet Information)

Text file, `key=value`, `#` comments.

Example:

```ini
name=hello
version=1.0
arch=x86_64-v1
multi_arch=0
install_path=/bin
main=hello
requires=
min_ram_mb=16
min_disk_mb=1
console=1
gui=0
show_logs=1
compile=0
terminate_on_finish=0
extra_archives=ask
on_missing_dep=stop
on_arch_mismatch=stop
desc=Hello demo package
```

Fields:
- `name` — package name (required)
- `version` — version
- `arch` — target arch (`x86_64-v1|v2|v3|v4|any`)
- `multi_arch` — package contains multiple arch variants (`0/1`)
- `install_path` — where files are installed
- `main` — main installer/program file inside package
- `requires` — dependencies (comma/space separated names)
- `min_ram_mb`, `min_disk_mb` — system requirements
- `console`, `gui` — installer mode
- `show_logs` — show install logs
- `compile` — package needs compilation step
- `terminate_on_finish` — terminate program after finish
- `extra_archives` — `ask|auto|none` (when extra archives are outside package)
- `on_missing_dep` — `stop|warn|ignore`
- `on_arch_mismatch` — `stop|warn`
- `desc` — description

## Commands (v0.01)

- `wpm install <pkg.wpk>`
- `wpm remove <name>`
- `wpm remove-sd <name>`
- `wpm info <pkg.wpk|name>`
- `wpm ver`
- `wpm list`
- `wpm update` (stub)
- `wpm upgrade <name>` (stub)
- `wpm upgrade all system` / `wpm -UaS` (stub)
- `wpm back upgrade` (stub)
- `wpm update-info-data-bases` (stub)
- `wpm info mirrors` / `wpm update mirrors` / `wpm fix mirrors` (stubs)
- `wpm connect net` / `wpm unconnect net` (stubs, no network yet)

## Options

- `-l` logs on (default)
- `-dl` disable logs
- `-y` auto confirm
- `-aru <day>` auto-run updates (stub)
- `-daru` disable auto-run updates (stub)

## Notes

- v0.01 installs regular files from the tar package into `install_path` and records metadata in `/sys/wpm/installed/<name>.wpkinf`.
- Network/mirrors/real upgrade rollback are planned (no AF_INET stack yet).
- ZIP support is planned.

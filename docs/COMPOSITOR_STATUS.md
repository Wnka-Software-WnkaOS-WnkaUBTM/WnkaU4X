<!-- Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software -->
# Window Compositor WKernelU4X — architecture and Stage 2

> The compositor has been temporarily removed from the kernel: the console once
> again owns the GOP framebuffer directly, and userspace obtains it through
> LSSFWO `SYS_FB_INFO`/`SYS_FB_MAP`.
> The historical architecture and Stage 2 results are preserved below; there
> are currently no surface/window syscalls.

## Architecture clarifications

### 1. Occlusion coverage

A single `coverage: u8` (window counter) is incorrect: two partially overlapping
windows may not cover a tile. Model:

- tile coverage is a **64-bit mask** over 8×8 subcells (64×64 tile → 8×8=64);
- for a tile, windows are walked **top-down in z-order**, accumulating `u64 coverage`;
- for each window, the `mask` of its visible part in the tile is computed;
  `visible = mask & ~coverage`; if the window is opaque, `coverage |= mask`;
- early stop when `coverage == ~0ull` (full coverage).

Partially overlapping windows produce an incomplete mask and remain visible in
their uncovered portion. All windows are not sorted: the list in each grid cell
is maintained in `z_seq` order when z-order changes.

### 2. Surface budget

The budget is configurable: `/cfg/sys/gfx/surface.conf`, key `budget_mb`.
It defaults to `min(free RAM / 8, 16 MiB)` and is recomputed at initialization.
`can_alloc()` checks both the budget and `phys::free_pages()`; if resources are
insufficient, the surface stays in the `Empty`/`Solid` state — graceful
degradation, without a panic.

### 3. Empty / Solid

`Empty` and `Solid` have no `phys` and do not allocate a pixel buffer: `Solid`
stores only `u32 color`. `Raw` = one 4 KiB page. `RLE` (Stage 4) is applied only
when the compressed size is strictly smaller than raw; otherwise it stays Raw.

### 4. Rectangular present (research, not implemented in Stage 2)

`console::invalidate(top,bottom)` works row-by-row → extra bytes. It is proposed
to add a **new** API (without breaking the existing one):
`console::present_rect(x,y,w,h,src,stride)` — writes only the rectangle to the WC
framebuffer while updating the shadow at the same time, bypassing the
dirty-row bitmap. Stage 2 does not present anything; present will appear in
Stage 3.

### 5. Stress test

`wmdump stress` creates 1000 windows in one area, marks damage on a single tile,
and calls `clip::compute()`. Metrics: windows in cell, processed, drawn,
coverage early break. Check: when the top window fully covers the area,
drawn=1 and processed=1 thanks to the early break.

### 6. SMP readiness

A no-op `gfx::Guard`/`gfx::Lock` has been introduced — an interface for a future
spinlock. There are no real locks or interrupt disabling in Stage 2.

### 7. Ownership

- `Window` → one `surface::Handle{id,generation}`; access only via
  `surface::get(handle)`, which checks generation → use-after-free is excluded.
- `Surface` holds one reference to each `Tile`; external users go through
  `surface::acquire/release`; deletion when `refs == 0`.
- `Tile` is allocated from a static slab pool and returned there.

### 8. Geometry

`checked_rect()` rejects zero/overflowing sizes, clips the window to the screen;
fully off-screen windows get no grid cells but are kept.

## Stage 2 — implementations

Window Manager (1024 windows, intrusive z-list + spatial grid), Surface Manager
(Empty/Solid/Raw), Z-order cache (`z_seq`, version), Damage Tracker (tile bitmap
+ coalescing), Clipping Engine (u64 coverage, top-down walk, early break).

## Complexity estimates

| Operation | Complexity |
|---|---|
| create/destroy | O(cells covered), free-list O(1) |
| raise/lower | O(cells × depth), only when z changes |
| damage mark | O(tiles in rect), O(1) per tile |
| clip tile | O(W_t), with early break O(1) on full coverage |
| present (later) | O(dirty tiles), not O(screen) |

## Stage 2 — result

Implemented (new files `kernel/include/gfx/*`, `kernel/src/drivers/platform/*`):
- `comp_types`: validated geometry, screen clipping, tile coordinates;
- `surface_manager`: 1024 surfaces, 2048 tiles, Empty/Solid/Raw,
  configurable budget from `/cfg/sys/gfx/surface.conf`, physical addresses;
- `window_manager`: 1024 windows, intrusive z-list, spatial grid with 1-based
  references (16384), z_seq + version, bounds validation, handle/generation;
- `damage_tracker`: tile bitmap + coalescing queue;
- `clipping`: u64 coverage over 8×8 subcells, top-down walk, early break;
- `compositor` facade + shell commands `compstat/compstress/compbox/
  compdamage/compclip`.

QEMU tests (all PASS):
```
[surface] budget=16384 KiB, 1024 surfaces, 2048 tiles
[comp] Stage 2: 1280x800, 260 tiles, windows=1024
[clip] stress: created=1000 in_cell=1000 processed=1 visible=1 full=yes -> PASS
[clip] partial: visible=2 full=yes -> PASS
[comp] Stage 2 selftest: clip=ok cleanup=ok
compclip 0 0 -> in_cell=1 processed=1 visible=1
compstat -> windows=0 after stress (no leaks)
```
Regressions: msi/msix/ioapic, UHCI+HID ('a'), xHCI audit — PASS.

Fixed along the way: a 0-based value in 1-based free-list references (caused
writes before the array); the partial-test wait; a surface leak in the stress
test.

## Additional Stage 2 checks (PASS, 0 failures)

`s2test`: 1000 windows with 50% overlap, 1000 without overlap, random Z-order
(100 raise), 8×8 mask, geometry/move/z/delete changes, SurfaceHandle generation,
budget exhaustion. Bugs fixed: cell index 0 collided with the NONE sentinel,
`lower()` assigned a larger `z_seq`, surface leak.

## Stage 3 — implemented

- `console::present_rect(x,y,w,h,src,stride)` — a new API; the old
  `invalidate/flush` is unchanged; only the rectangle is copied into the shadow
  and FB.
- Incremental rendering over damaged tiles: `clip::compute` → `draw_mask` →
  a 16 KiB tile buffer → `present_rect`. `Solid` windows are filled with color,
  `Raw` are copied from the physical page, `Empty` — background.
- `wm::set_bounds/destroy/create/raise/lower` now mark damage, which gives
  correct restoration when windows are moved and closed.
- Metrics: `rdtsc` CPU ticks, bytes copied, tiles processed, windows
  processed/drawn, skipped frames.

## Real measurements (QEMU, `-icount shift=3`, TSC — not wall clock)

| Scenario | CPU ticks | Bytes | Tiles | Win proc | Win drawn |
|---|---|---|---|---|---|
| no damage | 168 | 0 | 0 | 0 | 0 |
| 10 windows / 4 damage | 536 496 | 12 288 | 3 | 3 | 3 |
| 100 windows / 8 damage | 821 520 | 10 240 | 5 | 5 | 5 |
| 1000 windows / 16 damage | 1 660 608 | 36 864 | 9 | 27 | 9 |
| 1000 windows / 900 damage | 21 994 136 | 301 056 | 132 | 154 | 136 |

Key point: with 1000 windows in the system, **27** were processed and **9**
drawn for 16 damaged tiles — not O(1000). The TSC in QEMU with icount is not
equal to real Core 2 Duo nanoseconds; absolute numbers are guest-dependent and
only comparable between scenarios in the same environment.

## Regressions Stage 3 (PASS)

`s2test`, `msi test`, `msix test`, `ioapic test`, UHCI+HID (report `00 00 04...`,
the `'a'` character in the shell).

## Plan for following stages (do not start without approval)

4: RLE/LRU/compression budget. 5: scheduler. 6: extended benchmarks.

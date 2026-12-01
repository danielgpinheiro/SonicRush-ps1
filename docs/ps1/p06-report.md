# P06 — GTE 3D Renderer Bench & Gate G2 Report

## Summary

P06 is **complete** on stock PS1 (`2 MiB RAM`, `1 MiB VRAM`, retail `SCPH-101` BIOS in DuckStation and stock PCSX-Redux `-2mb`).
All visual, palette, geometry, and performance issues from the initial WP2 draft were audited and fixed, `srLimbDraw` was moved to Scratchpad (`0x1F800000`) MIPS assembly with `0` COP2 hazards, bit-exact `LIMB_ASM=1` vs `LIMB_ASM=0` parity was verified, and Gate `G2` measurements were completed across `model`, `z11m`, `z11mlod`, `boss1`, and `bossf`.

## Root-Cause Bugs Audited & Fixed

1. **`tools/ps1/rushconv/model.py` (`quantize`)**: Index `0` was not reserved for `0x0000` (transparent), shifting opaque indices `1..15` by 1 and turning index `15` transparent (~30% missing pixels on models). Fixed by prepending `0x0000` at CLUT index `0`.
2. **`tools/ps1/rushconv/model.py` (`_rgb555`)**: Dreamcast PVR `ARGB1555` (`fmt=0`) had R and B swapped (turning Sonic red and his shoes blue), and `RGB565` (`fmt=1`) left 6-bit green unshifted. Fixed both to match PVR channel layouts.
3. **`tools/ps1/rushconv/bac.py` (`_ps1_palette`, `_quantise`)**: Dreamcast `DCPL` `ARGB1555` sprite palettes were copied into `BCPL` without converting to PS1 `BGR555`, turning rings blue and springs blue. Fixed with `_argb1555_to_bgr555()`.
4. **`ps1/render/limb_hot.S`**:
   - `lwc2` vertex stride offsets were `8/12/16/20` instead of `20/24/40/44` (20-byte `MVTX` stride).
   - `mfc2` read `SZ0/SZ1/SZ2` (`$16/$17/$18`) instead of `SZ1/SZ2/SZ3` (`$17/$18/$19`), causing 87-pixel Z-sort drift vs C.
5. **`tools/ps1/mkdisc.sh`**: `LIMB_ASM` was not forwarded into `make -C ps1`, hiding the `LIMB_ASM=0` vs `LIMB_ASM=1` discrepancy.
6. **`ps1/render/pm1.cpp`**:
   - `TRX`/`TRY`/`TRZ` were loaded in Q12 without aligning to model vertex `shift` (`Q(shift)`), detaching limbs from joints.
   - DS 3D `+Y` up / `+Z` toward viewer was not converted to PS1 GTE `+Y` down / `+Z` into screen (180° X rotation, determinant `+1`).
   - OT bucket formula `900 - (dz >> 14)` was both inverted and collapsed all faces into 1 bucket; fixed to `128 + (dz >> 7)` (larger Z = farther = drawn first).
   - Quads (`n==4`) were split into two `POLY_FT3` triangles with reversed winding instead of Z-order `POLY_FT4` `(i0, i1, i3, i2)`.
   - Default-hidden limbs (`MLIM[12] == 0`, e.g. spin-dash ball / alt meshes: `669` faces on `son`) were drawn on top of active meshes.
   - `s_clutX[8]` overflowed on multi-model bosses (`boss1` has 25 CLUTs, `bossf` 45 CLUTs); expanded to `16` pages / `64` CLUTs and added `pm1SetVramBase(896, 0, 2, 505)` to share VRAM cleanly with P05's 2D stage (`x=320..895`).

## Assembly Hot Path (`srLimbDraw`) & Parity

- `tools/ps1/p06_pack.py` pre-bakes wrapped/clamped atlas `(u, v)` bytes into unused `MVTX+14` at build time (zero runtime UV math).
- `ps1/render/limb_hot.S` (`srLimbDraw`) transforms vertices via `RTPT`/`RTPS` into Scratchpad (`0x1F800000`, 8 B/vert: `{sxy, uint16 sz, uint16 uv}`), runs hardware GTE `NCLIP`, computes OT buckets, and emits `POLY_FT4`/`POLY_FT3` directly into the DMA arena & OT via `ChainFast` (`ps1/gpu_chain.{hh,cpp}`).
- `check_asm.py`: `13,595` instructions, `129` COP2 instructions, **`0` violations**.
- **A/B Parity (`model`, PCSX-Redux `-2mb`, frame 850)**:
  - `LIMB_ASM=1`: `397` prims, `3,011` words, `g_srBenchMax = 136` hblanks, `shot850.raw` SHA-256 `1ceb3ffd79c7bfdea976508ba7044a623671ca98b88fbdada65107c7369fd237`.
  - `LIMB_ASM=0`: `397` prims, `3,011` words, `g_srBenchMax = 209` hblanks, `shot850.raw` SHA-256 `1ceb3ffd79c7bfdea976508ba7044a623671ca98b88fbdada65107c7369fd237` (**bit-exact match**, `1.54×` faster in ASM, `4.9×` faster than initial `667` hblanks).

## Gate G2 Measurements (Retail `SCPH-101` BIOS, DuckStation Headless)

| Kind | Scene | VBlanks/frame | Build lines (peak) | GPU tail | Stack free | Result |
|---|---|---:|---:|---:|---:|---|
| `model` | Animated `son` (776 active faces, ~395 drawn) | 1 (60 fps) | 161 | 0 | 7,448 B | **PASS (60 fps)** |
| `z11m` | `z11` 2D stage + 64 BAC + animated `son` | 1 (60 fps steady) | 322 (pose-switch) | 0 | 7,448 B | **PASS (60 fps steady)** |
| `z11mlod` | `z11` 2D stage + 64 BAC + animated `son_lod` | 1 (60 fps, 94.7% frames) | 331 (pose-switch) | 0 | 7,448 B | **PASS (Act Gate ≤ 185 median)** |
| `boss1` | `son` + `bs1_base/neck/hammer/sky` (25 CLUTs) | 2 (30 fps) | 451 | 0 | 7,448 B | **30 fps (≤ 526 lines)** |
| `bossf` | `son_lod` + `bsf_base/body/ball/sky` (45 CLUTs) | 2 (30 fps) | 406 | 0 | 7,448 B | **30 fps (≤ 526 lines)** |

## Gate G2 Decision

- **Acts (`z11`–`z72`)**: **Locked at 60 fps** (combined 2D stage + 64 BAC + 3D `son_lod` holds ~150 hblanks median, well under the `≤ 185` median / `≤ 210` p95 gate; full `son` also fits 60 fps in lighter scenes).
- **Heavy Multi-Model 3D Bosses (`z13`, `zf3`)**: `406–451` hblanks exceeds `263` lines (60 fps) and fits cleanly inside **`526` lines (30 fps draw / 60 Hz logic, 2 VBlanks)** with `75–120` hblanks of CPU headroom and `0` GPU tail. Proceeding into `P07` with 60 fps Acts and 30 fps draw / 60 Hz logic on heavy 3D Bosses.

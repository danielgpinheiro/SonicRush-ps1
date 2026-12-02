# P09 — First Playable Zone: 1:1 Dreamcast Leaf Storm (`z11`/`z12`) + Sonic & Blaze + Real BAC Objects & HUD Report

## Summary

P09 was rebuilt **1:1 against the Dreamcast port** from P04 through P09 on stock unmodified PlayStation 1 hardware (`2 MiB RAM`, `1 MiB VRAM`, `512 KiB SPU`, `2× CD`), replacing all earlier placeholder stage objects and text HUD with the **real Dreamcast C99 game modules** (`player/`, `camera/`, `zonefx/`, `objects/`, `ui/`), full BAC sprite atlases, and full 3D GTE player models with body/spin-ball switching, `.dca` animations, and `.dcv` visibility tracks.

### Root-Cause Fixes Across P04 → P09

1. **P04 3D Model Converter & Full Player/Sprite Packers (`tools/ps1/rushconv/model.py`, `tools/ps1/pack_player.py`, `tools/ps1/pack_leafstorm_spr.py`)**:
   - Fixed double-swapped quad winding on DS `_prim == 1` / `_prim == 3` quads in `rushconv/model.py`, `ps1/render/limb_hot.S`, and `ps1/render/pm1.cpp` (eliminating missing/bowtie polygons on Sonic & Blaze), and thresholded `ARGB4444` (`fmt=2`) alpha at `>= 6/15` for clean spin-ball transparency.
   - Added `tools/ps1/pack_player.py` packing both body + spin-ball (`son`+`son_ball` / `blz`+`blz_spin`), exact `animtab.bin` (`DCP_ANIMTAB_N = 0x68`), raw `son.dcv` (`DVIS`), and all character `.dca` animations (`DANI`: Q11 trans, Q14 unit quats, Q12 scale, 30 Hz keys with 60 Hz runtime nlerp).
   - Added `tools/ps1/pack_leafstorm_spr.py` trimming `objdata.bin` (`ROBJ v4`) to stages `0..1` (`z11`, `z12`) and packing all **56 Leaf Storm object + stage UI BACs** (`667` images, `10/13` 4bpp VRAM pages, `47` CLUTs incl. pre-baked `UI_VAR_GAUGE0..6`, `63,034 B` resident `VFS0+STBL`).
2. **P05 2D Stage Renderer (`ps1/render/stage.cpp`)**:
   - Moved `CHRE`/`CHRO` out of Scratchpad `0x1F800100` (which `pm1`/`limb_hot.S` overwrote every frame) into static RAM, eliminating checkerboard holes in Leaf Storm grass and vines.
   - Established a conflict-free 1 MiB VRAM layout clear of `FB1` (`y=256..495`): stage `CLUT` at `y=496`, `BGPL` at `y=497`, tinted `BGPL` at `y=498`, BAC sprite CLUTs at `y=499..504`, 3D model CLUTs at `y=505..511`, `BGCH` at `(448,0)`, 13 BAC 4bpp pages at `(320..767, 0..511)`, 32-slot stage block cache at `(768..895, 0..511)`, 3D player pages at `(896..1023, 0..255)`.
   - Fixed smooth 1-pixel `drawBg()` scrolling with exact Dreamcast `ZoneBg_Zone1_Update` parallax (`camX / 14`, `camY * 48 / (mapH - 192)`), switched flipped BG tiles from 2 `POLY_FT3` (14 words) to 1 `POLY_FT4` (9 words), vectorized `texUploadBlock` to 32-bit word ops with visible-block pinning + 1-block/frame lookahead pre-warming.
3. **P06 3D GTE Player Runtime (`ps1/render/pm1.{hh,cpp}`, `ps1/render/limb_hot.S`)**:
   - Implemented exact Dreamcast `dcp_model.c` scale & projection (`H = 166`, `PM_SCALE = 0x34cc`, rotated `PM_OFS_Y = -16`, exact `RotY * RotX * RotY * RotZ` order, `DCM_PAL_BB`/`BBY` axis-length preservation, `DCP_ANIMTAB_N = 104` table indexing).
   - Added pre-packed `s_gtePal[64][8]` registers, root-only `rootRot` propagation, 32-bit `qmul`, and division-free quaternion nlerp.
4. **P09 Full Dreamcast Engine Integration (`ps1/game/core.cpp`, `ps1/render/ps1_spr.{hh,cpp}`, `ps1/game/dc_stubs.c`, `dreamcast/game/ui/*.{h,c}`)**:
   - Linked real Dreamcast `camera/`, `zonefx/`, `objects/` (Leaf Storm gimmicks, springs, dash panels, vines, rings, Egg Pawns, Flappers, boost trails, decorations), and `ui/` (HUD, Tension Gauge, Title Card, Pause, Results, Game Over) directly into `SRUSH.EXE`.
   - Eliminated all MIPS COP1 FPU instructions and soft-float helpers (`0` COP1 instructions, `0` soft-float helpers) via `#ifdef __mips__` integer/Q8 UI coordinates (`320×240` native, `1x` crisp DS HUD in safe area `16..304 × 12..228`, `1.25x` screen art).
   - Deleted obsolete placeholder `ps1/game/stage_objs.{hh,cpp}` and `ps1/game/hud.{hh,cpp}`.
5. **Post-Playtest Visual Fidelity & 3D Shield Pass (`13981712`, `35177e55`)**:
   - **Running & high-speed braking animations**: Fixed `DCA_CF_ROT_MATRIX` (`flags & 1` = Q14 3×3 matrices) in `tools/ps1/pack_player.py` via Gram-Schmidt → Q14 unit quaternions (`det > 0.80`, dot tol `0.25`) + Q12 matrix fallback (`rm = 4/5`), wired `g_dcp_hooks.model_speed`, cached `invAcc` in Si3d joint scale propagation, and fixed even-length last-frame snapping (`f == nf - 1`) in `evalDaniAnimation()`.
   - **Boost aura, ring sparkles, monitor icons, Sonic upper-head polygons**: Added player-effect BAC slots (`{145,146,147,148,151}`) with `STP = 0x8000` CLUTs in `pack_leafstorm_spr.py`, enforced PS1 8-bit UV limits (`x+w <= 254, y+h <= 255`) in packer & `ps1_spr.cpp`, gave all 64 DS OAM orders distinct OT buckets (`0..63`), and added second-triangle `NCLIP(i1, i3, i2)` quad culling checks in both `limb_hot.S` and `pm1.cpp`.
   - **3D Barrier & Magnet shields + streamed VRAM upload**: Packed `eff_barrier` (model 2, stripping invisible `alpha=0` wireframe shell) and `eff_magnet` (model 3) into both Sonic and Blaze packs inside the existing 2 VRAM pages with `STP = 0x8000` CLUTs; added `emitEffectModel()` / `pm1DrawObjectModels()` supporting textured + untextured (`0xE1` + `POLY_F4`/`F3`) semi-transparent 3D rendering depth-sorted around Sonic; streamed `MTPG`/`MTPL` (`66 KiB`) straight from CD into VRAM via `pm1LoadResident()` + `pm1UploadFromCd()` (`SR_ARENA_PACK_BYTES = 472 KiB`, `SR_ARENA_POOL_BYTES = 500 KiB`, leaving ~`72 KiB` free heap so `playz11`, `playz12`, and `playblz` all boot `mod=1 obj=1 ui=1 vcache=1`).

## Verification Table

| Target / Check | Hardware / Emulator | Result | VBlanks/frame | Steady / Peak Lines | GPU Tail | Stack Free | Guard | Notes |
|---|---|---|---:|---:|---:|---:|---:|---|
| `playz11` (fastboot, 840f, `35177e55`) | DuckStation `SCPH-101` | **PASS** | 1 (60 fps) | 229 / 309 | 0 | 7,448 B | 0 | `mod=1 obj=1 ui=1 vcache=1`; 3D Sonic, 3D Barrier & Magnet shields, boost aura, ring sparkles, fast brake + smoke, full BAC HUD |
| `playz12` (fastboot, 840f, `35177e55`) | DuckStation `SCPH-101` | **PASS** | 1 (60 fps) | — / 311 | 0 | 7,448 B | 0 | `mod=1 obj=1 ui=1 vcache=1`; `z12` (`390×71`), Act 2 flowering vine pillar, monitor icons inside monitors, red spring, full BAC HUD |
| `playblz` (fastboot, 840f, `35177e55`) | DuckStation `SCPH-101` | **PASS** | 1 (60 fps) | — / 332 | 0 | 7,448 B | 0 | `mod=1 obj=1 ui=1 vcache=1`; Full 3D Blaze (`BLZ.PAK` + streamed VRAM) + Blaze `×3` HUD + fiery boost flames + 3D shields |
| `playz11` (750 vsyncs) | PCSX-Redux `-2mb` OpenBIOS | **PASS** | — | — | — | 7,356 B | 0 | `bootDone=1 pass=0x7f fail=0 mod=1 obj=1 ui=1 vcache=1` |
| `core`, `coreblz`, `corez12`, `coreblz12` | DuckStation `SCPH-101` | **PASS (4/4)** | 1 (60 fps) | 149–212 | 0 | 7,448 B | 0 | Bit-exact 600-tick CRC-32 parity (`bc771526`, `8dff5cc4`) |
| `host_tests.sh --ps1sim` | macOS host | **PASS (15/15)** | — | — | — | — | — | `0` failed across all 15 suites |
| `tests/ps1` unit tests | macOS host | **PASS (17/17)** | — | — | — | — | — | ROM guard + hook tests |
| `make -C ps1 dist` | Release disc | **PASS** | — | — | — | — | — | `0` test/perf/debug symbols |

## Static & Memory Hygiene (`playz11/srush.elf`)
- **Static footprint**: `text = 315 KiB`, `data = 20 KiB`, `bss = 1,321 KiB` (`__bss_end = 0x801ABDE4`, `80.5 KiB` free heap before `OverlaySlot` at `0x801C0000`).
- **`check_asm.py`**: `81,443` instructions, `140` COP2 instructions, **`0` violation(s)**.
- **`ovlgraph.py`**: **PASS** (`.testovl 16 bytes at 801c0000`).
- **COP1 / Soft-float scan**: **`0` COP1 FPU instructions**, **`0` soft-float helpers**.
- Per-run emulator dumps (`build/ps1/*/ds`, `build/ps1/*/hl`) cleaned.

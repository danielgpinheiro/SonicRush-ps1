# P07 — Host Twin (`PS1SIM=1`) Parity & Fixed-Point Audit Report

## Summary

P07 is **complete**. Under `-DSRUSH_PS1`, `g_obj` `.bss` was reduced from `594.3 KiB` to **`191.7 KiB`** (`≤ 208 KiB` `PoolArena` cap, `27%` headroom over the 82-task worst case across all 28 certified acts), all PS1 gameplay simulation files compile with **0 soft-float helper symbols** on MIPS R3000A (`mipsel-none-elf-gcc -DSRUSH_PS1 -Os -march=r3000 -msoft-float -G0`), the KSEG0 signed pointer comparison audit reported **0 violations**, all 15 host suites pass under `-DSRUSH_PS1 -DPS1SIM=1` with ASan + UBSan, and all **33/33** Oracle scenarios (all 28 `.rte` act replays `z11`–`z72` Sonic & Blaze, 4 attract demos, 8 boss programs, 7 Special Stages, and 2 menu/story tours) are **100% bit-exact** against the `P01` Oracle.

## Changes

- **WP1 (`g_obj` Pool Shrink)**:
  - `dreamcast/game/objects/obj_types.h`: `OBJ_MAX = 112` under `SRUSH_PS1` (measured dynamic ceiling across 28 acts = 82; `112 - 82 = 30` free slots = `26.8%` headroom). `objects/obj_manager.c` `.bss` dropped from `594.3 KiB` to `196,260 B` (`191.7 KiB`).
- **WP2 (Zero-Float Gameplay & KSEG0 Audit)**:
  - `dreamcast/game/camera/camera.c`: integer `g_cam_x_px`/`g_cam_y_px` on bare-metal `SRUSH_PS1` (`0` soft-float symbols).
  - `dreamcast/game/special/sp_camera.c` & `sp_internal.h`: Q16 fixed-point camera lerp (`SP_LERP_K` / `SP_LERP_MUL`) and 64-bit integer `NNS_G3dWorldPosToScrPos` under `SRUSH_PS1`; Dreamcast PVR `sp_camera_dcm` guarded out on bare-metal PS1.
  - `dreamcast/game/special/sp_gimmick.c`: integer Q12 replacements for hover (`0.3f`), spawn offset (`143360 * v / 65535 - 69632`), and bounce (`-0.98f` / `-0.95f`).
  - `dreamcast/game/boss/boss_camera.c`: exact 64-bit integer `isqrt64` for `VEC_Mag`.
  - `dreamcast/game/boss/boss4.c`: Q16 integer cubic ease-out (`SlamTiltUp`, `SlamRecover`).
  - `dreamcast/game/boss/boss6.c`: exact integer angle steps (`+1`, `+6`, mathematically identical to `(u16)(u32)((double)w + 1.517...)` / `+6.674...` for all `u16`).
- **Tools Added**:
  - `tools/ps1/floatcheck.py`: compiles 52 PS1 gameplay C files with `mipsel-none-elf-gcc -DSRUSH_PS1 -march=r3000 -msoft-float` and verifies `0` soft-float helpers + `PoolArena ≤ 208 KiB` + `OverlaySlot ≤ 256 KiB`.
  - `tools/ps1/mathcheck.c`: exhaustive range verification of all integer replacements against float references (`0` failures).
  - `tools/ps1/twin_run.sh`: runs `floatcheck.py`, `mathcheck.c`, all 28 `.rte` act replays (`z11`–`z72` × 2 characters), and all 5 module suites (`demo`, `boss`, `special`, `tour-flow`, `tour-story`), diffing against `build/oracle/`.
  - `tools/ps1/host_tests.sh`: added `--ps1sim` and `--ps1sim-san` modes.

## Verification & Exit Gate

| Gate Item | Result | Evidence |
|---|---|---|
| `floatcheck.py` = 0 soft-float symbols | **PASS** | 52 MIPS gameplay C files, **0** FP helper symbols |
| `mathcheck.c` fixed-point range check | **PASS** | 0 failures across full ranges |
| KSEG0 signed pointer comparison audit | **PASS** | 0 signed pointer comparisons found |
| Simulated RAM / Arena caps | **PASS** | `PoolArena` (`g_obj`) = `191.7 KiB` (≤ 208 KiB); `OverlaySlot` (`objects`) = `238.9 KiB` (≤ 256 KiB); resident sim = `94.0 KiB`; total well under `1,680 KiB` |
| 15 host suites under `-DSRUSH_PS1 -DPS1SIM=1` + ASan/UBSan | **PASS** | `tools/ps1/host_tests.sh --ps1sim-san`: **15 ok, 0 failed** |
| Full Oracle vs Twin trace parity (`twin_run.sh`) | **PASS** | **33 PASS, 0 FAIL** — all 28 `.rte` act replays (`5,994`–`22,838` rows each) + `demo`, `boss`, `special`, `tour-flow`, `tour-story` **100% bit-exact** |

# P08 — Game Core on PS1: In-Place `.PAK`, VRAM L2 Cache & Console Trace Parity Report

## Summary

P08 is **complete** and verified on **both** PCSX-Redux (`-2mb`) and retail **`SCPH-101` BIOS** (DuckStation headless):
- Real C99 Sonic Rush player physics & map collision (`dcp_math.c`, `dcp_probe.c`, `dcp_object.c`, `dcp_player.c`, `dcp_states.c`) linked directly into `SRUSH.EXE` under `-DSRUSH_PS1` (`0` soft-float helpers, `0` COP2 hazards, `ovlgraph: PASS`).
- `tools/ps1/rushconv/stage.py` decodes DS `.df` collision nibbles into signed `int8` `COLH`/`COLW` and remaps `COLH`/`COLW`/`COLA`/`COLX` into the supertile char space so `rlvl_map_t` binds **in-place** on `Z11.PAK` (`318 KiB`) and `Z12.PAK` (`388 KiB`) with zero `BLKS` duplication. All 14 Act PAKs (`z11.PAK`–`z72.PAK`) rebuilt with decoded collision tables.
- Spare-VRAM L2 cache (`ps1/platform/vcache.{hh,cpp}`) verified on `x=896..1023, y=256..511` (`64 KiB`, `16 × 4 KiB` slots, GP0 `A0h` upload + GP0 `C0h` readback self-test = **PASS**, `vcache 1`).
- **4/4 bit-exact 600-tick console vs. host parity** across Leaf Storm Act 1 & Act 2 for both Sonic and Blaze (`tools/ps1/core_ref.c` vs. retail `SCPH-101` DuckStation).
- **`make -C ps1 dist` PASS**: release disc (`2,554,272` bytes) verified with `0` test/perf/debug symbols (`ovlgraph: PASS`, `0` COP2 violations).

## Multi-Stage 600-Tick Console vs. Host Parity (`SCPH-101` Retail BIOS)

| Build Kind | Stage / Character | Host Reference CRC-32 | PS1 (`SCPH-101`) CRC-32 | Final Pos `(x, y)` | `simMax` (hblanks) | VBlanks/frame | GPU Tail | Stack Free | Result |
|---|---|---|---|:---:|---:|---:|---:|---:|---|
| `core` | `z11` / Sonic | `0xBC771526` | `0xBC771526` | `(3521, 1968)` | **42** (≤ 55) | 1 (60 fps) | 0 | 7,448 B | **EXACT PASS** |
| `coreblz` | `z11` / Blaze | `0x8DFF5CC4` | `0x8DFF5CC4` | `(3515, 1944)` | **40** (≤ 55) | 1 (60 fps) | 0 | 7,448 B | **EXACT PASS** |
| `corez12` | `z12` / Sonic | `0x2B2FAC87` | `0x2B2FAC87` | `(1078, 1202)` | **23** (≤ 55) | 1 (60 fps) | 0 | 7,448 B | **EXACT PASS** |
| `coreblz12` | `z12` / Blaze | `0xB31E75DF` | `0xB31E75DF` | `(1078, 1202)` | **23** (≤ 55) | 1 (60 fps) | 0 | 7,448 B | **EXACT PASS** |

All 4 runs reported `vcache 1`, `pass 7f fail 00`, `dir seeks 1`, `guard 0`.

## Additional Visual Audit Fixes (P05 / P06)

1. **Mixed-bone stitching limbs (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.{hh,S}`)**: 45 of Sonic's 62 body/leg/shoe limbs carry `lfl & 1` (vertices bridging multiple bones per face at `MVTX+6`). Added per-vertex bone transforms into Scratchpad + `srLimbFaces` (same `.text.srLimbDraw` section), making Sonic's and Blaze's bodies watertight (`model` `build lines 151` on `SCPH-101`).
2. **Player rig alternate mesh filtering (`ps1/render/pm1.cpp`)**: Filtered DS NSBVA default-hidden alternate facial expressions (`vis 2..4`) and alternate hand poses (`vis 6..8`, `32..34`) on 36-joint player rigs (`son` and `blz`), cutting full Blaze from `1,583` → `581` active faces (matching Sonic's `518` active faces) and eliminating overlapping heads/gloves.
3. **Separate tri/quad strips (`tools/ps1/rushconv/model.py`)**: Fixed `_prim == 0` (separate triangles) and `_prim == 1` (separate quads of any `count >= 4`) instead of falling through to triangle strips.
4. **P05 BAC VRAM overlap (`ps1/render/bac.cpp`)**: Relocated the 8 BAC sprite pages to disjoint free VRAM slots `(512,0), (576,0), (640,0), (704,0), (320,256), (384,256), (448,256), (512,256)`.

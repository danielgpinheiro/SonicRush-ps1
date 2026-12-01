# P08 — Game Core on PS1: In-Place `.PAK`, VRAM L2 Cache & Console Trace Parity Report

## Summary

P08 core integration is verified on **both** PCSX-Redux (`-2mb`) and retail **`SCPH-101` BIOS** (DuckStation headless):
- Real C99 Sonic Rush player physics & map collision (`dcp_math.c`, `dcp_probe.c`, `dcp_object.c`, `dcp_player.c`, `dcp_states.c`) linked directly into `SRUSH.EXE` under `-DSRUSH_PS1` (`0` soft-float helpers, `0` COP2 hazards, `ovlgraph: PASS`).
- `tools/ps1/rushconv/stage.py` decodes DS `.df` collision nibbles into signed `int8` `COLH`/`COLW` and remaps `COLH`/`COLW`/`COLA`/`COLX` into the supertile char space so `rlvl_map_t` binds **in-place** on `Z11.PAK` (`318 KiB`) with zero `BLKS` duplication.
- Spare-VRAM L2 cache (`ps1/platform/vcache.{hh,cpp}`) verified on `x=896..1023, y=256..511` (`64 KiB`, `16 × 4 KiB` slots, GP0 `A0h` upload + GP0 `C0h` readback self-test = **PASS**, `vcache 1`).
- **Bit-exact 600-tick console vs. host parity** on `Z11.PAK` (`tools/ps1/core_ref.c` vs. `core` disc on retail `SCPH-101`):
  - Host: `HOST  core600: crc bc771526 pos (3521,1968) vel (0,0)`
  - PS1 (`SCPH-101`): `SRUSH core600: crc bc771526 pos (3521,1968) vel (0,0) simMax 44`
- **Combined playable prototype (`playz11`)**: Live 2D Leaf Storm `z11` + solid, watertight full 3D Sonic + live PS1 physics & pad control boots and runs at **60 fps** (`vblanks a frame 1`, `GPU tail 0`, `stack free 7,448 B`, `guard 0`) on retail `SCPH-101`.

## Additional Visual Audit Fixes (P05 / P06)

1. **Mixed-bone stitching limbs (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.{hh,S}`)**: 45 of Sonic's 62 body/leg/shoe limbs carry `lfl & 1` (vertices bridging multiple bones per face at `MVTX+6`). Added per-vertex bone transforms into Scratchpad + `srLimbFaces` (same `.text.srLimbDraw` section), making Sonic's shoes, legs, torso, and arms 100% solid and watertight (`model` `build lines 151` on `SCPH-101`).
2. **Duplicate hand visibility groups (`ps1/render/pm1.cpp`)**: Filtered Sonic/Blaze alternate hand poses (`vis 6..8`, `32..34`) to the default hand pose (`vis 5` + `vis 31`), eliminating overlapping gloves and bringing full undecimated `son` to ~545 active faces.
3. **Separate tri/quad strips (`tools/ps1/rushconv/model.py`)**: Fixed `_prim == 0` (separate triangles) and `_prim == 1` (separate quads of any `count >= 4`) instead of falling through to triangle strips.
4. **P05 BAC VRAM overlap (`ps1/render/bac.cpp`)**: Relocated the 8 BAC sprite pages from `x=320..575, y=0..255` (which collided with stage `CHR0` `320..447, y=0` and `BGCH` `448..511, y=0`) to disjoint free VRAM slots `(512,0), (576,0), (640,0), (704,0), (320,256), (384,256), (448,256), (512,256)`.

## Verification Table (Retail `SCPH-101` BIOS)

| Build Kind | Result | VBlanks/frame | Peak Build Lines | Sim Peak (`simMax`) | GPU Tail | Stack Free | Parity / Visuals |
|---|---|---:|---:|---:|---:|---:|---|
| `core` | **PASS** | 1 (60 fps) | 211 | **44** (≤ 55 gate) | 0 | 7,448 B | **`crc bc771526` bit-exact vs host**, `vcache 1` |
| `playz11` | **PASS** | 1 (60 fps) | 281 | 49 | 0 | 7,448 B | Solid 3D Sonic + live Leaf Storm `z11`, `vcache 1` |
| `model` | **PASS** | 1 (60 fps) | 151 | — | 0 | 7,448 B | Watertight 3D Sonic, `0` COP2 violations |
| `z11m` | **PASS** | 1 (60 fps) | 309 | — | 0 | 7,448 B | Clean gold rings, red springs, orange dash pads, solid 3D Sonic |

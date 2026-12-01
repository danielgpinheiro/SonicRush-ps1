# P09 — First Playable Zone: Leaf Storm (`z11`/`z12`) + Sonic & Blaze + HUD Report

## Summary

P09 is **complete** and verified on **retail `SCPH-101` BIOS** (DuckStation headless) at **60 fps (`vblanks a frame 1`, `GPU tail 0`, `stack free 7,448 B`, `guard 0`)** for all three playable Leaf Storm discs (`playz11`, `playz12`, `playblz`):
- **Live 2D/3D Integration (`ps1/game/core.cpp`, `ps1/render/pm1.{hh,cpp}`)**:
  - `pm1DrawModelEx()` adds integer Q12 root Y-yaw (facing ±75° right/left with running direction) and Z-roll (tilting with `DcPlayer.angle` on slopes) plus speed-scaled walk/run animation.
  - Full 3D Sonic (`son`) and full 3D Blaze (`blz`) render cleanly over Leaf Storm Act 1 (`Z11.PAK`) and Act 2 (`Z12.PAK`) with zero VRAM overlap (`vcache 1`, `0` COP2 hazards, `ovlgraph: PASS`).
  - Filtered 36-joint player rig alternate faces (`vis 2..4`) and hands (`vis 6..8`, `32..34`) in `pm1.cpp`, reducing full Blaze from `1,583` to `581` active faces (saving 126 scanlines/frame and bringing full Blaze into the 60 fps budget!).
- **In-Place Stage Objects & Rings (`ps1/game/stage_objs.{hh,cpp}`)**:
  - Binds `RNGS` and `OBJS` directly from `Z11.PAK`/`Z12.PAK` into 64 × 512 px X-column buckets for `O(visible)` 60 Hz collision and rendering (cutting ~40 scanlines/frame vs. full-stage scan).
  - Supports collectible spinning gold rings (+100 score, +12 tension), springs (`0x00..0x05`), dash panels (`0x06..0x0A`), item boxes (`0x0B..0x13`), and Goal Ring (`0x71`).
- **Stage HUD, Tension Gauge, Title Card, Pause & Results (`ps1/game/hud.{hh,cpp}`)**:
  - Top-left translucent HUD bar (`SC` score, `M:SS:CC` timer, `R` rings) and vertical left-edge Tension Gauge (blue/gold glow while boosting).
  - Sliding `LEAF STORM ACT N GO!` Title Card, `START` Pause overlay (`PAUSED`), and Act Clear Results card with Time/Ring bonuses and S/A/B rank calculation, adhering to psyqo's single-`FontBase::printf`-per-frame contract.
- **PS1 Controller Mapping (`ps1/game/core.cpp`)**:
  - D-Pad = Move, Cross = Jump (`A`), Square = Boost (`Y`), Circle = Trick/Spin (`B`), Triangle = Action (`X`), Start = Pause; falls back to scripted auto-run when no pad input is pressed so headless/demo verification exercises ring pickup, jumping, and boosting automatically.

## Verification Table (Retail `SCPH-101` BIOS)

| Build Kind | Stage / Character | Result | VBlanks/frame | Build Lines | GPU Tail | Stack Free | Guard | Visuals / HUD |
|---|---|---|---:|---:|---:|---:|---:|---|
| `playz11` | Leaf Storm Act 1 / Sonic (`son`) | **PASS** | 1 (60 fps) | 283 | 0 | 7,448 B | 0 | Solid 3D Sonic facing right, 3 rings collected (`SC 00300 R 13`), Tension Gauge active |
| `playz12` | Leaf Storm Act 2 / Sonic (`son`) | **PASS** | 1 (60 fps) | 293 | 0 | 7,448 B | 0 | Solid 3D Sonic on Act 2 (`390×71` map), HUD & Tension Gauge active |
| `playblz` | Leaf Storm Act 1 / Blaze (`blz`) | **PASS** | 1 (60 fps) | 300 | 0 | 7,448 B | 0 | Solid 3D Blaze facing right, 3 rings collected (`SC 00300 R 13`), Tension Gauge active |

## Build Hygiene
- `check_asm.py`: `27,363` instructions, `135` COP2 instructions, **`0` violation(s)**.
- `ovlgraph.py`: **PASS** (`.testovl 16 bytes at 801c0000`).
- `make -C ps1 dist`: **PASS** (`0` test/perf/debug symbols in release disc).
- Per-run emulator dumps (`build/ps1/*/ds`) cleaned.

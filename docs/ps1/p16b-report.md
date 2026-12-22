# P16b / P16c Report — Loading Picture & Build Stamp

**Status:** DONE (2026-12-21) in the emulators; not tried on a console.
Briefs: `docs/ports/sonic-rush/execution/p16b-loading-icon.md`, `p16c-version-stamp.md` (decisions D16b-1..5, D16c-1..2).

## 1. What was added

- `tools/ps1/pack_loadicon.py`: GIF → `LOADICON.BIN` (18,496 B: 12 frames of 64×48 at 4 bpp, two palettes).
  Test: `tests/ps1/test_loadicon.py`.
- `ps1/render/loading.cpp` / `.hh`: the picture. Hooks: `sr_cdReadBlocking` (tick), `DemoScene::frame` and the end of
  `coreStart` (end), the stage / menus / cutscene starts (`loadingScene`, the short delay).
- `ps1/audio/spu.hh`: `PS1_SPU_ICON_BASE` 0x7AFC0; the zone bank slot is 264 KiB (was 272).
- `tools/ps1/gen_version.py` → `VERSION.TXT`; `readVersionTxt` in `ps1/game/core.cpp`; `stampDraw` in
  `ps1/save/card_ovl.cpp`.
- Test aid: `SR_LOADICON=0` builds a disc without the picture.

## 2. The picture

- The user's GIF was replaced during the work (19:09) by a round badge with a transparent background; the first one is
  beside it as `sonic-rush-loading-original.gif`. The packer keeps the transparency (colour 0) and still takes a
  full-rectangle GIF. The console puts the clean corner back under the badge at every step.
- Position: the 64×48 frame ends 8 pixels from the right and the bottom. About 7 vertical blanks a frame.
- It shows after 250 ms of CD waiting in a stage, menus, cutscene or boot load, and after 1 s in a running scene. With
  250 ms everywhere it blinked in conversations (portrait reads of 0.3–0.7 s). Two waits of a talk scene last just over
  a second and still show it for some frames.
- The first 9 s or so of the boot are the BIOS and the program itself: no picture there.

## 3. Checks

| Check | Result |
|---|---|
| Seen in the boot, menus, title → menu, stage, cutscene → stage and boss loads (DuckStation SCPH-101) | PASS |
| Same on PCSX-Redux (`-2mb`): boot load, title and stamp | PASS |
| No garbage after a load (every 4th frame around the end of the Leaf Storm load) | PASS |
| Load time with / without the picture (`SR_LOADICON=0`) | opening cutscene 97 / 97 vertical blanks; boot to the first title card 1412 / 1388 frames (0.4 s, mostly the one read of the picture; first GIF) |
| Acts 1 and 2 of all nine zones, both characters, full disc: `obj=1` | PASS 36/36, on the build just before the transparency change (one more GPU copy; end of `.bss` unchanged at `0x801B7144`) |
| Bosses on the full disc: Leaf Storm (Blaze), final (Sonic), extra (both) | PASS |
| `card_test.sh` | PASS 19/19 (same build as the sweep) |
| ps1sim 15/15, cutscene 2684/2684, menus 223/223, unit tests | PASS |
| COP2 hazards / soft-float helpers / `ovlgraph` | 0 / 0 / PASS |
| A real console | NOT RUN |

Cost: about 2 KiB resident, no heap, no VRAM; 18,496 B of sound memory and 10 sectors of disc.

## 4. The build stamp (P16c)

`v <commit>` (`-dirty` with uncommitted changes) in white at the bottom left of the title screen, fading with it; not on
the logo, menu, stage or cutscene screens. Seen on DuckStation and PCSX-Redux.

## 5. Open

- The GIF's author is not known: a credit is wanted if the user knows it.
- Automated checks of both go in the P20 regression suite (P20 brief, WP2).


# Sonic Rush PS1 — Regression list

Status: active
Scope: sonic-rush

Every distinct problem found while building this port, with its evidence and the check that should catch it if it
returns. Written 2026-12-23 at `c9402b7d`; the entries REG-132 to REG-139 were found by the tests themselves. IDs are never reused. The RV rows it cites are in `docs/ps1/review-2026-12.md`.

## How to read it

- **Evidence**: `RV-nn` = the revision ledger. `pNN report` = `docs/ps1/pNN-report.md`. `AG` = the Google Antigravity
  session of 2026-11-30 to 12-08 (`829acd9f`). `CC` = the Claude Code session of 2026-12-08 to 12-23 (`92aa0ccd`).
  "user" = reported by the user on that date. Dates are UTC and without the year in `AG` / `CC`.
- **Environment**: DS = DuckStation with the SCPH-101 BIOS, PX = PCSX-Redux. "code review" = found by reading the code,
  not seen on screen. The names say where a problem was reproduced or checked; which emulator the user
  played on was mostly not recorded. **Nothing here was ever seen or checked on a real console.**
- **Status**: "fixed then returned" = the same cause broke again after a fix; all of these are fixed today.
- **Check**: "has" = exists today; the rest is the proposal. L1 build and static, L2 assets and data, L3 host unit test,
  L4 emulator, L5 by hand. "Known failure" = a test that must fail until the open bug is fixed. No check counts as
  proven until the bug was put back and the check failed (phase 2).

## Counts

| Group | Entries | Fixed | Fixed then returned | Open | Unclear |
|---|---|---|---|---|---|
| Memory: heap, arenas, overlay slot | 14 | 9 | 4 | 1 | 0 |
| Video memory, texture edges, colours | 14 | 10 | 3 | 1 | 0 |
| Drawing list, GPU and its DMA | 8 | 4 | 2 | 2 | 0 |
| 2D stages, sprites, HUD and effects | 28 | 12 | 3 | 11 | 2 |
| 3D models and animation | 24 | 16 | 4 | 4 | 0 |
| CD and loading | 7 | 3 | 1 | 2 | 1 |
| Audio | 11 | 7 | 1 | 2 | 1 |
| Game flow and logic | 14 | 11 | 0 | 2 | 1 |
| Speed | 6 | 1 | 1 | 4 | 0 |
| Build, disc and test tools | 7 | 5 | 1 | 1 | 0 |
| **All** | **133** | 78 | 20 | 30 | 5 |

## Entries

### Memory: heap, arenas, overlay slot

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-001 | No music (acts, menus), only an empty track list | `bgm_init` asked for memory after something else had taken it, and the refusal was silent: the sprite packs (P11), the menus overlay (P14), the small heap of the debug build (P18) | `eb5d47b2`, `9dc2d8f4` (order in `ps1/game/core.cpp`), `4d5b4db2` (static table in `sound/bgm.c`) | RV-87; user 2026-12-22 (R1); AG 12-02, 12-07 | DS, PX; debug build in P18 | fixed then returned (3 times) | high | has `test_bgm_table.py`. Add L4: every scene kind logs `121 streams, 0 refused` and a track start |
| REG-002 | Acts load without any object (attract demo, Blaze in Altitude Limit 1, races in zone 6) | `objects_init` could not get its memory after resident code or data had grown by about 2 KiB, and said nothing | `0991361b`, `06c21e5e`, `edf8e365` (`ps1/libc.cpp` spill, `ps1/game/core.cpp`) | RV-13, RV-79; CC 12-09, 12-21, 12-22 | DS, full disc | fixed then returned (3 times) | high | L4: every act and boss, both characters, full disc: `obj=1`, no refused request, free memory above a floor |
| REG-003 | No sound effects in the menus (release) and in acts (debug) | Bank tables of 10–18 KiB did not fit the resident heap; refused silently | `87cb4e65` (`ps1/game/core.cpp` `bankRoom`) | RV-86; p13 report | DS | fixed | high | L4: sound memory in use and no `no room` line per scene; L3: refusal prints |
| REG-004 | Act select of a cleared zone, character select, navigator: pictures missing | The menu heap held a file and its copy at the same time, and fragmented | `9dc2d8f4`, `6be80ea4` (`ps1/render/mn_ps1.cpp`: streamed pixels, one page at a time) | RV-73; AG 12-07; CC 12-09, 12-10 | DS, PX | fixed then returned | high | has the menus soak (`menusoak`, drift 0). Add L4: the soak also visits a cleared zone; no `OOM` line |
| REG-005 | Staff roll of the extra ending without pictures | The 3D pack and its reserved video memory stayed resident; three credit maps left no room | `6be80ea4` (`cs3d_release`, streamed pictures) | RV-74 | DS | fixed | high | L4: extra ending to its end: no `heap full`, `VRAM full`, `missing` |
| REG-006 | Every 3D cutscene fails after 2 KiB more code | The cutscene overlay grew into the room of the boss work block | `6be80ea4` (`ps1/heapcap.ld` assert, 160 quads) | RV-75 | DS | fixed | high | has the link assert. L1: keep a margin report |
| REG-007 | Crash or freeze in the second 3D scene of a conversation | A work block allocated again per pack, then a stale pointer to one cleared overlay code | `6be80ea4` (`ps1/render/boss_ps1.cpp`) | CC 12-09 | DS | fixed | medium | L4: a cutscene with two 3D packs, then a boss |
| REG-008 | Trap in `dcp_sin` during the transform | The sine table pointer led into an arena that had been reset | `6be80ea4` (`ps1/game/core.cpp`: own copy of `TRIG.BIN`) | RV-72 | PX | fixed | high | L4: `story=6,2,0` through the transform; no crash line |
| REG-009 | Story lost after a stage: zone, act, character back to zero | The menus kept `gGameState` in their overlay and cleared it at every load | `3a7f14bd` (`ps1/game/mn_resident.c`) | RV-39 | DS | fixed | high | L1: `gGameState` and `g_save_image` lie outside every overlay in the ELF |
| REG-010 | Build stops, or data runs into the overlay slot | Resident `.bss` past `0x801C0000` | `d1736d8a`, `74eccb22`, `8746ed52` (smaller arenas and code; the assert is in `ps1/heapcap.ld`) | AG 12-07; CC 12-22, 12-23 | build | fixed then returned (caught by the link) | high | has the link assert. L1: warn under a stated margin |
| REG-011 | Resident code called into an overlay that was not loaded (boss acts) | Zone object code was called on boss acts, where a boss overlay fills the slot | `d1736d8a` (`obj_manager.c` guards) | p12 report; RV-09 | code review | fixed | medium | has `ovlgraph.py`. L1: compare its list of resident-to-overlay calls with a reviewed list |
| REG-012 | All bosses failed to start | The boss got the raw file instead of its header, and the packs lacked `COLW` | `d1736d8a` (`ps1/game/core.cpp`, stage converter) | AG 12-07 | DS | fixed | high | L2: every stage pack has the sections its loader needs; L4: boss sweep |
| REG-013 | A battle in zone 1 or 6 without room for objects or the rival's path | A race needs more memory than an act | `edf8e365` (`ps1/game/vs_ps1.cpp`) | CC 12-22; p17 report | DS | fixed | high | L4: Vs CPU start on all 14 acts, `obj=1`, no refusal |
| REG-014 | A race or act leaves only 30–185 KiB | No real reserve was ever found | — | RV-13; p17 report | DS | open | high | L4: smallest free memory per scene against a baseline |
| REG-136 | Debug build: a battle on Altitude Limit 1 has no room for the rival's path (`no room for Z61_0.RTP`); the computer drives by sight | The debug build's code leaves less memory (as REG-013) | — | the emulator test, 2026-12-23 | DS, debug disc; not seen in the release, which has no switch to start a race directly | open | medium | x |
| REG-137 | **Story mode of Sonic: the zone map freezes with a white screen after the first boss** (also after the second). Blaze is not affected | `w->face.idx = calloc(...)` in `dreamcast/game/menus/mn_navi.c` gets no memory and is not checked: the navigator's face (about 10 KB) is written to address 0, over the BIOS tables. Blaze's face file never fits, so it stops earlier (REG-054) | — | the emulator test, 2026-12-23; the same in the release disc with a saved game | DS, debug and release | open | high | x |

### Video memory, texture edges, colours

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-015 | Stripes or wrong pictures: sprites over the frame buffer, colours under the block cache, sprites over the stage page | Rectangles in video memory overlapped; the map lives in hand-written numbers in several files | `d581ecb7`, `03b5ba1e`, `6423e014` (`ps1/render/stage.cpp`, `bac.cpp`) | p05, p08, p09 reports; AG 12-01 | PX, DS | fixed then returned (3 times) | high | L2: one table of every rectangle per scene; none overlap, none leave 1024×512 or enter the frame buffers |
| REG-016 | Corrupt ring sparkles; wrong edge texels on flipped tiles and sprites | A texture coordinate of 256 wraps to 0 in 8 bits; mirrored pieces read one texel into the neighbour | `1baa6aec`, `13981712`, `13eea128` (`ps1/render/ps1_spr.cpp`, `ps1/render/stage.cpp`, packers) | p05 report; user 2026-12-02; RV-27 | PX, DS | fixed then returned (3 times) | high | L2: every packed rectangle ends at 254 / 255; L3: `uvAxis()` over all sizes and flips |
| REG-017 | Red and blue exchanged: rings, springs, shoes, the memory card icon | A converter took ARGB1555 or the PNG channel order as the PS1's | `29910c42`, `03b5ba1e` (`rushconv/model.py`, `bac.py`), `06c21e5e` (`pack_menus.py`) | p06, p08, p16 reports | PX, DS | fixed then returned | high | L2: synthetic red, green and blue through each converter |
| REG-018 | About 30 % of model pixels missing | Colour 0 was not kept for transparent | `29910c42` (`rushconv/model.py`) | p06 report | PX, DS | fixed | high | L3: opaque texels never map to colour 0 |
| REG-019 | Checkerboard holes in Leaf Storm's grass | Tile bitmaps lay in the Scratchpad, which the 3D code overwrites | `6423e014` (`ps1/render/stage.cpp`) | p09 report | DS | fixed | high | L1: only listed symbols use `0x1F800000` |
| REG-020 | Diagonal stripes in the stage | 8×8 tiles were copied without de-tiling them for a 256-wide page | `1baa6aec` (`rushconv/stage.py`) | p05 report | PX | fixed | high | L3: synthetic tiles through `supertiles()` |
| REG-021 | Grey blocks instead of tiles | The texture page of a polygon belongs on its second UV word | `1baa6aec` (`ps1/render/stage.cpp`) | p05 report | PX | fixed | high | L3: decode an emitted packet |
| REG-022 | Flipped tiles lost half their shape | A 14-word piece was advanced by 7 | `8c3b15b4` (`ps1/render/stage.cpp`) | p05 report; commit | PX, DS | fixed | high | L4: draw-list validator (debug build) over one act per zone |
| REG-023 | Menu pictures blank or scrambled | Atlas files were still in the Dreamcast's twiddled order | `9dc2d8f4` (`pack_menus.py`) | AG 12-07 | DS, PX | fixed | medium | L3: `untwiddle_pt4_to_linear` on a known pattern |
| REG-024 | Black stage and background palettes on zones 2–7 | Palettes were attached before the init that clears them | `eb5d47b2` (`ps1/render/stage.cpp`) | AG 12-02 | DS | fixed | high | L4: palette rows are not all zero after a zone load |
| REG-025 | Boss 7: wrong palettes after a model change; palettes leak | The palette was not allocated again for a model that needs more; effect models never gave theirs back | `d1736d8a`, `6f17a585` (`ps1/render/boss_ps1.cpp`) | AG 12-07 | DS | fixed | medium | L4: palette slots in use after a long boss fight return to the start value |
| REG-026 | Boost, spin and flame sprites opaque or invisible | The transparency bit was missing in their colours | `13981712` (packers) | AG 12-02 | DS | fixed | high | L2: semi-transparent palettes carry `0x8000` |
| REG-027 | Menu text cannot be read: "Difficulty", the return button | Dreamcast layouts scaled down drop every fourth row and column | `4d5b4db2` (`mn_internal.h`, `MN_PS1_PANEL`) | RV-91; user 2026-12-22 (R4) | DS, PX | fixed | high | L3: the redone screens use scale 1.0 |
| REG-028 | Battle Play's character select and the time-select box still small | Same cause, layouts not redone | — | RV-91; p18 report | DS | open | high | L3: known failure on the scale of these two screens |

### Drawing list, GPU and its DMA

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-029 | Missing ground, black second view, lost backgrounds, invisible dialogue | The drawing list was full and the rest was dropped without a word | `d1736d8a`, `bff0f87a`, `edf8e365`, `326c61c4` (larger lists, drawing order; `ps1/gpu_chain.cpp` and its callers) | RV-84; AG 12-07; CC 12-09, 12-22 | DS | fixed then returned (4 times) | high | L4: overflow counter is 0 in every scene |
| REG-030 | The final boss drops pieces (153 with Blaze, 2 with Sonic in 600 ticks); Water Palace's boss with Blaze too (1,088 in 6,000 frames) | The 7,424-word list is too small for these scenes | — | RV-80; the emulator test, 2026-12-23 | DS | open | high | L4: known failure, overflow counter on the final boss |
| REG-135 | Water Palace's boss with Blaze: the upper part of the sky is black for moments (about a third of the pictures) | The same full list as REG-030: the sky's faces are dropped | — | the emulator test, 2026-12-23 | DS | open | high | x |
| REG-031 | Freeze in the transform or just after a boss loads | The list arena was switched in the middle of a frame; the GPU was still reading the old one | `6be80ea4` (`chainBegin()` after every switch) | RV-70 | DS only, PX hides it | fixed | high | L4 on DS only: `story=6,2,0`, no `GPU stall`, reaches the boss |
| REG-032 | Menus: blank pictures and half speed; possible freezes | psyqo's upload shares the GPU port with the port's own DMA | `9dc2d8f4` (direct upload), `6be80ea4` (`sr::gpuUploadVram`) | AG 12-07; RV-71 | DS, PX | fixed then returned | high | L1: no direct `uploadToVRAM` outside the listed boot files |
| REG-033 | Test hung while loading video memory | GPUSTAT bit 26 is no wait inside an upload | `58099a67` | p04 report | DS only | fixed | high | L1: no wait on bit 26 in upload loops |
| REG-034 | Sprites drawn with the wrong page | The ordering table is last in, first out; the page word was its own piece | `d581ecb7` (`bac.cpp`) | p05 report | PX | fixed | high | L4: draw-list validator |
| REG-035 | Monitors without their icon | Two sprite orders shared one ordering-table bucket | `13981712` (`ps1/render/ps1_spr.cpp`) | user 2026-12-02; AG | DS | fixed | high | L3: the 64 sprite orders give 64 buckets per priority |
| REG-036 | Holes when two dense layers need more than 32 blocks | The block cache is too small and each miss stalls | — | RV-29 | code review | open | medium | L4: miss and refusal counters over the act routes |

### 2D stages, sprites, HUD and effects

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-037 | A green band at the top of act 1 | The view is 240 lines, the DS's 192; the extra rows wrapped to the bottom of the backdrop | `4d5b4db2` (`ps1/render/stage.cpp` `drawBg`) | RV-89; user 2026-12-22 (R5) | DS, PX | fixed | high | L3: backdrop row for every screen line and camera height, zones 1–7 |
| REG-038 | A seam at x = 256 in the backdrops of zones 2 and 7, a weak one in zone 5 | The backdrop is 256 wide, the screen 320 | — | RV-81 | DS | open | high | L3: known failure on the same row / column function |
| REG-039 | HUD cut off or too close to the top and bottom | Margins of 0, then 12 lines | `216fc378` (`bossex_ps1.cpp`), `8746ed52` (`ps1/game/core.cpp`: 20 lines) | user 2026-12-07 and 2026-12-22 (R11); RV-97 | DS, PX | fixed then returned | high | has `test_hud_margin` |
| REG-040 | Camera shakes up and down in the act intro | The 4-byte size header of a map section was read as data (`LAYA` / `LAYB` first, `SPLT` later); camera and title card also ran in the wrong order | `03b5ba1e`, `0ea9291c` (`ps1/game/core.cpp`) | user 2026-12-02; AG 12-01, 12-02 | DS | fixed then returned | high | L2: every reader of a section with a header starts at +4; L4: camera height constant in the intro |
| REG-041 | Falls through the floor of Leaf Storm | Collision tables not remapped to the converted tiles, and the header above | `03b5ba1e` (`rushconv/stage.py`, `ps1/game/core.cpp`) | AG 12-01 | DS | fixed | high | has `test_probe.py` |
| REG-042 | Missing objects past x = 32,767 (Altitude Limit 2) | 16-bit world coordinates | `eb5d47b2` (`ps1/render/stage.cpp`); routes `abcc18e4` | p11 report; CC 12-21 | DS | fixed | medium | L3: screen position around 32,767; L4: route `z62` |
| REG-043 | Boost aura not drawn | The packer listed the wrong slots | `13981712` (packers) | user 2026-12-02 | DS | fixed | high | L2: player-effect slots present in all zone packs |
| REG-044 | Shields not drawn | They are 3D models and no code drew them | `35177e55` (`ps1/render/pm1.cpp`, `pack_player.py`) | user 2026-12-02 | DS | fixed | high | L4: with a shield item, model draws are above 0 |
| REG-045 | Boost trail flat, then too short | Its fading was ignored; later its faint end was light added to a bright sky | `884ded0a`, `8746ed52` (`ps1/render/ps1_spr.cpp`) | RV-25, RV-96; user 2026-12-22 (R10) | DS | fixed then returned | high | L3: blend mode chosen for each fade level; L5: look over a bright sky |
| REG-046 | Invincibility and infinite boost show nothing | The colour change had no caller on the PS1; the sparkles were missing too | `8746ed52` (`ps1/render/pm1.cpp`, `obj_peffect.c`) | RV-94; user 2026-12-22 (R8, R13) | DS | fixed | high | has checks in `test_objects.c`, `test_model.c`. Add L4: player palette changes after `item=5` and `item=10` |
| REG-047 | White flash darkens the picture, fades stop at half | One blend mode for everything | `d922ebec` (`ps1/render/ps1_spr.cpp`) | RV-23, RV-24 | DS | fixed | high | L3: brightness −16 to 16 gives the expected mode and colour |
| REG-048 | Underwater tint wrong; water surface transparent and moving with the world | Tint by position on every sprite; surface drawn as a normal sprite | `276d7750` (`ps1/render/ps1_spr.cpp`) | RV-22, RV-26 | DS | fixed | high | L3: split at the water line; L4: a picture region of `z21` |
| REG-049 | Rotated sprites skewed | Corners rounded one by one | `13eea128` (`ps1/render/ps1_spr.cpp`) | RV-28 | code review | fixed | high | L3: D = B + C − A for all angles |
| REG-050 | Title card and results without background | The code was a stub | `5f0e3c33` (`pack_uibg.py`, `ps1/render/ps1_spr.cpp`) | RV-20, RV-21 | DS | fixed | high | L1: no stub of a listed draw function; L4: picture region |
| REG-051 | No 3D character on title card and results | Never called | `338a9e41` (`ps1/render/pm1.cpp`) | RV-34, RV-35 | DS | fixed | high | L4: model draws above 0 in both scenes |
| REG-052 | Boss health bar without its grey box | The picture was not in the pack | `19c5e9c3` (`pack_zone_spr.py`) | user 2026-12-07 | DS | fixed | high | L2: `navi_t_eng`, `navi_c_eng` in the boss pack |
| REG-053 | Black lines where wave strips are taller than 8 rows | `isWaveBand` assumes 8 rows | — | RV-30; the test shows it with shorter waves too, in the last 24 lines of the screen | code review | open | medium | L3: known failure, strips cover every row |
| REG-054 | Navigator face never drawn | `UI_TEX_FACE` is skipped | — | RV-31 | code review | open | high | L4: known failure |
| REG-055 | Title card, navigator and demo label only in English | Only English art is packed | — | RV-38 | code review | open | high | L2: known failure, six languages in the packs |
| REG-056 | Second, darker player image missing in fast moves | `dcp_model_afterimage` has no caller | — | RV-83 | code review | open | high | L4: known failure |
| REG-057 | Leaf Storm: rope animation wrong | unknown | — | user 2026-12-06; P19 brief WP7 | not recorded | open | medium | L5 now: act 1 beside the Dreamcast. A test after the cause is known |
| REG-058 | Mirage Road: heat haze background wrong | unknown | — | user 2026-12-06; P19 brief WP7 | not recorded | open | medium | L5, `z31` |
| REG-059 | Night Carnival: post lights wrong | unknown | — | user 2026-12-06; P19 brief WP7 | not recorded | open | medium | L5, `z41` |
| REG-060 | Night Carnival: hook rotates wrongly | unknown | — | user 2026-12-06; P19 brief WP7 | not recorded | open | medium | L5, `z41` |
| REG-061 | Huge Crisis: crane drawn wrongly | unknown | — | user 2026-12-06; P19 brief WP7 | not recorded | open | medium | L5, `z51` |
| REG-062 | Water Palace: underwater lines and background wrong | unknown; parts of the water were fixed later in `276d7750` | — | user 2026-12-06; P19 brief WP7 | not recorded | unclear | medium | L5, `z21` |
| REG-063 | Altitude Limit: white border on parachute and platform | unknown; mirrored edges were fixed later in `13eea128` | — | user 2026-12-06; P19 brief WP7 | not recorded | unclear | medium | L5, `z61`; L2: border texels once the cause is known |
| REG-133 | Some mirrored backdrop tiles drawn stretched: Water Palace (28 cells, under water), Mirage Road (28), Dead Line (1) | A tile in the last column or row of its page, mirrored on the other axis only: its far edge is 256 and wraps to 0 (the cause of REG-016, still in `emitBgTileStrip`) | — | found while writing the tests, 2026-12-23; cells counted in the stage packs | host GPU; not looked at on screen | open | medium | L3: known failure, every pixel of a mirrored tile |

### 3D models and animation

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-064 | T-pose, frozen walk and run, stiff Sonic in Special Stages | The animation packer and its two readers disagreed about the format: an invented header, steps other than 2, the compact form | `216fc378`, `d83729fa`, `4d5b4db2` (`ps1/render/boss_ps1.cpp`, `ps1/render/pm1.cpp`) | user 2026-12-07 (three reports), 2026-12-22 (R2); RV-88 | DS; PX with Debug stops on it | fixed then returned (3 times) | high | has `test_dani_compact.py`. Extend L3: every form and step 1–5 through both readers |
| REG-065 | Running animation broken | Matrix channels were read as quaternions; the speed override stuck | `13981712` (`pack_player.py`, `ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: a matrix channel gives its joint back |
| REG-066 | Sonic lies down while braking fast | The last frame of even-length animations blended past the end | `35177e55` (`ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: last frame of even and odd lengths |
| REG-067 | Egg Eagle flies too close; other boss parts out of place | Positions over 16 were cut by the number format | `19c5e9c3` (`pack_player.py` shift per channel, both readers) | user 2026-12-07; AG 12-07 | DS | fixed | high | L3: values of 20, 100 and 300 survive packing |
| REG-068 | Boss 7: Blaze in T-pose | 57 of 81, then 20 animations missing from her pack; then the pack itself missing on the full disc | `6f17a585`, `d83729fa`, `06c21e5e` (`pack_boss.py`, `mkdisc.sh`) | user 2026-12-07; RV-78 | DS | fixed then returned (3 times) | high | L2: every animation the code asks for is in the pack of that scene, from the full disc |
| REG-069 | Missing animation data shows a T-pose without a message | No check at run time | — | RV-42 | code review | open | medium | L2 as above; L4: counter of missing animations |
| REG-070 | Missing or twisted polygons on Sonic | Quads swapped twice; triangle and quad lists read as strips | `03b5ba1e`, `6423e014` (`rushconv/model.py`, `ps1/render/limb_hot.S`) | user 2026-12-02 (two reports); AG | DS | fixed then returned | high | L3: synthetic model of each primitive type |
| REG-071 | Holes in the top of Sonic's head | Quads culled by their first triangle only | `13981712` (`ps1/render/limb_hot.S`, `ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: folded quad; L4: assembly and C paths equal |
| REG-072 | Torn shoes, ankles and wrists | Faces that join two bones used one bone | `03b5ba1e` (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.S`) | user 2026-12-01; AG | DS | fixed | high | L3: mixed-bone limb |
| REG-073 | Several hands and faces drawn at once | Parts hidden by default were drawn | `29910c42`, `03b5ba1e` (`ps1/render/pm1.cpp`) | p06, p08 reports | DS | fixed | high | L3: visible parts of the first pose |
| REG-074 | Limbs away from their joints, wrong depth, wrong way up | Number formats and axes of the DS not converted; wrong offsets and Z registers in the assembly | `29910c42` (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.S`) | p06 report | PX, DS | fixed | high | L4: `LIMB_ASM=0` and `=1` give the same picture and list |
| REG-075 | Jitter on Sonic and bosses | A fixed scale left 2–5 bits of rotation | `6f17a585` (`ps1/render/pm1.cpp`, `ps1/render/boss_ps1.cpp`, `ps1/render/limb_hot.S`) | user 2026-12-07; AG | DS | fixed | medium | L3: rotation error bound per model scale |
| REG-076 | Transparent floor on Egg Fortress and Egg Eagle | The size check for polygons, added for another fix, rejected good ones | `19c5e9c3` (`ps1/render/limb_hot.S`, `pack_boss.py`) | user 2026-12-07; came in with `6f17a585` | DS | fixed | high | L3: check accepts every polygon the GPU can draw; L4: floor region |
| REG-077 | Texture strips wrong on all bosses | Repeated textures wrapped per corner instead of per face | `6f17a585` (`pack_boss.py`) | user 2026-12-07; AG | DS | fixed | high | L3: a face from u = 0 to the full width |
| REG-078 | Egg Libra: crane and models broken | A joint table shared by all models was read after another model had overwritten it | `19c5e9c3` (`ps1/render/boss_ps1.cpp`) | user 2026-12-07 | DS | fixed | high | L3: ask joints of A after posing B |
| REG-079 | Scarab, Turtle, Libra: Sonic runs the wrong way | A quarter turn applied twice in round arenas | `19c5e9c3` (`ps1/render/pm1.cpp`) | user 2026-12-07 | DS | fixed | high | L3: facing matrix for round and straight arenas |
| REG-080 | No blinking on bosses and their weak parts; Egg Turtle without blue | The colour changes were not connected | `19c5e9c3` (`ps1/render/boss_ps1.cpp`, `dreamcast/game/boss/`) | user 2026-12-07 | DS | fixed | high | L1: the hooks are linked; L4: palette changes on a hit |
| REG-081 | Boss skies cut or black; near faces vanish | Sky scale over the number range; large faces past the GPU's limits | `d1736d8a`, `6f17a585`, `d83729fa`, `bff0f87a` (`ps1/render/boss_ps1.cpp`, `pack_boss.py`) | AG 12-07; CC 12-09 | DS | fixed then returned | medium | L4: no backdrop colour in the sky region per boss |
| REG-082 | Whole faces dropped close to the camera | No near-plane cut outside the sky path | — | RV-43 | code review | open | medium | L3: known failure on a face that crosses the plane |
| REG-083 | Hands and feet through the body before a boss | Depth steps made for arenas in a shallow scene | `8746ed52` (`ps1/render/boss_ps1.cpp`, `cs3d_ps1.cpp`) | RV-93; user 2026-12-22 (R7) | DS | fixed | high | L3: number of depth steps across the scene; L5: look once |
| REG-084 | Animations jump; player depth jumps | No blending; the pose cache also meant "boss" | `0991361b`, `338a9e41` (`ps1/render/pm1.cpp`) | RV-40, RV-41 | code review, DS | fixed | high | has `test_model.c` for the logic. L3: depth equal with and without cache |
| REG-085 | A half-blended pose for two pictures after a change | State kept for one draw too long | `edf8e365` (`ps1/render/pm1.cpp`) | p17 report | DS | fixed | medium | L3: pose after the end of a blend |
| REG-086 | Player and effects without light or water tint | Never written; boss tint is a constant | — | RV-44 | code review | open | medium | L4: known failure |
| REG-087 | Limb and pose limits unchecked: over 64 points, full arena, stale cache, visibility guess, one animation slot | Checks missing in packers and renderer | — | RV-45 to RV-49 | code review, never seen | open | medium | L2: packers fail over 64 points; L4: dropped-limb counter |

### CD and loading

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-088 | A lost CD answer stops the console for good | No time limit, retry or recovery | `fd32c44b` (`ps1/platform/cdread.cpp`) | RV-08 | forced fault on DS | fixed | high | L4: `cddrop=5`: one retry, no give-up, boot completes |
| REG-089 | Boot can hang on audio start or a sound transfer | Waits without a limit | `318c8889` (`ps1/audio/xa_music.cpp`, `spu.cpp`) | RV-66 | code review | fixed | medium | L1: no unbounded wait loop in the listed files |
| REG-090 | Long loads and silence around dialogues | Each 16 KiB was a new CD command; each page read its own files | `8746ed52` (`sr_cdStream`, `pack_vfs.py`) | RV-95; user 2026-12-22 (R9) | DS | fixed | high | has `test_user_reports2.py`. Add L4: 0 reads between pages; vblanks per load against 215 / 385 |
| REG-091 | About 8 s before the logo; 5–9 s between title, menu and act | Many small blocking reads | — | RV-12, RV-36 | DS | open | high | L4: load times against a baseline, so they cannot grow |
| REG-092 | A big second read never finished | unknown; seen after a large upload | avoided in `d581ecb7` with a single file | p05 report | PX only | unclear | low | L4 on PX: boot to an act on the full disc |
| REG-093 | The game missed files past the table's limit; the console BIOS may not find the boot file | File table capped at 96, later 192; root directory over one sector | `9dc2d8f4`, `bff0f87a` (`cdread.cpp`, `mkdisc.sh`) | p14 report; CC 12-09 | DS | fixed then returned | high | L1: file count below the cap; root directory in one sector |
| REG-094 | A file that cannot be read gives no message. No act pack: back to the act select. No zone sprites: the act runs without objects and HUD. No menus overlay: a wrong scene starts | No error screen; most callers go on | — | RV-11; seen in the emulator with each file removed, 2026-12-23 | DS | open | high | L4: known failure with a missing file |

### Audio

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-095 | Results music cut after about 3 of 6.9 s | The music clock stood still in loads and ran 0.7 % fast | `c9402b7d` (`ps1/audio/xa_music.cpp`) | RV-99; user 2026-12-23 (R14) | DS | fixed | high | has `test_music_clock`. Add L4: sound capture, music lasts 6.9 s |
| REG-096 | Loops may jump early | The count starts when the read is accepted, before the seek ends; only one-shot tracks got a margin | partly `c9402b7d` | RV-60 | code review | unclear | medium | L4: sound capture across a loop point |
| REG-097 | Music stops for good after a file is read | The read stopped the stream and nothing resumed it | `2ddd7479` (`ps1/audio/xa_music.cpp`) | RV-61 | DS | fixed | high | L4: `audt`: pauses = resumes |
| REG-098 | No music in the main menu | The menus paused the music by hand as well | `8746ed52` (`mn_ps1.cpp`) | RV-92; user 2026-12-22 (R6) | DS | fixed | high | has `test_menu_music_is_not_paused_by_hand`. Add L4: 60 s of menu without a silent half second |
| REG-099 | Water Palace or Dead Line can start with the wrong music layer | A delayed start kept the old channel | `2ddd7479` (`ps1/audio/xa_music.cpp`, `audio_ps1.cpp`) | RV-62 | code review | fixed | medium | L4: layer after a delayed start |
| REG-100 | Boss music missing or wrong | File numbers start at 1, the disc script counted from 0 | `d1736d8a` (`mkdisc.sh`) | p12 report | DS | fixed | high | L2: every record of the music table names a file on the disc |
| REG-101 | Boost, enemy and Blaze's jump sounds missing | Signed noise samples read as unsigned; then still 8 dB too quiet | `d1d40533` (`srb.py`), `41ca0605` (`snd_drv.c`) | user 2026-12-02 (two reports) | DS | fixed then returned | high | L3: noise sample level after conversion; has `check_sfx_mix.py` as a capture check |
| REG-102 | No voice on results, title card, navigator | The voice hook was never set | `8746ed52` (`ps1/game/core.cpp`) | RV-98; user 2026-12-22 (R12) | DS | fixed | high | has `test_results_voice`. Add L1: every hook of `g_ui_hooks` and `g_menu_hooks` is set or listed |
| REG-103 | Two banks could overlap in Battle Play | A second bank had a fixed address | `326c61c4` | RV-64 | code review | fixed | high | L2: sound memory map without overlap, every bank under its cap |
| REG-104 | Effects late or lost in 30 fps scenes | The sequencer moves a fixed step per update | — | RV-63 | code review | open | medium | L4: starts and stops against the host for a boss |
| REG-105 | Low notes up to 17 cents off; restart of a jingle can be lost; a missing bank is silent | Loop size; stop and start in one sample; result ignored | — | RV-65, RV-67, RV-68 | code review | open | medium | L3: note pitch; L4: `no bank` line |
| REG-139 | **Blaze's music in the acts with two layers: upside down in Dead Line a boss's music plays; in Water Palace nothing changes under water, and out of the water another track can start** | Blaze's music starts on layer 1, whose track is already on channel 1. `audio_music_play_layers` takes that as the base channel, so layer 1 becomes channel 2, which holds other music (`z3es__SEQ_boss`) | — | the emulator test, 2026-12-23 (channel 2 for 1,000 frames in `z72`); the channels in `MUSIC.TBL`. Not listened to | DS | open | high | x |

### Game flow and logic

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-106 | Real pad ignored; a script plays | Bench input left in normal builds | `884ded0a` (`ps1/game/core.cpp`) | RV-03 | DS | fixed | high | L1: script symbols absent from the release ELF; L4: no input, no movement |
| REG-107 | Boss acts: player does not move until a button is pressed | A bench leftover muted the keys | `dd23586c` (`ps1/game/core.cpp`) | RV-50 | DS | fixed | high | L4: held direction from the start of a boss moves the player |
| REG-108 | Boss demo differs from the DS recording | Not proven either way | — | RV-50 | DS | unclear | medium | L4: the demo against the host replay |
| REG-109 | Attract demos were a fake script | DS recordings not used | `3a7f14bd` (`ps1/game/core.cpp`, `demo.c`) | RV-04 | DS | fixed | high | has the `demo` host suite. L4: demo order |
| REG-110 | Final Zone loads Leaf Storm | No mapping for its acts; a missing file fell back silently | `5f0e3c33` (`ps1/game/core.cpp`, `mkdisc.sh`) | RV-05 | code review, DS | fixed | high | L4: each request loads its own pack |
| REG-111 | The final boss never loads on the full disc | Its player pack was made only for the one-boss disc | `06c21e5e` (`mkdisc.sh`) | RV-78 | DS, full disc | fixed | high | L1: every file name in the code exists on the full disc; L4: boss sweep |
| REG-112 | Story stops after act 1 | The menu threw away the next-stage request | `bacc1438` (`mn_ps1.cpp`) | RV-51 | DS | fixed | high | L4: act 1, act 2, boss, map in order |
| REG-113 | Cutscenes and endings skipped | Menu requests not served | `6be80ea4` (`ps1/game/core.cpp`) | RV-06 | code review, DS | fixed | high | L4: expected list of events for one zone; L1: no unhandled request line |
| REG-114 | Boss 7 and final boss without their talks | The talk hooks are never set | — | P19 brief; p15 report | code review | open | high | L1: known failure, hooks set |
| REG-115 | Extra boss: pause freezes the game | The pause menu was never started there | `19c5e9c3` (`ps1/game/core.cpp`) | user 2026-12-07 | DS | fixed | high | L4: Start, Start: the fight goes on |
| REG-116 | Dead Line battles: players face left | Player created before the split line was known | `edf8e365` (`ps1/game/core.cpp`) | RV-82 | DS against host | fixed | high | has `vs_parity.py` |
| REG-117 | Different results on Mac and MIPS: shifts, float rounding, an out-of-range read | Undefined shifts; truncated floats; a DS table read past its end | `f7e4bce3`, `2ff3494c` | p01 report; CC 12-22 | host | fixed | high | has `host_tests.sh --san`, `mathcheck.c`, `twin_run.sh` |
| REG-118 | Horizontal lines in the slides before the title | A picture cut on both sides was scaled the second time | `4d5b4db2` (`mn_titledemo.c`, `ovl2d.hh`) | RV-90; user 2026-12-22 (R3) | DS, PX | fixed | high | has `test_menu_quads.py` |
| REG-132 | Boss 7 without its one-shot effects (boost, fire, smoke); Water Palace's boss without its water spray | The hooks `fx3d` and `water_fx` are set by the Dreamcast's `main.c` and never by the PS1 layer | — | found while writing the tests, 2026-12-23 | code review | open | high | L1: known failure, hooks set |
| REG-138 | **Pause, Restart: the act runs again but the screen stays black** | The Dreamcast's `main.c` loads the stage again; the PS1's `core.cpp` only calls `ui_stage_restart()`, so the black cover of the pause menu is drawn for ever | — | the emulator test, 2026-12-23, zones 1 and 3 | DS, debug and release | open | high | x |
| REG-134 | Debug and test discs: the attract demos never start (`demotab.bin missing`) | The 2,048 bytes for the table do not fit the debug build's resident heap (1,524 B left). The release plays them | — | the emulator test, 2026-12-23 | DS, debug disc | open | high | x |

### Speed

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-119 | Leaf Storm at 48–58 fps in the debug build | Not known; the release build was never measured | — | RV-77 | DS | open | high | L4: vblanks per frame on a fixed route against a baseline |
| REG-120 | Water Palace act 1 at 46–54 fps | Not known | — | RV-37 | DS | open | high | as above, `z21` |
| REG-121 | Bosses at 25–38 fps, final boss 20–24 | Geometry and two game steps per picture | — | RV-80; P19 brief | DS | open | high | as above, nine bosses |
| REG-122 | Battle Play falls to 13–15 pictures a second for moments | Two simulations and two views | — | RV-85 | DS | open | high | as above, `z61`, `z22`, `z71`; worst second |
| REG-123 | An empty second controller port costs 105 µs every frame | Polled every frame | `b55db110` (`ps1/main.cpp`) | RV-10 | code review | fixed | high | L3: polls in 32 frames |
| REG-124 | Floating point in console code | Hidden float maths in boss, UI and cutscene code | `d1736d8a`, `9dc2d8f4`, `2860f86d` | p07, p12, p15 reports | build | fixed then returned (caught by the check) | high | has `floatcheck.py`; add the COP1 count to the same gate |

### Build, disc and test tools

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-125 | "Release" builds and checks passed without the game in them | `make dist` built the P03 skeleton | `5f0e3c33` (`ps1/Makefile`, `mkdisc.sh`) | RV-02 | build | fixed | high | L1: the release ELF holds game symbols, no test symbols, and the full file list |
| REG-126 | Test bench on screen for 10 s at start | Drawn while the first scene loaded | `884ded0a` (`demo.cpp`) | RV-01 | DS | fixed | high | L1: bench symbols absent from the release |
| REG-127 | A check passes on old results | A refused or skipped run left the previous log or disc in place | no commit: the scripts were temporary; rules written in the P20 brief | CC 12-10, 12-22 | test tools | fixed then returned | high | L1: a test of the runner: no emulator gives SKIPPED, old logs are deleted |
| REG-128 | PCSX-Redux crashed again and again | A malformed capture list and a script that retried for ever | `4d5b4db2` (`headless.sh` checks the list) | user 2026-12-22; CC | PX | fixed | high | L1: malformed list gives an error before launch |
| REG-129 | Assembly path not compared with the C path | The disc script dropped the `LIMB_ASM` switch | `29910c42` (`mkdisc.sh`) | p06 report | build | fixed | high | L1: both switches give different ELFs |
| REG-130 | Video-memory test found nothing to compare | A 14-byte record read as 16 | `58099a67` | p04 report | PX, DS | fixed | high | L3: record sizes equal in Python and C |
| REG-131 | Two builds of one source give different discs | Uninitialised sector tails; a clock in the manifest; the folder date still differs | `d25cd95d`, `a6ae441d`; the folder date is open | commits; CC 12-22 | build | open | high | L1: two clean builds equal; known failure on the folder date |

## Not in the list

- RV-32 and RV-33 were not bugs. RV-14 and RV-15 are gaps in testing and approval. RV-07 (saves) and RV-76 (crash
  report) were missing features, since added.
- Compile and link errors fixed within the same edit, and mistakes in throw-away scripts, are left out.

## Evidence that could not be used

- The first agent's session (2026-11-30 to 12-01, P00–P06) was compacted: most of its dropped text is only in its raw log.
  It was searched by keyword; P00–P06 rely on the phase reports and commits.
- GitHub issues are disabled for this repository.
- Captures and emulator logs were deleted after each phase, as the workspace rules ask.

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
- **Check**: the test and its level. L1 build and static, L2 assets and data, L3 host unit test, L4 emulator, L5 by hand.
  "proven" = the bug was put back in a copy (`tools/ps1/prove.py`, `tests/ps1/rebreak.py`) and the test failed with this
  entry's ID; without the bug it passes. "known failure" = the bug is open and its test fails as expected; when it passes,
  the run says so and the entry must be updated. L1–L3 run with `make -C ps1 test`, L4 is added by `make -C ps1 test-full`.

## Counts

| Group | Entries | Fixed | Fixed then returned | Open | Unclear |
|---|---|---|---|---|---|
| Memory: heap, arenas, overlay slot | 16 | 11 | 4 | 1 | 0 |
| Video memory, texture edges, colours | 14 | 10 | 3 | 1 | 0 |
| Drawing list, GPU and its DMA | 9 | 7 | 2 | 0 | 0 |
| 2D stages, sprites, HUD and effects | 29 | 24 | 3 | 2 | 0 |
| 3D models and animation | 29 | 23 | 4 | 2 | 0 |
| CD and loading | 7 | 3 | 1 | 2 | 1 |
| Audio | 13 | 12 | 1 | 0 | 0 |
| Game flow and logic | 16 | 14 | 0 | 1 | 1 |
| Speed | 6 | 1 | 1 | 4 | 0 |
| Build, disc and test tools | 7 | 6 | 1 | 0 | 0 |
| **All** | **146** | 111 | 20 | 13 | 2 |

How they are covered: 113 by a proven test, 4 by an unproven one, 14 open bugs by a known-failure test,
9 only by hand (`docs/ps1/regression-manual.md`), 3 not at all (the reason is in the entry).

## Entries

### Memory: heap, arenas, overlay slot

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-001 | No music (acts, menus), only an empty track list | `bgm_init` asked for memory after something else had taken it, and the refusal was silent: the sprite packs (P11), the menus overlay (P14), the small heap of the debug build (P18) | `eb5d47b2`, `9dc2d8f4` (order in `ps1/game/core.cpp`), `4d5b4db2` (static table in `sound/bgm.c`) | RV-87; user 2026-12-22 (R1); AG 12-02, 12-07 | DS, PX; debug build in P18 | fixed then returned (3 times) | high | L2, L4: `test_REG_001_music_plays`, `test_fits_and_has_every_column`, `test_hashes_differ` and 1 more; proven |
| REG-002 | Acts load without any object (attract demo, Blaze in Altitude Limit 1, races in zone 6) | `objects_init` could not get its memory after resident code or data had grown by about 2 KiB, and said nothing | `0991361b`, `06c21e5e`, `edf8e365` (`ps1/libc.cpp` spill, `ps1/game/core.cpp`) | RV-13, RV-79; CC 12-09, 12-21, 12-22 | DS, full disc | fixed then returned (3 times) | high | L4: `test_REG_002_everything_loads`; proven |
| REG-003 | No sound effects in the menus (release) and in acts (debug) | Bank tables of 10–18 KiB did not fit the resident heap; refused silently | `87cb4e65` (`ps1/game/core.cpp` `bankRoom`) | RV-86; p13 report | DS | fixed | high | L4: `test_REG_003_zone_sounds`; proven |
| REG-004 | Act select of a cleared zone, character select, navigator: pictures missing | The menu heap held a file and its copy at the same time, and fragmented | `9dc2d8f4`, `6be80ea4` (`ps1/render/mn_ps1.cpp`: streamed pixels, one page at a time) | RV-73; AG 12-07; CC 12-09, 12-10 | DS, PX | fixed then returned | high | L4: `test_REG_004_soak`; proven |
| REG-005 | Staff roll of the extra ending without pictures | The 3D pack and its reserved video memory stayed resident; three credit maps left no room | `6be80ea4` (`cs3d_release`, streamed pictures) | RV-74 | DS | fixed | high | L4: `test_REG_005_113_endings`; proven |
| REG-006 | Every 3D cutscene fails after 2 KiB more code | The cutscene overlay grew into the room of the boss work block | `6be80ea4` (`ps1/heapcap.ld` assert, 160 quads) | RV-75 | DS | fixed | high | L1: `test_REG_006_boss_work_block_fits`; proven |
| REG-007 | Crash or freeze in the second 3D scene of a conversation | A work block allocated again per pack, then a stale pointer to one cleared overlay code | `6be80ea4` (`ps1/render/boss_ps1.cpp`) | CC 12-09 | DS | fixed | medium | L4: `test_REG_007_two_3d_scenes`; proven |
| REG-008 | Trap in `dcp_sin` during the transform | The sine table pointer led into an arena that had been reset | `6be80ea4` (`ps1/game/core.cpp`: own copy of `TRIG.BIN`) | RV-72 | PX | fixed | high | L4: `test_REG_031_008_transform_then_boss`, `test_REG_008_transform`; unproven: the scene no longer uses that table |
| REG-009 | Story lost after a stage: zone, act, character back to zero | The menus kept `gGameState` in their overlay and cleared it at every load | `3a7f14bd` (`ps1/game/mn_resident.c`) | RV-39 | DS | fixed | high | L1, L4: `test_card_cases`, `test_REG_009_story_state_outside_overlays`; proven |
| REG-010 | Build stops, or data runs into the overlay slot | Resident `.bss` past `0x801C0000` | `d1736d8a`, `74eccb22`, `8746ed52` (smaller arenas and code; the assert is in `ps1/heapcap.ld`) | AG 12-07; CC 12-22, 12-23 | build | fixed then returned (caught by the link) | high | L1: `test_REG_010_memory_margins`; proven |
| REG-011 | Resident code called into an overlay that was not loaded (boss acts) | Zone object code was called on boss acts, where a boss overlay fills the slot | `d1736d8a` (`obj_manager.c` guards) | p12 report; RV-09 | code review | fixed | medium | L1: `test_REG_011_reviewed_overlay_calls`; proven |
| REG-012 | All bosses failed to start | The boss got the raw file instead of its header, and the packs lacked `COLW` | `d1736d8a` (`ps1/game/core.cpp`, stage converter) | AG 12-07 | DS | fixed | high | L2: `test_REG_012_stage_sections`; proven |
| REG-013 | A battle in zone 1 or 6 without room for objects or the rival's path | A race needs more memory than an act | `edf8e365` (`ps1/game/vs_ps1.cpp`) | CC 12-22; p17 report | DS | fixed | high | L4: `test_REG_013_all_races`; proven |
| REG-014 | A race or act leaves only 30–185 KiB | No real reserve was ever found | — | RV-13; p17 report | DS | open | high | L4: `test_REG_014_special_stages`, `test_REG_014_free_memory`; proven |
| REG-136 | Debug build: a battle on Altitude Limit 1 has no room for the rival's path (`no room for Z61_0.RTP`); the computer drives by sight | The debug build's code leaves less memory (as REG-013) | As REG-134 | the emulator test, 2026-12-23 | DS, debug disc; not seen in the release, which has no switch to start a race directly | fixed | medium | L4: `test_REG_136_altitude_limit_path`; proven |
| REG-137 | **Story mode of Sonic: the zone map freezes with a white screen after the first boss** (also after the second). Blaze is not affected | `w->face.idx = calloc(...)` in `dreamcast/game/menus/mn_navi.c` gets no memory and is not checked: the navigator's face (about 10 KB) is written to address 0, over the BIOS tables. Blaze's face file never fits, so it stops earlier (REG-054) | `81e47c12` (`mn_navi.c`, `ps1/render/mn_ps1.cpp`): the face file (360 KB) is read only when the menus' memory has room for it and for what comes after it, and the picture's memory is checked. It has no room today, so the navigator speaks without a face (REG-054) | the emulator test, 2026-12-23; the same in the release disc with a saved game | DS, debug and release | fixed | high | L4: `test_REG_137_zone_map_freeze`; proven |

### Video memory, texture edges, colours

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-015 | Stripes or wrong pictures: sprites over the frame buffer, colours under the block cache, sprites over the stage page | Rectangles in video memory overlapped; the map lives in hand-written numbers in several files | `d581ecb7`, `03b5ba1e`, `6423e014` (`ps1/render/stage.cpp`, `bac.cpp`) | p05, p08, p09 reports; AG 12-01 | PX, DS | fixed then returned (3 times) | high | L2: `test_REG_015_acts`, `test_REG_015_bosses`, `test_REG_015_menus`; proven |
| REG-016 | Corrupt ring sparkles; wrong edge texels on flipped tiles and sprites | A texture coordinate of 256 wraps to 0 in 8 bits; mirrored pieces read one texel into the neighbour | `1baa6aec`, `13981712`, `13eea128` (`ps1/render/ps1_spr.cpp`, `ps1/render/stage.cpp`, packers) | p05 report; user 2026-12-02; RV-27 | PX, DS | fixed then returned (3 times) | high | L2, L3: `test_REG_016_sprite_rectangles`, `test_REG_016_packer`, `test_REG_016_every_pixel_of_a_sprite` and 1 more; proven |
| REG-017 | Red and blue exchanged: rings, springs, shoes, the memory card icon | A converter took ARGB1555 or the PNG channel order as the PS1's | `29910c42`, `03b5ba1e` (`rushconv/model.py`, `bac.py`), `06c21e5e` (`pack_menus.py`) | p06, p08, p16 reports | PX, DS | fixed then returned | high | L2: `test_REG_017_red_green_blue`, `test_REG_017_card_icon`; proven |
| REG-018 | About 30 % of model pixels missing | Colour 0 was not kept for transparent | `29910c42` (`rushconv/model.py`) | p06 report | PX, DS | fixed | high | L2: `test_REG_018_opaque_stays_opaque`; proven |
| REG-019 | Checkerboard holes in Leaf Storm's grass | Tile bitmaps lay in the Scratchpad, which the 3D code overwrites | `6423e014` (`ps1/render/stage.cpp`) | p09 report | DS | fixed | high | L1: `test_REG_019_scratchpad_users`; proven |
| REG-020 | Diagonal stripes in the stage | 8×8 tiles were copied without de-tiling them for a 256-wide page | `1baa6aec` (`rushconv/stage.py`) | p05 report | PX | fixed | high | L2: `test_REG_020_tiles_keep_their_pixels`; proven |
| REG-021 | Grey blocks instead of tiles | The texture page of a polygon belongs on its second UV word | `1baa6aec` (`ps1/render/stage.cpp`) | p05 report | PX | fixed | high | L3: `test_REG_021_block_pixels`; proven |
| REG-022 | Flipped tiles lost half their shape | A 14-word piece was advanced by 7 | `8c3b15b4` (`ps1/render/stage.cpp`) | p05 report; commit | PX, DS | fixed | high | L4: `test_REG_022_list_is_well_formed`; proven |
| REG-023 | Menu pictures blank or scrambled | Atlas files were still in the Dreamcast's twiddled order | `9dc2d8f4` (`pack_menus.py`) | AG 12-07 | DS, PX | fixed | medium | L2: `test_REG_023_untwiddle`; proven |
| REG-024 | Black stage and background palettes on zones 2–7 | Palettes were attached before the init that clears them | `eb5d47b2` (`ps1/render/stage.cpp`) | AG 12-02 | DS | fixed | high | L4: `test_REG_024_palettes`; proven |
| REG-025 | Boss 7: wrong palettes after a model change; palettes leak | The palette was not allocated again for a model that needs more; effect models never gave theirs back | `d1736d8a`, `6f17a585` (`ps1/render/boss_ps1.cpp`) | AG 12-07 | DS | fixed | medium | none: needs a long fight and a count of colour slots that the game does not keep |
| REG-026 | Boost, spin and flame sprites opaque or invisible | The transparency bit was missing in their colours | `13981712` (packers) | AG 12-02 | DS | fixed | high | L2: `test_REG_026_semi_transparent_colours`; proven |
| REG-027 | Menu text cannot be read: "Difficulty", the return button | Dreamcast layouts scaled down drop every fourth row and column | `4d5b4db2` (`mn_internal.h`, `MN_PS1_PANEL`) | RV-91; user 2026-12-22 (R4) | DS, PX | fixed | high | L3: `test_REG_027_panels_at_full_size`; proven |
| REG-028 | Battle Play's character select and the time-select box still small | Same cause, layouts not redone | — | RV-91; p18 report | DS | open | high | L3: `test_REG_028_two_screens_left`, known failure |

### Drawing list, GPU and its DMA

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-029 | Missing ground, black second view, lost backgrounds, invisible dialogue | The drawing list was full and the rest was dropped without a word | `d1736d8a`, `bff0f87a`, `edf8e365`, `326c61c4` (larger lists, drawing order; `ps1/gpu_chain.cpp` and its callers) | RV-84; AG 12-07; CC 12-09, 12-22 | DS | fixed then returned (4 times) | high | L4: `test_REG_029_nothing_dropped`; proven |
| REG-030 | The final boss drops pieces (153 with Blaze, 2 with Sonic in 600 ticks); Water Palace's boss with Blaze too (1,088 in 6,000 frames) | The 7,424-word list is too small for these scenes | `ps1/game/core.cpp`: the drawing list of a boss act takes what the pack memory has left (13,056 to 14,848 words), not all or nothing | RV-80; the emulator test, 2026-12-23 | DS | fixed | high | L4: `test_REG_030_boss_lists`; proven |
| REG-135 | Water Palace's boss with Blaze: the upper part of the sky is black for moments (about a third of the pictures) | The same full list as REG-030: the sky's faces are dropped | As REG-030 | the emulator test, 2026-12-23 | DS | fixed | high | L4: `test_REG_135_black_sky`; proven |
| REG-031 | Freeze in the transform or just after a boss loads | The list arena was switched in the middle of a frame; the GPU was still reading the old one | `6be80ea4` (`chainBegin()` after every switch) | RV-70 | DS only, PX hides it | fixed | high | L4: `test_REG_031_008_transform_then_boss`; unproven: without the fix the freeze does not come back on today's build |
| REG-032 | Menus: blank pictures and half speed; possible freezes | psyqo's upload shares the GPU port with the port's own DMA | `9dc2d8f4` (direct upload), `6be80ea4` (`sr::gpuUploadVram`) | AG 12-07; RV-71 | DS, PX | fixed then returned | high | L1: `test_REG_032_uploads_go_through_the_chain`; proven |
| REG-033 | Test hung while loading video memory | GPUSTAT bit 26 is no wait inside an upload | `58099a67` | p04 report | DS only | fixed | high | L1: `test_REG_033_no_command_ready_wait_while_loading`; proven |
| REG-034 | Sprites drawn with the wrong page | The ordering table is last in, first out; the page word was its own piece | `d581ecb7` (`bac.cpp`) | p05 report | PX | fixed | high | L4: `test_REG_034_texture_pages`; proven |
| REG-035 | Monitors without their icon | Two sprite orders shared one ordering-table bucket | `13981712` (`ps1/render/ps1_spr.cpp`) | user 2026-12-02; AG | DS | fixed | high | L3: `test_REG_035_sprite_orders`; proven |
| REG-036 | Holes when two dense layers need more than 32 blocks | 32 cells; views need up to 36 blocks (4 places of all acts), and 24 cells are left under the title card. A block without a cell threw out one that was in use | `ps1/render/stage.cpp` `texShare` (the blocks cut off by opposite edges of the screen share a cell) | RV-29 | counted over every view of the packs, 2026-12-24 | fixed | high | L3: `test_REG_036_shared_cells`; proven. L4: `test_REG_036_block_cache`; proven |

### 2D stages, sprites, HUD and effects

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-037 | A green band at the top of act 1 | The view is 240 lines, the DS's 192; the extra rows wrapped to the bottom of the backdrop | `4d5b4db2` (`ps1/render/stage.cpp` `drawBg`) | RV-89; user 2026-12-22 (R5) | DS, PX | fixed | high | L3: `test_REG_037_backdrop_rows`; proven |
| REG-038 | A seam at x = 256 in the backdrops of zones 2 and 7, a weak one in zone 5 | The sky of these zones is 256 wide, the screen 320; the Dreamcast version stretches it | `ps1/render/stage.cpp` `emitBgSkyStrip` (the fixed sky stretched by 5/4) | RV-81 | DS | fixed | high | L3: `test_REG_038_seam`, `test_REG_038_no_seam_in_the_other_zones`; proven |
| REG-039 | HUD cut off or too close to the top and bottom | Margins of 0, then 12 lines | `216fc378` (`bossex_ps1.cpp`), `8746ed52` (`ps1/game/core.cpp`: 20 lines) | user 2026-12-07 and 2026-12-22 (R11); RV-97 | DS, PX | fixed then returned | high | L3: `test_hud_margin`; proven |
| REG-040 | Camera shakes up and down in the act intro | The 4-byte size header of a map section was read as data (`LAYA` / `LAYB` first, `SPLT` later); camera and title card also ran in the wrong order | `03b5ba1e`, `0ea9291c` (`ps1/game/core.cpp`) | user 2026-12-02; AG 12-01, 12-02 | DS | fixed then returned | high | L3: `test_REG_040_section_headers`, `test_REG_040_converted_maps`; proven |
| REG-041 | Falls through the floor of Leaf Storm | Collision tables not remapped to the converted tiles, and the header above | `03b5ba1e` (`rushconv/stage.py`, `ps1/game/core.cpp`) | AG 12-01 | DS | fixed | high | L3: `test_same_as_reference`; proven |
| REG-042 | Missing objects past x = 32,767 (Altitude Limit 2) | 16-bit world coordinates | `eb5d47b2` (`ps1/render/stage.cpp`); routes `abcc18e4` | p11 report; CC 12-21 | DS | fixed | medium | L3: `test_REG_042_far_objects`; proven |
| REG-043 | Boost aura not drawn | The packer listed the wrong slots | `13981712` (packers) | user 2026-12-02 | DS | fixed | high | L2: `test_REG_043_player_effects_in_every_zone`; proven |
| REG-044 | Shields not drawn | They are 3D models and no code drew them | `35177e55` (`ps1/render/pm1.cpp`, `pack_player.py`) | user 2026-12-02 | DS | fixed | high | L4: `test_REG_044_shields`; proven |
| REG-045 | Boost trail flat, then too short | Its fading was ignored; later its faint end was light added to a bright sky | `884ded0a`, `8746ed52` (`ps1/render/ps1_spr.cpp`) | RV-25, RV-96; user 2026-12-22 (R10) | DS | fixed then returned | high | L3: `test_REG_045_trail`; proven. L5: by hand |
| REG-046 | Invincibility and infinite boost show nothing | The colour change had no caller on the PS1; the sparkles were missing too | `8746ed52` (`ps1/render/pm1.cpp`, `obj_peffect.c`) | RV-94; user 2026-12-22 (R8, R13) | DS | fixed | high | L4: `test_REG_046_colours`; proven |
| REG-047 | White flash darkens the picture, fades stop at half | One blend mode for everything | `d922ebec` (`ps1/render/ps1_spr.cpp`) | RV-23, RV-24 | DS | fixed | high | L3: `test_REG_047_master_brightness`; proven |
| REG-048 | Underwater tint wrong; water surface transparent and moving with the world | Tint by position on every sprite; surface drawn as a normal sprite | `276d7750` (`ps1/render/ps1_spr.cpp`) | RV-22, RV-26 | DS | fixed | high | L3: `test_REG_048_water_line`, `test_REG_048_water_surface`; proven |
| REG-049 | Rotated sprites skewed | Corners rounded one by one | `13eea128` (`ps1/render/ps1_spr.cpp`) | RV-28 | code review | fixed | high | L3: `test_REG_049_rotated_corners`; proven |
| REG-050 | Title card and results without background | The code was a stub | `5f0e3c33` (`pack_uibg.py`, `ps1/render/ps1_spr.cpp`) | RV-20, RV-21 | DS | fixed | high | L1, L4: `test_REG_050_backgrounds`, `test_REG_050_draw_functions_are_real`; proven |
| REG-051 | No 3D character on title card and results | Never called | `338a9e41` (`ps1/render/pm1.cpp`) | RV-34, RV-35 | DS | fixed | high | L4: `test_REG_051_characters`; proven |
| REG-052 | Boss health bar without its grey box | The picture was not in the pack | `19c5e9c3` (`pack_zone_spr.py`) | user 2026-12-07 | DS | fixed | high | L2: `test_REG_052_boss_panel`; proven |
| REG-053 | Black lines between or inside the wave strips | A strip could be taller than the 8 rows that were drawn | `ps1/render/stage.cpp` `drawBg` | RV-30; the test shows it with shorter waves too, in the last 24 lines of the screen | code review | fixed | high | L3: `test_REG_053_short_waves`, `test_REG_053_tall_waves`; proven |
| REG-054 | Navigator face never drawn, in the boss fights and on the zone map | Bosses: `UI_TEX_FACE` is skipped. Zone map: the face files (360 and 406 KB) do not fit in the menus' memory (425 KB with everything else) | — | RV-31 | code review | open | high | L1: `test_REG_054_navigator_face`, known failure |
| REG-055 | Title card, navigator and demo label only in English | Only English art is packed | — | RV-38 | code review | open | high | L2: `test_REG_055_languages`, known failure |
| REG-056 | Second, darker player image missing in fast moves | `dcp_model_afterimage` has no caller | `ps1/render/pm1.cpp` `pm1PlayerDraw` (the packets once more, in one colour, at the last frame's place: `chainReplay` with a tint) | RV-83 | DS | fixed | high | L3: `test_REG_056_afterimage`; proven |
| REG-057 | Leaf Storm: rope animation wrong | While he hangs on the rope the game moves the player in depth and shows him in perspective from the middle of the view (0x200 clear); `pm1PlayerDraw` drew him flat, so he left the rope | `ps1/render/pm1.cpp` `emitInDepth` | user 2026-12-06; seen in frames 2026-12-24 | DS | fixed | high | L3: `test_REG_057_player_in_depth`; L5; proven |
| REG-058 | Mirage Road: heat haze background wrong | The haze strips began at a whole tile row whatever the scroll said, so the picture jumped by up to 7 rows and moved in blocks; 28 of its mirrored tiles were stretched (REG-133) | `ps1/render/stage.cpp` `drawBg` | user 2026-12-06; P19 brief WP7 | DS, frames 2026-12-24 | fixed | high | L3: `test_REG_058_haze`; L5; proven |
| REG-059 | Night Carnival: post lights wrong | Not found; the 20 lamps of act 1 are drawn at their posts, lit and dark, since the zone sprites carry their own colours (`13981712`) | not known | user 2026-12-06; P19 brief WP7 | DS, frames 2026-12-24 | fixed | medium | L5: by hand only |
| REG-060 | Night Carnival: hook rotates wrongly | The parts were chosen by material instead of by DS shape, the model kept its flat view while the player rode it, and the player too (REG-057) | `tools/ps1/pack_zone_gmk.py` (shape of each limb), `ps1/render/pm1.cpp` `emitGmkModel` | user 2026-12-06; seen in frames 2026-12-24 | DS | fixed | high | L2: `test_REG_060_hook_parts`; L5; proven |
| REG-061 | Huge Crisis: crane drawn wrongly | The shape numbers were used as material numbers: other parts of the crane were drawn | as REG-060 | user 2026-12-06; seen in frames 2026-12-24 | DS | fixed | high | L2: `test_REG_061_crane_parts`; L5; proven |
| REG-062 | Water Palace: underwater lines and background wrong | The same strips as REG-058, under water, and 28 stretched mirrored tiles (REG-133) | `ps1/render/stage.cpp` `drawBg`; parts of the water earlier in `276d7750` | user 2026-12-06; P19 brief WP7 | DS, frames 2026-12-24 | fixed | medium | L3: `test_REG_053_tall_waves`, `test_REG_133_backdrop_tiles_at_the_page_end`; L5; proven |
| REG-063 | Altitude Limit: white border on parachute and platform | Most likely the mirrored edges fixed in `13eea128`; parachute, saucer and platforms have clean edges now | `13eea128` | user 2026-12-06; P19 brief WP7 | DS, frames 2026-12-24 | fixed | medium | L5: by hand only |
| REG-133 | Some mirrored backdrop tiles drawn stretched: Water Palace (28 cells, under water), Mirage Road (28), Dead Line (1) | A tile in the last column or row of its page, mirrored on the other axis only: its far edge is 256 and wraps to 0 (the cause of REG-016) | `ps1/render/stage.cpp` `bgQuadEdge` (the last texel in a quad of its own) | found while writing the tests, 2026-12-23; cells counted in the stage packs | host GPU; not looked at on screen | fixed | high | L3: `test_REG_133_backdrop_tiles_at_the_page_end`; proven |
| REG-143 | Character select: a white box with hard edges behind the dial and the name | The dial's regions showed BG2, the white base of the DS's other screen | `mn_psel.c` `PlayerSelect_Compose` | Dreamcast port `6d32489e`, 2026-12-23 | DS | fixed | low | L1: `test_REG_143_no_white_base`; proven |

### 3D models and animation

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-064 | T-pose, frozen walk and run, stiff Sonic in Special Stages | The animation packer and its two readers disagreed about the format: an invented header, steps other than 2, the compact form | `216fc378`, `d83729fa`, `4d5b4db2` (`ps1/render/boss_ps1.cpp`, `ps1/render/pm1.cpp`) | user 2026-12-07 (three reports), 2026-12-22 (R2); RV-88 | DS; PX with Debug stops on it | fixed then returned (3 times) | high | L3: `test_same_pose`, `test_REG_064_every_form_and_step`; proven |
| REG-065 | Running animation broken | Matrix channels were read as quaternions; the speed override stuck | `13981712` (`pack_player.py`, `ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: `test_REG_065_matrix_channels`; proven |
| REG-066 | Sonic lies down while braking fast | The last frame of even-length animations blended past the end | `35177e55` (`ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: `test_REG_066_last_frame`; proven |
| REG-067 | Egg Eagle flies too close; other boss parts out of place | Positions over 16 were cut by the number format | `19c5e9c3` (`pack_player.py` shift per channel, both readers) | user 2026-12-07; AG 12-07 | DS | fixed | high | L2: `test_REG_067_large_positions`; proven |
| REG-068 | Boss 7: Blaze in T-pose | 57 of 81, then 20 animations missing from her pack; then the pack itself missing on the full disc | `6f17a585`, `d83729fa`, `06c21e5e` (`pack_boss.py`, `mkdisc.sh`) | user 2026-12-07; RV-78 | DS | fixed then returned (3 times) | high | L2: `test_REG_068_animations`; proven |
| REG-069 | Missing animation data shows a T-pose without a message | No check at run time | — | RV-42 | code review | open | medium | none: covered in part by REG-068 (every animation the code asks for is on the disc) |
| REG-070 | Missing or twisted polygons on Sonic | Quads swapped twice; triangle and quad lists read as strips | `03b5ba1e`, `6423e014` (`rushconv/model.py`, `ps1/render/limb_hot.S`) | user 2026-12-02 (two reports); AG | DS | fixed then returned | high | L3: `test_REG_070_primitives`; proven |
| REG-071 | Holes in the top of Sonic's head | Quads culled by their first triangle only | `13981712` (`ps1/render/limb_hot.S`, `ps1/render/pm1.cpp`) | user 2026-12-02 | DS | fixed | high | L3: `test_REG_071_folded_quad`; proven |
| REG-072 | Torn shoes, ankles and wrists | Faces that join two bones used one bone | `03b5ba1e` (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.S`) | user 2026-12-01; AG | DS | fixed | high | L3: `test_REG_072_mixed_bones`; proven |
| REG-073 | Several hands and faces drawn at once | Parts hidden by default were drawn | `29910c42`, `03b5ba1e` (`ps1/render/pm1.cpp`) | p06, p08 reports | DS | fixed | high | L3: `test_REG_073_visible_parts`; proven |
| REG-074 | Limbs away from their joints, wrong depth, wrong way up | Number formats and axes of the DS not converted; wrong offsets and Z registers in the assembly | `29910c42` (`ps1/render/pm1.cpp`, `ps1/render/limb_hot.S`) | p06 report | PX, DS | fixed | high | L3: `test_REG_074_assembly_equals_cpp`; proven |
| REG-075 | Jitter on Sonic and bosses | A fixed scale left 2–5 bits of rotation | `6f17a585` (`ps1/render/pm1.cpp`, `ps1/render/boss_ps1.cpp`, `ps1/render/limb_hot.S`) | user 2026-12-07; AG | DS | fixed | medium | L3: `test_REG_075_precision`; proven |
| REG-076 | Transparent floor on Egg Fortress and Egg Eagle | The size check for polygons, added for another fix, rejected good ones | `19c5e9c3` (`ps1/render/limb_hot.S`, `pack_boss.py`) | user 2026-12-07; came in with `6f17a585` | DS | fixed | high | L3: `test_REG_076_size_check`; proven |
| REG-077 | Texture strips wrong on all bosses | Repeated textures wrapped per corner instead of per face | `6f17a585` (`pack_boss.py`) | user 2026-12-07; AG | DS | fixed | high | L2: `test_REG_077_full_width_faces`; proven |
| REG-078 | Egg Libra: crane and models broken | A joint table shared by all models was read after another model had overwritten it | `19c5e9c3` (`ps1/render/boss_ps1.cpp`) | user 2026-12-07 | DS | fixed | high | L3: `test_REG_078_joints_of_two_models`; proven |
| REG-079 | Scarab, Turtle, Libra: Sonic runs the wrong way | A quarter turn applied twice in round arenas | `19c5e9c3` (`ps1/render/pm1.cpp`) | user 2026-12-07 | DS | fixed | high | L3: `test_REG_079_facing`; proven |
| REG-080 | No blinking on bosses and their weak parts; Egg Turtle without blue | The colour changes were not connected | `19c5e9c3` (`ps1/render/boss_ps1.cpp`, `dreamcast/game/boss/`) | user 2026-12-07 | DS | fixed | high | L1: `test_REG_080_palette_functions_are_real`; proven. L5: by hand |
| REG-081 | Boss skies cut or black; near faces vanish | Sky scale over the number range; large faces past the GPU's limits | `d1736d8a`, `6f17a585`, `d83729fa`, `bff0f87a` (`ps1/render/boss_ps1.cpp`, `pack_boss.py`) | AG 12-07; CC 12-09 | DS | fixed then returned | medium | L4: `test_REG_081_boss_skies`; proven |
| REG-082 | Whole faces dropped close to the camera | No near-plane cut outside the sky path | `ps1/render/boss_ps1.cpp` `nearFaces`: the faces the assembly leaves out are cut at the near plane and split. Not for a face whose points hang on several bones | RV-43 | code review | fixed | medium | L3: `test_REG_082_near_plane`; proven |
| REG-083 | Hands and feet through the body before a boss | Depth steps made for arenas in a shallow scene | `8746ed52` (`ps1/render/boss_ps1.cpp`, `cs3d_ps1.cpp`) | RV-93; user 2026-12-22 (R7) | DS | fixed | high | L3: `test_REG_083_depth_steps`; proven. L5: by hand |
| REG-084 | Animations jump; player depth jumps | No blending; the pose cache also meant "boss" | `0991361b`, `338a9e41` (`ps1/render/pm1.cpp`) | RV-40, RV-41 | code review, DS | fixed | high | L3: `test_REG_084_depth_with_the_cache`; proven |
| REG-085 | A half-blended pose for two pictures after a change | State kept for one draw too long | `edf8e365` (`ps1/render/pm1.cpp`) | p17 report | DS | fixed | medium | L3: `test_REG_085_pose_after_a_blend`; proven |
| REG-086 | Player and effects without light or water tint | Never written; boss tint was a constant | `ps1/render/pm1.cpp` `playerTint` / `pm1LitTint` (the mean colour of the DS's lights, one per model); bosses 2, 3 and 7 set their own lights: `boss_ps1_set_lights` | RV-44 | DS | fixed | medium | L3: `test_REG_086_light`; proven. L5: the look |
| REG-087 | Limb and pose limits unchecked: over 64 points, full arena, stale cache, visibility guess, one animation slot | Checks missing in packers and renderer | — | RV-45 to RV-49 | code review, never seen | open | medium | L2: `test_REG_087_limb_size`; proven |
| REG-141 | Blaze's bosses have the colours of Sonic's (bosses 2 to 6 and F; in boss 1 the colours are the same) | The pack gave Blaze's palette files (`*_2p`) the colours of Sonic's (`*_1p`); boss 1 asked for fixed file numbers | `pack_boss.py` `_build_mpls`, `boss1.c` | Dreamcast port `6d32489e`, 2026-12-23 | pack compared with the game's files | fixed | medium | L2: `test_REG_141_blaze_boss_colours`; proven |
| REG-142 | A boss's defeat has no radial lines and no white flash at the cuts | Never drawn (the Dreamcast port had not drawn them either) | `boss_ps1.cpp` `bossPs1DrawScreenFx`, `pack_boss.py` `_defeat_lines` | Dreamcast port `6d32489e`, 2026-12-23 | DS | fixed | medium | L3: `test_REG_142_defeat_screen`; proven |
| REG-144 | The 3D objects of zones 2 to 6 (wheel, hand, table, hook, crane, glider) are not drawn at all | The linker merged the strings of `ZONES.OVL` into its last part, which is read only for a race: the objects had no model name | `ps1/build.mk` (`-fno-merge-constants` for the overlay's files) | found while fixing REG-060, 2026-12-24; since P17 | DS | fixed | high | L1: `test_REG_144_overlay_parts_keep_their_strings`; proven |
| REG-145 | The 3D objects of all zones are drawn in one flat colour | The vertices were cut to 12 bytes in P17 and this packer never wrote the place in the texture page; the crane's mirrored textures were never made | `tools/ps1/pack_zone_gmk.py` | found while fixing REG-060, 2026-12-24; since P17 | DS | fixed | high | L2: `test_REG_145_objects_have_texture_places`; proven |
| REG-146 | The final boss's white-out of the arena (between its phases) is missing | `bossf_blend` had no caller on the PS1 | `ps1/render/boss_ps1.cpp` `bossPs1DrawScreenFx`, `boss_ps1_blend` | found while fixing REG-132, 2026-12-24 | code review | fixed | high | L3: `test_REG_146_final_boss_white_out`; proven |

### CD and loading

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-088 | A lost CD answer stops the console for good | No time limit, retry or recovery | `fd32c44b` (`ps1/platform/cdread.cpp`) | RV-08 | forced fault on DS | fixed | high | L4: `test_REG_088_lost_answer`; proven |
| REG-089 | Boot can hang on audio start or a sound transfer | Waits without a limit | `318c8889` (`ps1/audio/xa_music.cpp`, `spu.cpp`) | RV-66 | code review | fixed | medium | L1: `test_REG_089_audio_waits_are_bounded`; proven |
| REG-090 | Long loads and silence around dialogues | Each 16 KiB was a new CD command; each page read its own files | `8746ed52` (`sr_cdStream`, `pack_vfs.py`) | RV-95; user 2026-12-22 (R9) | DS | fixed | high | L3, L4: `test_REG_090_dialogue_loads`, `test_bundle_two_colours`, `test_bundle_many_colours` and 1 more; proven |
| REG-091 | About 8 s before the logo; 5–9 s between title, menu and act | Many small blocking reads | — | RV-12, RV-36 | DS | open | high | L4: `test_REG_091_menu_times`, `test_REG_091_load_times`; proven |
| REG-092 | A big second read never finished | unknown; seen after a large upload | avoided in `d581ecb7` with a single file | p05 report | PX only | unclear | low | L4: `test_REG_092_pcsx_redux`; unproven: cause unknown |
| REG-093 | The game missed files past the table's limit; the console BIOS may not find the boot file | File table capped at 96, later 192; root directory over one sector | `9dc2d8f4`, `bff0f87a` (`cdread.cpp`, `mkdisc.sh`) | p14 report; CC 12-09 | DS | fixed then returned | high | L1: `test_REG_093_tables`; proven |
| REG-094 | A file that cannot be read gives no message. No act pack: back to the act select. No zone sprites: the act runs without objects and HUD. No menus overlay: a wrong scene starts | No error screen; most callers go on | — | RV-11; seen in the emulator with each file removed, 2026-12-23 | DS | open | high | L4: `drop`, known failure |

### Audio

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-095 | Results music cut after about 3 of 6.9 s | The music clock stood still in loads and ran 0.7 % fast | `c9402b7d` (`ps1/audio/xa_music.cpp`) | RV-99; user 2026-12-23 (R14) | DS | fixed | high | L3, L4: `test_REG_095_results_music`, `test_music_clock`; proven |
| REG-096 | Loops may jump early | The count starts when the read is accepted, before the seek ends: 6 to 12 rows (0.3 to 0.6 s) too early, measured 2026-12-24 | `c9402b7d`; `ps1/audio/xa_music.cpp` `setPositionFrom`: the drive is asked where it is (GetlocP) | RV-60 | DS | fixed | high | L3: `test_REG_096_position`; L4: `test_REG_096_loop`; proven |
| REG-097 | Music stops for good after a file is read | The read stopped the stream and nothing resumed it | `2ddd7479` (`ps1/audio/xa_music.cpp`) | RV-61 | DS | fixed | high | L4: `test_REG_097_music_comes_back`; proven |
| REG-098 | No music in the main menu | The menus paused the music by hand as well | `8746ed52` (`mn_ps1.cpp`) | RV-92; user 2026-12-22 (R6) | DS | fixed | high | L3, L4: `test_REG_098_menu_music`, `test_menu_music_is_not_paused_by_hand`; proven |
| REG-099 | Water Palace or Dead Line can start with the wrong music layer | A delayed start kept the old channel | `2ddd7479` (`ps1/audio/xa_music.cpp`, `audio_ps1.cpp`) | RV-62 | code review | fixed | medium | L4: `test_REG_099_layer`, `test_REG_099_layer_under_water`; proven |
| REG-100 | Boss music missing or wrong | File numbers start at 1, the disc script counted from 0 | `d1736d8a` (`mkdisc.sh`) | p12 report | DS | fixed | high | L2: `test_REG_100_music_table`; proven |
| REG-101 | Boost, enemy and Blaze's jump sounds missing | Signed noise samples read as unsigned; then still 8 dB too quiet | `d1d40533` (`srb.py`), `41ca0605` (`snd_drv.c`) | user 2026-12-02 (two reports) | DS | fixed then returned | high | L2: `test_REG_101_noise_samples_are_signed`; proven |
| REG-102 | No voice on results, title card, navigator | The voice hook was never set | `8746ed52` (`ps1/game/core.cpp`) | RV-98; user 2026-12-22 (R12) | DS | fixed | high | L1, L3: `fields`, `test_results_voice`; proven |
| REG-103 | Two banks could overlap in Battle Play | A second bank had a fixed address | `326c61c4` | RV-64 | code review | fixed | high | L2: `test_REG_103_sound_memory`; proven |
| REG-104 | Effects late or lost in 30 fps scenes | The sequencer moves a fixed step per update | `ps1/audio/snd_out_ps1.cpp` `ps1_sound_late_frames`: the sequencer makes up for the time a slow scene loses | RV-63 | code review | fixed | medium | L3: `test_REG_104_sequencer_speed`; proven. L5: by ear |
| REG-105 | Low notes up to 17 cents off; restart of a jingle can be lost; a missing bank is silent | Loop size; stop and start in one sample; result ignored | `ps1/audio/spu.cpp` (32 samples a period), `ps1/audio/audio_ps1.cpp` (no key-off before the key-on); a missing bank: REG-094 | RV-65, RV-67, RV-68 | code review | fixed | medium | L3: `test_REG_105_note_pitch`, `test_REG_105_jingle_restart`; proven |
| REG-139 | **Blaze's music in the acts with two layers: upside down in Dead Line a boss's music plays; in Water Palace nothing changes under water, and out of the water another track can start** | Blaze's music starts on layer 1, whose track is already on channel 1. `audio_music_play_layers` takes that as the base channel, so layer 1 becomes channel 2, which holds other music (`z3es__SEQ_boss`) | `81f109f2` (`ps1/audio/audio_ps1.cpp`): two layers are always channels 0 and 1 | the emulator test, 2026-12-23 (channel 2 for 1,000 frames in `z72`); the channels in `MUSIC.TBL`. Not listened to | DS | fixed | high | L4: `test_REG_139_blaze_layers`; proven |
| REG-140 | A note or effect is missing when another one starts right after it (consoles only; no emulator shows it) | The SPU looks at the key-on registers every 1,536 cycles and only the last write counts; the driver wrote one voice at a time | `ps1/audio/spu.cpp` `keyOn` (as nugget `b3151893`, which lost 55 of 128 notes on an SCPH-1000 and an SCPH-5501) | upstream's measurement; code review, 2026-12-23 | not reproduced here | fixed | high | L3: `test_REG_140_notes_in_a_row`; proven |

### Game flow and logic

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-106 | Real pad ignored; a script plays | Bench input left in normal builds | `884ded0a` (`ps1/game/core.cpp`) | RV-03 | DS | fixed | high | L1, L4: `test_REG_106_no_input`, `test_REG_106_no_input_script_in_release`; proven |
| REG-107 | Boss acts: player does not move until a button is pressed | A bench leftover muted the keys | `dd23586c` (`ps1/game/core.cpp`) | RV-50 | DS | fixed | high | L4: `test_REG_107_held_direction`; proven |
| REG-108 | Boss demo differs from the DS recording | Not proven either way | — | RV-50 | DS | unclear | medium | none: no trusted recording of the DS fight to compare with |
| REG-109 | Attract demos were a fake script | DS recordings not used | `3a7f14bd` (`ps1/game/core.cpp`, `demo.c`) | RV-04 | DS | fixed | high | L4: `test_REG_109_release_demos`; proven |
| REG-110 | Final Zone loads Leaf Storm | No mapping for its acts; a missing file fell back silently | `5f0e3c33` (`ps1/game/core.cpp`, `mkdisc.sh`) | RV-05 | code review, DS | fixed | high | L4: `test_REG_110_right_pack`; proven |
| REG-111 | The final boss never loads on the full disc | Its player pack was made only for the one-boss disc | `06c21e5e` (`mkdisc.sh`) | RV-78 | DS, full disc | fixed | high | L1: `test_REG_111_named_files_exist`; proven |
| REG-112 | Story stops after act 1 | The menu threw away the next-stage request | `bacc1438` (`mn_ps1.cpp`) | RV-51 | DS | fixed | high | L4: `test_REG_112_zone_one`; proven |
| REG-113 | Cutscenes and endings skipped | Menu requests not served | `6be80ea4` (`ps1/game/core.cpp`) | RV-06 | code review, DS | fixed | high | L4: `test_REG_005_113_endings`; proven |
| REG-114 | Boss 7 and final boss without their talks | The talk hooks are never set | — | P19 brief; p15 report | code review | open | high | L1: `test_REG_114_boss_talks`, known failure |
| REG-115 | Extra boss: pause freezes the game | The pause menu was never started there | `19c5e9c3` (`ps1/game/core.cpp`) | user 2026-12-07 | DS | fixed | high | L4: `test_REG_115_extra_boss_pause`; proven |
| REG-116 | Dead Line battles: players face left | Player created before the split line was known | `edf8e365` (`ps1/game/core.cpp`) | RV-82 | DS against host | fixed | high | L4: `test_REG_116_same_as_host`; proven |
| REG-117 | Different results on Mac and MIPS: shifts, float rounding, an out-of-range read | Undefined shifts; truncated floats; a DS table read past its end | `f7e4bce3`, `2ff3494c` | p01 report; CC 12-22 | host | fixed | high | has the host suites (`tools/ps1/host_tests.sh`, `--san`, `twin_run.sh`) in `test-full`; unproven here |
| REG-118 | Horizontal lines in the slides before the title | A picture cut on both sides was scaled the second time | `4d5b4db2` (`mn_titledemo.c`, `ovl2d.hh`) | RV-90; user 2026-12-22 (R3) | DS, PX | fixed | high | L3: `test_one_texel_a_pixel`; proven |
| REG-132 | Boss 7 without its one-shot effects (boost, fire, smoke); Water Palace's boss without its water spray | The hooks `fx3d` and `water_fx` are set by the Dreamcast's `main.c` and never by the PS1 layer | `ps1/render/ps1_spr.cpp` `ps1SprFx3dSpawn` / `ps1SprFx3dWater`, set in `ps1/game/core.cpp` | found while writing the tests, 2026-12-23 | code review | fixed | high | L1: `test_REG_132_boss_effect_hooks`; L3: `test_REG_132_effects_in_the_arena`; proven |
| REG-138 | **Pause, Restart: the act runs again but the screen stays black** | The Dreamcast's `main.c` loads the stage again; the PS1's `core.cpp` only calls `ui_stage_restart()`, so the black cover of the pause menu is drawn for ever | `385c83ed` (`ps1/game/core.cpp`): the act is loaded again from its start, with the lives as they are | the emulator test, 2026-12-23, zones 1 and 3 | DS, debug and release | fixed | high | L4: `test_REG_138_restart`; proven |
| REG-134 | Debug and test discs: the attract demos never start (`demotab.bin missing`) | The 2,048 bytes for the table do not fit the debug build's resident heap (1,524 B left). The release plays them | The memory shared by the boss runtime and the stage renderer (`ps1/overlay.ld`, 30 KB) | the emulator test, 2026-12-23 | DS, debug disc | fixed | high | L4: `test_REG_134_debug_demos`; proven |

### Speed

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-119 | Leaf Storm at 48–58 fps in the debug build | Not known; the release build was never measured | — | RV-77 | DS | open | high | L4: `test_REG_119_120_121_speed`; proven |
| REG-120 | Water Palace act 1 at 46–54 fps | Not known | — | RV-37 | DS | open | high | L4: `test_REG_119_120_121_speed`; proven |
| REG-121 | Bosses at 25–38 fps, final boss 20–24 | Geometry and two game steps per picture | — | RV-80; P19 brief | DS | open | high | L4: `test_REG_119_120_121_speed`; proven |
| REG-122 | Battle Play falls to 13–15 pictures a second for moments | Two simulations and two views | — | RV-85 | DS | open | high | L4: `test_REG_122_speed`; proven |
| REG-123 | An empty second controller port costs 105 µs every frame | Polled every frame | `b55db110` (`ps1/main.cpp`) | RV-10 | code review | fixed | high | L3: `test_REG_123_polls`; proven |
| REG-124 | Floating point in console code | Hidden float maths in boss, UI and cutscene code | `d1736d8a`, `9dc2d8f4`, `2860f86d` | p07, p12, p15 reports | build | fixed then returned (caught by the check) | high | L1: `test_REG_124_no_floating_point`; proven |

### Build, disc and test tools

| ID | Symptom | Root cause | Fix | Evidence | Environment | Status | Confidence | Check |
|---|---|---|---|---|---|---|---|---|
| REG-125 | "Release" builds and checks passed without the game in them | `make dist` built the P03 skeleton | `5f0e3c33` (`ps1/Makefile`, `mkdisc.sh`) | RV-02 | build | fixed | high | L1: `test_REG_125_release_holds_the_game`, `test_REG_125_file_count`; proven |
| REG-126 | Test bench on screen for 10 s at start | Drawn while the first scene loaded | `884ded0a` (`demo.cpp`) | RV-01 | DS | fixed | high | L1: `test_REG_126_no_bench_in_release`; proven |
| REG-127 | A check passes on old results | A refused or skipped run left the previous log or disc in place | no commit: the scripts were temporary; rules written in the P20 brief | CC 12-10, 12-22 | test tools | fixed then returned | high | L3: `test_REG_127_no_emulator_is_not_a_pass`, `test_REG_127_old_results_are_deleted`, `test_REG_127_a_busy_emulator_is_not_a_pass` and 3 more; proven |
| REG-128 | PCSX-Redux crashed again and again | A malformed capture list and a script that retried for ever | `4d5b4db2` (`headless.sh` checks the list) | user 2026-12-22; CC | PX | fixed | high | L1: `test_REG_128_bad_capture_list_is_refused`; proven |
| REG-129 | Assembly path not compared with the C path | The disc script dropped the `LIMB_ASM` switch | `29910c42` (`mkdisc.sh`) | p06 report | build | fixed | high | L1: `test_REG_129_limb_switch_reaches_the_build`; proven |
| REG-130 | Video-memory test found nothing to compare | A 14-byte record read as 16 | `58099a67` | p04 report | PX, DS | fixed | high | L3: `test_REG_130_record_size`; proven |
| REG-131 | Two builds of one source give different discs | Uninitialised sector tails; a clock in the manifest; the folder date still differs | `d25cd95d`, `a6ae441d`; the folder date: `tools/ps1/mkdisc.sh` | commits; CC 12-22 | build | fixed | high | L1: `test_REG_131_file_dates`, `test_REG_131_folder_date`; proven |

## Not in the list

- RV-32 and RV-33 were not bugs. RV-14 and RV-15 are gaps in testing and approval. RV-07 (saves) and RV-76 (crash
  report) were missing features, since added.
- Compile and link errors fixed within the same edit, and mistakes in throw-away scripts, are left out.

## Evidence that could not be used

- The first agent's session (2026-11-30 to 12-01, P00–P06) was compacted: most of its dropped text is only in its raw log.
  It was searched by keyword; P00–P06 rely on the phase reports and commits.
- GitHub issues are disabled for this repository.
- Captures and emulator logs were deleted after each phase, as the workspace rules ask.

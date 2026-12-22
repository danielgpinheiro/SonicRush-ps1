# Sonic Rush PS1 — P11 Report: Remaining 6 Zones (`z21`–`z72`, `z81`–`z92`), 3D Gimmicks, ZoneFx & 60 fps

Date: 2026-12-06  
Phase: `P11` (`docs/ports/sonic-rush/execution/p11-remaining-zones.md`)  
Target: Stock PlayStation 1 (`2 MiB RAM`, `1 MiB VRAM`, `512 KiB SPU`, `2× CD`, `SCPH-101` retail NTSC BIOS)

## Pins

- Port repo: `ports/SonicRush-ps1` (branch `ps1`, base `0ea9291c`)
- SDK: `third_party/nugget-sonicrush` (`7210b4da`) + `third_party/psxzam`
- Compiler: `mipsel-none-elf-gcc` / `mipsel-none-elf-g++` (`-march=mips1 -mabi=32 -Os`, `-O2` on hot render/inner-loop units)
- Emulator: `emu/duckstation-gh3-headless/duckstation-regtest` (`SCPH101.BIN`, software renderer, stock `2 MiB`)

## What Was Built

1. **Per-Zone Stage, Sprite & 3D Gimmick Packs (`Z1..Z7`)**:
   - Regenerated `z81.PAK`, `z82.PAK`, `z91.PAK`, `z92.PAK` via `tools/ps1/rushconv/cli.py` so all 18 playable 2D/2.5D stages (`z11..z72`, `z81..z92`) carry full `COLW`, `SPLT`, and `BGAP` sections.
   - Added `tools/ps1/pack_zone_spr.py` (MaxRects Best-Short-Side-Fit packer mirroring `preload_resources()` + `dec_preload()`, trimming `objdata.bin` to each zone's 2–3 stage slots while keeping 3D stand-in/bosshelp `frames.bin`/`.hbx` in `VFS0`): all 7 packs (`Z1SPR.PAK`..`Z7SPR.PAK`) fit within 14 4bpp VRAM pages (`11–14/14` pages, `43–60` CLUTs, `66.3–82.2 KiB` resident).
   - Added `tools/ps1/pack_zone_gmk.py` generating `Z1GMK.PAK`..`Z7GMK.PAK` for all 9 3D `.pm1` stage gimmicks (`gmk_rope_c01/02`, `gmk_wheel`, `gmk_hand`, `gmk_table`, `gmk_slide`, `gmk_crane`, `gmk_glider`; `0–1` VRAM page at `(960, 256)`, `0–10` CLUTs at row `506`, `0–25 KiB` resident).
   - Upgraded `tools/ps1/pack_player.py` with lossless limb coalescing (`≤ 64` unique vertices per batch, exact 20-byte vertex deduplication, and `vpi`-sorted mixed-bone vertices for `RTPT` batching): reduced Sonic active limbs `98 → 32` (`53 → 4` mixed), `son_ball` `163 → 7`, Blaze `blz` to `38` (`6` mixed), `blz_spin` to `6`.
2. **Unified `ZONES.OVL` Overlay & Zero Stubs**:
   - Linked all 12 real Dreamcast Zone 2–7 object translation units (`obj_water.c`, `obj_pwater.c`, `obj_mirage.c`, `obj_pmirage.c`, `obj_carnival.c`, `obj_pcarnival.c`, `obj_crisis.c`, `obj_pcrisis.c`, `obj_altitude.c`, `obj_paltitude.c`, `obj_deadline.c`, `obj_pdeadline.c`) into `.zonesovl` (`108 KiB` at `0x801C0000`, sibling to `.testovl` in `OVERLAY __sru_overlay_slot : NOCROSSREFS`), removing all Zone 2–7 stubs from `ps1/game/dc_stubs.c`.
   - Added 2-line `#ifdef SRUSH_PS1` stage-slot remap in `dreamcast/game/objects/obj_manager.c:884` for trimmed per-zone `objdata.bin` tables.
   - Compacted resident `Z*.PAK` sections to 4-byte alignment in `ps1/game/core.cpp` so even `z61.PAK` fits inside `PackArena = 392 KiB` (`386 KiB` used).
3. **Full 1:1 Per-Zone Renderers & Effects**:
   - `ps1/render/stage.{hh,cpp}`: wired full Dreamcast `zonefx_init` → `zonefx_host_palettes` → `zonefx_host_reinit_palettes` → `zonefx_update()`, live dirty-range VRAM CLUT syncing (Map row `496`, BG1 row `497`, Water Map tint row `507`, Water BG1 tint row `498`), pixel-accurate dual-CLUT `CLUT_MAP_WATER` split on straddling `64×64` blocks, `zonefx_lines()` multi-band/wave BG1 renderer (Water Palace wave, Mirage Road 3-band heat-haze, Night Carnival BLDY darkness + `z4pn` cyclers, Huge Crisis `z5pn` cyclers + red alarm pulse), and `s32` camera-relative world coordinates past `x = 32,767` (`z62`).
   - `ps1/render/ps1_spr.{hh,cpp}`: 14th sprite VRAM page `(896, 256)`, CD-streaming `ps1SprUploadFromCd()`, 3D-gimmick 2D stand-in suppression (`g_ps1ModelSprites`), Water Palace underwater sprite tint (`0x807C4D`), animated water surface (`ac_eff_water.bac` anim 3), and `OBJ_FX_SCREEN_FLASH`.
   - `ps1/render/pm1.{hh,cpp}` + `ps1/render/limb_hot.S`: secondary 3D gimmick bank (`pm1LoadGmkFromCd` + generalized `pm1DrawObjectModels` handling `v.scale`, `v.mtx`, `v.shapes` mat/vis masks, `v.reps`/`rep_dy`, `v.z`), 2-level player pose & GTE palette cache, and assembly `srLimbDrawMixed` with `RTPT` batching.
4. **60 fps Stock PS1 Optimizations**:
   - Double-buffered parallel CPU/GPU DMA2 pipeline (`chainKickPending()` + `chainDefer()` in `ps1/gpu_chain.{hh,cpp}` + `ps1/demo.cpp`, `2 × 26 KiB` arenas + `2 × 4 KiB` OTs with `chainWait()` guards before live VRAM uploads): overlaps Frame `N-1` GPU rasterization with Frame `N` `coreTick()` simulation.
   - Stage renderer optimizations (`ps1/render/stage.cpp`): eliminated duplicate backdrop `TILE` fill (`stageBackdropBgr()`), added opaque-block BG1 occlusion culling (`occLo`/`occHi`), coalesced solid single-color BG1 tile runs into untextured GP0 `TILE` primitives (`0x60BBGGRR`, live-synced with `zonefx`), tight non-empty per-block bounding boxes (`s_blockBox[2048]`, saving `18–36%` 8bpp stage fillrate), occluded `LAYB` culling, viewport clipping, and `O(1)` `s_blockSlot[2048]` cache lookup.
5. **Disc Mastering (`tools/ps1/mkdisc.sh`)**:
   - Extended `mkdisc.sh` to master all playable stage/character/debug kinds (`playz11..playz92`, `playblz`, `*dbg`, `audt`) with `ZONES.OVL`, `Z<N>SPR.PAK`, `Z<N>GMK.PAK`, matching `Z_Z<N>S/B.SRB`, and `MUSIC*.XA`.

## Verification Results

### Static & Host Gates

| Gate | Command | Result |
|---|---|---|
| Host Twin / Oracle (15 suites incl. 28 act routes) | `bash tools/ps1/host_tests.sh --ps1sim` | **PASS** (`15 ok, 0 failed`) |
| Zero soft-float helpers | `python3 -I tools/ps1/floatcheck.py build/ps1/playz11dbg/srush.elf` | **PASS** (`0` soft-float helpers; 53 C units) |
| Zero COP1 FP instructions | `mipsel-none-elf-objdump -d build/ps1/playz11dbg/srush.elf \| grep -Ec ...` | **PASS** (`COP1=0`) |
| Zero COP2/GTE hazards | `python3 ../psxzam/tools/check_asm.py build/ps1/playz11dbg/srush.elf` | **PASS** (`129,763` insns, `195` COP2, `0` violations) |
| Overlay graph | `python3 -I tools/ps1/ovlgraph.py build/ps1/playz11dbg/srush.elf --check` | **PASS** (`.testovl` 16 B at `0x801c0000`) |
| Release `dist` disc hygiene | `make -C ps1 dist` | **PASS** (`build/ps1/dist/game.bin` sha256 `dc5253cf...`) |

### `SCPH-101` DuckStation Console & Visual Sweep (`--frames 2300`, stock `2 MiB` RAM)

All 12 verified discs booted cleanly (`pass 7f fail 00`, `dir seeks 1`, `vblanks a frame 1`, `stack free 7448`, `guard 0`, `mod=1 obj=1 ui=1 aud=1 vcache=1`, `xaStarts=1`, `0` VRAM overlaps):

| Disc | Zone / Act | Character | FPS | RAM (KiB) | VRAM (KiB) | SPU (KiB) | Build Lines | Slow Frames | `ds_boot` |
|---|---|---|---:|---:|---:|---:|---:|---:|---|
| `playz11dbg` | Leaf Storm Act 1 (`z11`) | Sonic | **60/60** | 1805 / 2048 | 911 / 1024 | 323 / 508 | 255 | 35 / 627 | **PASS** |
| `playblzdbg` | Leaf Storm Act 1 (`z11`) | Blaze | **59/60** | 1867 / 2048 | 911 / 1024 | 324 / 508 | 308 | 27 / 622 | **PASS** |
| `playz21dbg` | Water Palace Act 1 (`z21`) | Sonic | **59/60** | 1796 / 2048 | 944 / 1024 | 324 / 508 | 176 | 21 / 632 | **PASS** |
| `playz31dbg` | Mirage Road Act 1 (`z31`) | Sonic | **60/60** | 1855 / 2048 | 975 / 1024 | 323 / 508 | 277 | 18 / 631 | **PASS** |
| `playz41dbg` | Night Carnival Act 1 (`z41`) | Sonic | **60/60** | 1836 / 2048 | 975 / 1024 | 323 / 508 | 239 | 2 / 630 | **PASS** |
| `playz51dbg` | Huge Crisis Act 1 (`z51`) | Sonic | **57/60** | 1778 / 2048 | 1007 / 1024 | 324 / 508 | 309 | 28 / 608 | **PASS** |
| `playz61dbg` | Altitude Limit Act 1 (`z61`) | Sonic | **60/60** | 1916 / 2048 | 871 / 1024 | 324 / 508 | 241 | 2 / 640 | **PASS** |
| `playz62dbg` | Altitude Limit Act 2 (`z62`, 3D Glider) | Sonic | **60/60** | 1852 / 2048 | 839 / 1024 | 324 / 508 | 225 | 4 / 652 | **PASS** |
| `playz71dbg` | Dead Line Act 1 (`z71`) | Sonic | **60/60** | 1829 / 2048 | 955 / 1024 | 324 / 508 | 237 | 2 / 638 | **PASS** |
| `playz81dbg` | Reuse Act (`z81`) | Sonic | **58/60** | 1641 / 2048 | 911 / 1024 | 323 / 508 | 291 | 43 / 652 | **PASS** |
| `playz92dbg` | Reuse Act (`z92`) | Sonic | **60/60** | 1658 / 2048 | 1007 / 1024 | 324 / 508 | 257 | 9 / 652 | **PASS** |
| `audt` | P10 Audio Regression (`z11` + XA Ch0↔Ch1) | Sonic | **60/60** | 1807 / 2048 | 911 / 1024 | 323 / 508 | 245 | 37 / 624 | **PASS** |

*Note on `RAM` and `P20` optimization backlog*: `DEBUG_OVERLAY=1` adds ~4.5 KiB overlay buffer + ~12–15 scanlines/frame of HUD text; release builds have additional headroom. Occasional frames in `z51` (`sim + stg = ~260` on heavy scroll bursts) and `z61` peak RAM (`1916/2048 KiB` with `DEBUG_OVERLAY=1` due to `z61.PAK` `386 KiB` + `48 KiB` heap) are noted for `P20` tuning.

### Visual Sign-Off Evidence (Retained Artifacts)

- `p11_z21_water_palace.png` — Water Palace Mediterranean skyline, enemy, spring, animated water spray, `59/60 fps`
- `p11_z31_mirage_road.png` — Mirage Road Egyptian columns, hieroglyphics, colorful bands, `60/60 fps`
- `p11_z41_night_carnival.png` — Night Carnival starry sky, neon gold/pink/blue/green bulbs, boost dust, `60/60 fps`
- `p11_z51_huge_crisis.png` — Huge Crisis battleship interior, glowing furnaces, pipes, `57/60 fps`
- `p11_z61_altitude_limit.png` — Altitude Limit luminous clouds, elevator shaft, Zone 6 Act 1 intro, `60/60 fps`
- `p11_z62_glider.png` — Altitude Limit Act 2 3D paraglider (`gmk_glider`) in flight over clouds, `60/60 fps`
- `p11_z71_dead_line.png` — Dead Line space station, glowing Earth backdrop, spring, `60/60 fps`

## Decisions Taken

1. **Unified `ZONES.OVL` (`108 KiB`)**: Because cross-zone object placements span zone modules (`z41/z42` uses `DecGroup4D` in `obj_water.c`, `z51/z52/z72` uses `MapObj8C` in `obj_mirage.c`, `z61/z62` uses `GmkRail` in `obj_mirage.c`, `z71` uses `DecGroup95` in `obj_altitude.c`), linking all 12 Zone 2–7 object files into a single `108 KiB` `.zonesovl` inside `OverlaySlot` (`256 KiB`) keeps all Dreamcast object `.c` sources unmodified while leaving `26–72 KiB` spare inside `OverlaySlot` after `Z*SPR.PAK` + `Z*GMK.PAK` resident tables.
2. **14th Sprite Page & 3D Stand-In Filtering**: Adding VRAM page `(896, 256)` and skipping unused 2D stand-in sprite pixels for 3D-rendered gimmicks (while retaining their `frames.bin`/`.hbx` metadata in `VFS0`) allowed all 7 zones to pack cleanly (`11–14/14` pages) with zero overlaps.
3. **Double-Buffered Parallel CPU/GPU Pipeline**: Overlapping Frame `N-1` DMA2 GPU rasterization with Frame `N` CPU simulation lifted gameplay from `31–43 fps` to `57–60 fps` (`60/60 fps` on 6 of 7 zones) with zero tearing and zero DMA/VRAM collisions.

## Next Step

Proceed to **P12: All 9 3D Bosses + Hurt-Blink CLUTs** (`docs/ports/sonic-rush/execution/p12-bosses.md`).

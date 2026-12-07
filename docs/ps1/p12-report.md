# P12 Report — All 9 3D Bosses (Bosses 1–7, Final Boss Egg King, Extra Boss Egg Salamander)

**Status:** DONE — All 9 3D bosses (`z13..z73`, `zf3`, `bex` / stage 26) running real Dreamcast C99 boss code (`dreamcast/game/boss/*.c`, 36,644 lines) on stock PS1 (`2 MiB RAM`, `1 MiB VRAM`, `512 KiB SPU`, `2x CD`, `SCPH-101` retail NTSC BIOS) with integer Q12 PS1 GTE 3D rendering, universal Hurt-Blink Flash CLUTs, live boss XA BGM + SPU SFX/voices, zero soft-float helpers, zero COP1 instructions, zero COP2 hazards, and 15/15 Host Oracle (`--ps1sim`) parity.

---

## 1. Per-Boss Asset Packs & Compact Boss Sprite Pack

### Per-Boss RPAKs (`tools/ps1/pack_boss.py`)
Each boss packs its 3D `.dcm` models (quad-first limbs, baked 4bpp atlas UVs at `MVTX+14`), quantized Q14/Q11 `DANI` joint animations, `.dcv` visibility tracks, trimmed per-stage `BDAT` (`bossdata.bin` / `bossex.bin`), optional `B7BC` (`boss7bac.bin`) or Extra Boss streamed tails (`ZEXD`, `VSSN`, `VSBZ`), and streamed VRAM tails (`MTPG` 4bpp 256×256 pages + `MTPL` 16-color BGR555 CLUTs with `STP = 0x8000` on translucent materials).

| Boss | Stage | Pack | Models | DCA | DCV | Resident RAM | VRAM Pages (cap 12) | CLUTs (cap 138) | Overlay (`0x801C0000`) |
|---|---|---|---|---|---|---|---|---|---|
| Boss 1 — Egg Hammer | `z13` (2) | `B1.PAK` | 9 | 7 | 0 | 244.8 KiB | 4 / 12 | 40 / 138 | `BOSS1.OVL` (45 KiB) |
| Boss 2 — Egg Turtle | `z23` (5) | `B2.PAK` | 21 | 15 | 0 | 305.9 KiB | 6 / 12 | 59 / 138 | `BOSS2.OVL` (41 KiB) |
| Boss 3 — Egg Scarab | `z33` (8) | `B3.PAK` | 13 | 12 | 0 | 243.5 KiB | 6 / 12 | 71 / 138 | `BOSS3.OVL` (45 KiB) |
| Boss 4 — Egg Libra | `z43` (11) | `B4.PAK` | 17 | 3 | 0 | 200.8 KiB | 5 / 12 | 82 / 138 | `BOSS4.OVL` (52 KiB) |
| Boss 5 — Egg Fortress | `z53` (14) | `B5.PAK` | 12 | 9 | 0 | 275.0 KiB | 5 / 12 | 58 / 138 | `BOSS1.OVL` (45 KiB) |
| Boss 6 — Egg Eagle | `z63` (17) | `B6.PAK` | 20 | 14 | 0 | 265.3 KiB | 5 / 12 | 63 / 138 | `BOSS6.OVL` (75 KiB) |
| Boss 7 — Sonic vs Blaze | `z73` (20) | `B7.PAK` | 18 | 15 | 2 | 353.4 KiB | 6 / 12 | 101 / 138 | `BOSS7.OVL` (72 KiB) |
| Final Boss — Egg King | `zf3` (23) | `BF.PAK` | 26 | 11 | 1 | 329.5 KiB | 8 / 12 | 77 / 138 | `BOSSF.OVL` (152 KiB) |
| Extra Boss — Egg Salamander | `bex` (26) | `BEX.PAK` | 35 | 20 | 7 | 558.8 KiB | 6 / 12 | 71 / 138 | `BOSSEX.OVL` (145 KiB) |

### Boss Sprite Pack (`BSPR.PAK`, `tools/ps1/pack_zone_spr.py --zone boss`)
34 BAC sprite sheets (HUD, Title Card, Boss NaviB health bar, `act__ac_fix_bosshelp`, Boss 7 3D FX, rings, Extra Boss `ex_fix_moji` / `itm_ring` / `ex_vs`) packed into 8/8 4bpp VRAM pages (`kPageX/Y[0..7]`), 30/120 CLUTs (rows `499..504`), and `48.5 KiB` resident metadata in `OverlaySlot`.

### Conflict-Free 1 MiB Boss VRAM Map
- `FB0` `(0..319, 0..239)`, `FB1` `(0..319, 256..495)`
- `BSPR.PAK` (8 pages): `(320,0), (384,0), (512,0), (576,0), (640,0), (704,0), (320,256), (384,256)`; CLUTs rows `499..504`
- `SON/BLZ.PAK` (2 pages): `(896..1023, 0..255)`; CLUT row `505`
- `B<N>.PAK` (12 disjoint pages): `(448,0), (768,0), (832,0)` + `(448..960, 256)`; CLUTs rows `506..511` (118 slots) + row `498` (20 slots) = 138 slots
- **Universal Hurt-Blink Flash CLUTs** on VRAM row `511`: slot 18 (`x=288`, pure white `0x7FFF`) and slot 19 (`x=304`, bright red-white `0x29FF`), switched dynamically by `boss_model_set_colors()`.

---

## 2. Architecture & Hardware Optimizations

1. **Zero Soft-Float / Zero Stdio Boss Code (`dreamcast/game/boss/*.c`)**:
   - Introduced `BOSS_PS1_HW` (`SRUSH_PS1 && !PS1SIM`) in `boss_internal.h` with integer Q12 `boss_mtx_fx()` / `boss_mtx_set_fx()`, `BossPs1Ops` vtable dispatch (so each `BOSS<N>.OVL` registers its own init/load/create/update/draw/shutdown hooks cleanly at `0x801C0000`), and arena/heap hooks.
   - Replaced all remaining float operations (`boss4.c` IEEE-754 decode + cubic easing, `boss6.c` integer `isqrt64`, `boss7.c` integer alpha/color lerp, `boss_final.c` integer `boss_camera_ps1_project`, `boss2.c` / `boss3.c` integer light/scale math) under `#ifdef SRUSH_PS1` so `--ps1sim` tests verify exact integer parity against the Dreamcast Oracle.
   - Dynamic arena allocation for `boss_effect.c` (`BEFF_MAX=20`, 16 B resident `.bss`) and `BossPs1Work` (`OverlaySlot`) plus a 48-slot palette free-list in `boss_ps1.cpp` (zero leak across infinite spawns).
   - Guarded resident-to-`ZONES.OVL` calls (`dec_shared_reset`, `mirage/carnival/altitude/crisis_reset`, `obj_player_check_gimmick`, `Player_UpdateUnderwater`) on boss acts (`act == 2`) in `obj_manager.c` since `BOSS<N>.OVL` occupies `0x801C0000`.
2. **Integer Q12 PS1 GTE 3D Boss Engine (`ps1/render/boss_ps1.{hh,cpp}`, `ps1/render/bossex_ps1.cpp`, `pm1PlayerDrawBoss`, `ps1ObjectsDrawBoss`)**:
   - Unified `kBossZScaleBits = 3` (`8` GTE units / DS px) across boss models, 3D arenas, effects, and 3D Sonic/Blaze (`pm1PlayerDrawBoss` with `-6` OT bucket bias to prevent large floor-quad Z-fighting on circular/flat arenas).
   - Dynamic `zScale` downshift down to `-16` so massive skyboxes (`scale = 0x1355b50` = `4949.7x`) pack cleanly into GTE `int16_t` matrices with homogeneous `(X/Z, Y/Z)` invariance.
   - Reused contiguous `58 KiB` built-in `s_arenaBuf` (`gpu_chain.cpp`) as `buf0` + `58 KiB` `buf1` from merged `Pack+Pool` (`796 KiB`) -> **`2 × 14,848`-word double-buffered OT** across all 9 bosses while preserving `50–216 KiB` for palettes/effects and `158 KiB` for Extra Boss `ZEXD` + `ExHeap` (`64 KiB` free-list).
   - Gate `G2` pacing (`ps1/demo.cpp`): 3D boss fights lock cleanly to **30/60 fps draw / 60/60 Hz logic** (2 `coreTick()` steps per 2-VBlank frame synchronized via live `psyqoFrameCounter`), eliminating 60↔30 judder while keeping normal acts at locked **60/60 fps** (`playz11dbg`: `194` lines, `1 VBlank`, `0` GPU tail).
3. **Full Boss Audio (`Z_Z1ES..Z_ZFES.SRB`, `Z_ZE.SRB` + XA Streams)**:
   - Trimmed `PoolArena` by `32 KiB` (`436 -> 404 KiB`), tripling C heap headroom so all boss `.SRB` banks load into SPU RAM (`301–326 KiB / 508 KiB`).
   - Fixed 1-based `MUSIC01..08.XA` mapping in `tools/ps1/mkdisc.sh` and `bgm_set_context("ze")` for Extra Boss, verifying live XA boss BGM + pinch tracks on all 9 bosses.

---

## 3. Stock `SCPH-101` DuckStation Verification Matrix

Every boss disc booted via retail `SCPH-101` BIOS in headless DuckStation (`tools/ps1/ds_boot.sh`) and was visually inspected:

| Target | Result | Pacing (Draw / Logic) | RAM | VRAM | SPU | Notes |
|---|---|---|---|---|---|---|
| Boss 1 (`playz13dbg` — Egg Hammer) | **PASS** | 30/60 fps, 60 Hz | 1553/2048K | 621/1024K | 325/508K | Forest arena, sky dome, Egg Hammer, Sonic, rings, HUD, XA BGM |
| Boss 2 (`playz23dbg` — Egg Turtle) | **PASS** | 30/60 fps, 60 Hz | 1543/2048K | 621/1024K | 320/508K | Translucent water + lily pads, circular stone arena, Egg Turtle, Sonic |
| Boss 3 (`playz33dbg` — Egg Scarab) | **PASS** | 30/60 fps, 60 Hz | 1547/2048K | 621/1024K | 323/508K | Egyptian temple, braziers, treasure pile, circular arena, Egg Scarab |
| Boss 4 (`playz43dbg` — Egg Libra) | **PASS** | 30/60 fps, 60 Hz | 1553/2048K | 621/1024K | 306/508K | Carnival circular arena, spinning seesaw, skyline, Egg Libra |
| Boss 5 (`playz53dbg` — Egg Fortress) | **PASS** | 30/60 fps, 60 Hz | 1552/2048K | 621/1024K | 324/508K | Sunset battleship deck, mast/cannons, Egg Fortress, Sonic, rings |
| Boss 6 (`playz63dbg` — Egg Eagle) | **PASS** | 30/60 fps, 60 Hz | 1576/2048K | 621/1024K | 324/508K | Cloud skybox, tilting carrier deck, Egg Eagle mecha, Sonic, rings |
| Boss 7 (`playz73dbg` — Sonic vs Blaze) | **PASS** | 29–30/60 fps, 60 Hz | 1574/2048K | 621/1024K | 301/508K | Dead Line space deck, Earth + Egg Pod, Sonic vs Blaze face-off |
| Final Boss (`playzf3dbg` — Egg King) | **PASS** | 26–30/60 fps, 60 Hz | 1626/2048K | 621/1024K | 326/508K | Colossal Egg King mecha, Final Zone platform, Sonic, rings, full HUD |
| Extra Boss (`playbexdbg` — Egg Salamander) | **PASS** | 30/60 fps, 60 Hz | 1601/2048K | 557/1024K | 323/508K | Pure 3D space flight, Super Sonic, meteors, Egg Salamander, `Z_ZE.SRB` |
| Normal Act Regression (`playz11dbg`) | **PASS** | **60/60 fps**, 60 Hz | 1857/2048K | 799/1024K | 323/508K | 194 lines, 1 VBlank, 0 GPU tail — zero regression |

---

## 4. Verification Gates
- `bash tools/ps1/host_tests.sh --ps1sim`: **15/15 suites ok, 0 failed** (all 9 boss Oracle tests pass)
- `python3 tools/ps1/floatcheck.py build/ps1/playz11dbg/srush.elf`: **0 soft-float helpers (PASS)**
- `python3 tools/ps1/ovlgraph.py build/ps1/playz11dbg/srush.elf --check`: **PASS**
- `python3 ../psxzam/tools/check_asm.py build/ps1/playz11dbg/srush.elf`: **0 COP2 violations (PASS)**
- `make -C ps1 dist`: **PASS** (clean release build, zero debug/test/perf symbols)
- `python3 tools/ps1/check_no_rom_data.py --staged --rom ../SonicRush_ROM`: **PASS**

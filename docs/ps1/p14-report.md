# P14 Report — Front-End Menus, 3D `TitleDemo`, 3D `ZoneMap`, Sound Test & 6 Languages (`MENUS.OVL`)

**Status:** DONE — Full Sonic Rush front-end (`dreamcast/game/menus/mn_*.c` + `dreamcast/game/save/save.c`) linked into evictable `MENUS.OVL` (`203–206 KiB ≤ 210 KiB`) at `0x801C0000`, running on stock PS1 (`2 MiB RAM`, `1 MiB VRAM`, `512 KiB SPU`, `2× CD`, `SCPH-101` retail NTSC BIOS) with direct PS1 OT + integer ortho 3D rendering, `MNDATA.PAK` / `MN3D.PAK` / `SYS.SRB` packs, all 6 EUR languages (`Ja/En/Fr/De/It/Es`), 127-entry Sound Test, live Menu ↔ Stage/Boss overlay swaps, **0 bytes** heap/VRAM/SPU drift across 20 consecutive cycles, **0** soft-float helpers, **0** COP1 instructions, **0** COP2 hazards, and full visual sign-off.

---

## 1. Pins & Build Environment

- **Port repo**: `ports/SonicRush-ps1` (branch `ps1`)
- **SDK**: `third_party/nugget-sonicrush` (`psyqo`, `mipsel-none-elf-gcc` `-march=r3000 -msoft-float`)
- **ROM**: EUR Sonic Rush (`rom_manifest.txt` verified; zero ROM assets committed)
- **Retail BIOS / Emulators**: `data/bios/SCPH101.BIN` on headless `duckstation-regtest`, plus stock `-2mb` headless PCSX-Redux (`-cli`) for multi-screen scripted pad tours.

---

## 2. Front-End Packs & Overlay Sizes

| Artifact | Size | Contents / Layout |
|---|---|---|
| `MENUS.OVL` (retail / dbg) | `203 KiB` / `206 KiB` (`≤ 210 KiB` target, `256 KiB` slot) | All 18 `dreamcast/game/menus/mn_*.c` + `save/save.c` + `ps1/render/mn_ps1.cpp` + `pm1MenuDrawOrtho` (`.text.menusovl`) |
| `MNDATA.PAK` (`tools/ps1/pack_menus.py`) | `10,196,992 B` (`9.72 MiB`) | `914` files, 6-sector (`12 KiB`) sorted FNV-1a TOC (`0` hash collisions): 386 `.mnbg` BGs, 146 menu BACs across all 6 EUR languages (`.pt4` untwiddled from PVR Morton to PS1 native linear 4bpp; 4 ARGB1555 TitleDemo pages quantized to `.pt8`), 7 `.ama`, `menudata.bin`, `font8.bin`, `sound_test.sld`, `navi/faces_{t,c}.bin` |
| `MN3D.PAK` (`tools/ps1/pack_menus.py`) | `356,352 B` (`~250 KiB` resident + `96 KiB` VRAM tail) | Sonic + Blaze `.pm1`, `DAN0/DVS0` (`son.dca` `{0,2,55,57}`), `DAN1/DVS1` (8 `menu.dca`), `DAN2/DVS2` (4 `menu_ex.dca`), 3 `MTPG` pages, 10 `MTPL` CLUTs |
| `SYS.SRB` / `SYS_A06.SRB` / `SYS_A07.SRB` | `259,216 B` / `149,296 B` / `148,624 B` | PS1 SPU ADPCM menu SE/voice banks streamed into `PS1_SPU_ZONE_BASE` (`0x39000..0x7D000`, `272 KiB` cap) alongside resident `CORE.SRB` (`165 KiB`) + `JINGLE.SRB` (`30 KiB`) → `427 / 508 KiB` SPU (84%) |
| `playmenu` full retail disc | `448,848,624 B` (`428.0 MiB` / `650 MiB` CD) | `117` files (`DATA/` subdirectory keeping ISO root `≤ 6` entries / 1 sector for retail `SCPH-101` BIOS): `MENUS.OVL`, `ZONES.OVL`, all 8 `BOSS*.OVL`, all stages `Z11..ZF3` + `B1..BEX`, stride-3 `M06.PAK` (`314 KiB`) + `BLZ.PAK` (`358 KiB`), all 12/12 `MUSIC01..12.XA` (`121` tracks), all 27 SPU `.SRB` banks |

---

## 3. Architecture Highlights

1. **Zero-Float Integer Front-End (`dreamcast/game/menus/*.c`)**:
   - Defined Q8 `typedef int32_t mn_num` (`MNF`, `MNI`, `MN_FX12_NUM`, `MN_NUM_MUL`, `MN_NUM_DIV`) under `#if defined(SRUSH_PS1) && defined(__mips__)`, keeping Dreamcast/host float builds untouched (`47/47 + 75/75 + 223/223` host menu tests passing under `-Wall -Wextra -Werror`).
   - Replaced `sqrtf`/`atan2f`/`sinf`/`cosf` with integer `isqrt64`, 65-entry `FX_Atan` LUT, and `dcp_sin`/`dcp_cos` (`TRIG.BIN`).
   - Preserved `g_save_image` (`8 KiB`) in resident `.bss` (`save.c`) so save state survives `MENUS.OVL ↔ ZONES.OVL / BOSS*.OVL` swaps.
2. **Conflict-Free 1 MiB Menu VRAM & Direct GP0 Upload (`ps1/render/mn_ps1.cpp`)**:
   - `FB0` `(0..319, 0..239)`, `FB1` `(0..319, 256..495)`
   - `CLUT` Band A under FB0 (`Y=240..255`): `MN3D.PAK` 3D character CLUTs (`Y=240`), 15 × 256-color BG/PT8 CLUTs (`Y=241..255`) — zero FB1 overlap.
   - `CLUT` Band B under FB1 (`Y=496..511`): 320 × 16-color 4bpp BAC CLUTs (`20 × 16`).
   - Dynamic 2D VRAM allocator across 19 TPages (`320..831 × 0..255` + `320..1023 × 256..511`), leaving `(832..1023, 0..255)` for `MN3D.PAK`'s 3 3D pages.
   - Direct polled `GP0(A0h)` CPU→VRAM upload + `GP0(01h)` texture-cache flush eliminates `psyqo` DMA2/ISR stalls during per-frame palette cycling (`TitleScreen` locked 60/60 fps).
   - On-demand off-screen BG eviction + `MNDATA.PAK` reload keeps `PlayerSelect` (10 preloaded BGs) within 19 TPages and `< 180 KiB` Menu Heap with zero OOMs.
3. **Unified OT 2D/3D Compositor & Fast Ortho 3D (`ps1/render/pm1.cpp`, `mn_ps1.cpp`)**:
   - Front-to-back OT walk (`16..1004`) assigns each `MNQ_3D` marker its own Z-sorting sub-band (`120–220` buckets), cleanly interleaving 3D Sonic/Blaze between 2D BGs and UI widgets in `TitleDemo`, `PlayerSelect`, and `ZoneMap`.
   - Pre-folding ortho screen projection `(kx, ky)` and OT depth scale `kz` into `pmvs[pi]` (reusing resident `s_palette[64][12]` with 0 stack bytes) eliminates all per-face 64-bit divisions and per-vertex 64-bit multiplies (`PlayerSelect` / `ZoneMap` jump from `37–41` → `58–60/60 fps`).
4. **Live 6-Language Support (`Ja/En/Fr/De/It/Es`) & 127-Entry Sound Test**:
   - Pressing `SELECT` on `TitleScreen` cycles all 6 EUR languages live (persisted across Menu ↔ Stage swaps via `s_menuLang` → `gGameLanguage` / `g_ui_game.language`).
   - Full `g_menu_hooks` bridge routes BGM (`MUSIC01..12.XA` + `Final_Roll`/`Extra_Roll`), SE (`SYS.SRB`), and voices (`SYS.SRB` / `SYS_A06.SRB` / `SYS_A07.SRB` / `Z_*.SRB`) directly to PS1 CD-XA and SPU.
5. **Retail `SCPH-101` ISO Root Sector Hygiene (`ps1/platform/cdread.cpp`, `tools/ps1/mkdisc.sh`)**:
   - Raised `kMaxFtbFiles` from `96` → `192` and added `DATA/` fallback lookup in `sr_ftbFind()`, allowing `playmenu` to keep only 6 entries in the root ISO directory (`≤ 1` sector) so retail `SCPH-101` BIOS locates `SYSTEM.CNF` in 1 seek.

---

## 4. Verification & Exit Gate Results

| Check | Command / Target | Result | Metrics / Notes |
|---|---|---|---|
| `MENUS.OVL` size (`≤ 210 KiB`) | `ls -lh build/ps1/playz11dbg/Overlay.menusovl` | **PASS** | `203–206 KiB` (`256 KiB` slot) |
| Zero soft-float helpers | `python3 tools/ps1/floatcheck.py` + `nm` ELF check | **PASS** | `0` soft-float helpers in `.text` and `.menusovl` |
| Zero COP1 instructions | `mipsel-none-elf-objdump -d -j .text -j .menusovl` | **PASS** | `COP1_COUNT=0` |
| Overlay graph check | `python3 tools/ps1/ovlgraph.py ... --check` | **PASS** | `.testovl 16 bytes at 801c0000` |
| COP2 hazard check | `make -C ps1 CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 DEBUG_OVERLAY=1 check` | **PASS** | `295,884` insns, `232` COP2 insns, `0` violations |
| Release disc gate | `make -C ps1 dist` | **PASS** | Clean build |
| Host Oracle (`--ps1sim`) | `tools/ps1/host_tests.sh --ps1sim` | **PASS** | `15/15` suites ok, `0` failed |
| Host Menu Suites | `make -C dreamcast/game/menus host-test` | **PASS** | `test_menus 47/47`, `test_flow 75/75`, `test_vs 223/223` (all 6 languages) |
| Retail `SCPH-101` Full Disc (`playmenu`) | `tools/ps1/ds_boot.sh --kind playmenu --frames 2750` | **PASS** | `117` files (`12/12` XA, `121` tracks), `dir seeks 1`, `pass 7f`, `fail 00`, `vblanks 1`, `guard 0`, `stack free 7448`, crisp Title Screen visually verified |
| Retail `SCPH-101` Debug Front-End (`playmenudbg`) | `tools/ps1/ds_boot.sh --kind playmenudbg --frames 2400` | **PASS** | `pass 7f`, `vblanks 1`, `RAM 1607/2048K` (21.5% free), `VRAM 800/1024K`, `SPU 427/508K` (`CORE+JINGLE+SYS`), `guard 0` |
| 20-Cycle Overlay Leak Soak (`menusoak`) | `tools/ps1/ds_boot.sh --kind menusoak --frames 28000` | **PASS** | `SRUSH soak DONE: cycles=20 drift=0 guard=0`; Menu Heap `32,952 == 32,952 B` (peak `103,728 B`, `fail=0`), SPU `437,104 == 437,104 B`, `stackFree=5352 B`, `vblanks 1` (`60/60 fps`) |
| Stage Regression (`playz11dbg`) | `tools/ps1/ds_boot.sh --kind playz11dbg --frames 1800` | **PASS** | `mod=1 obj=1 ui=1 aud=1 vcache=1`, `60/60 fps`, `vblanks 1`, `GPU tail 0`, `guard 0`, visually verified |
| Interactive Multi-Screen & 6-Language Visual Tour | `tools/ps1/headless.sh --kind playmenudbg` (`hl_tour1b..5`) | **PASS** | Visually verified: `SegaLogo`, 3D `TitleDemo` (Sonic + Blaze + affine RUSH), `TitleScreen`, `TitleMenu` (En/Fr/Ja), `PlayerSelect` (3D Sonic & Blaze + on-demand BG reload), 3D Island `ZoneMap` (Blaze route + Sol Emeralds + HUD), `MapPause`, `Options` (En/Fr), `Sound Test` cassette deck (`g_srXaStarts 2→3→4`, `g_srSndStarts 47`), and live `MENUS.OVL → ZONES.OVL` transition into Leaf Storm Act 1 (`mod=1 obj=1 ui=1 aud=1`) |

---

## 5. Cleanup & Next Phase

- Deleted all temporary headless captures (`build/ps1/*/ds`, `build/ps1/*/hl_*`) while retaining converted `.PAK`/`.SRB`/`.XA` caches and mastered `build/ps1/playmenu/game.{bin,cue}`.
- **Next open phase**: `P15` — Story Cutscenes, `TransformDemo`, Endings & Credits (`docs/ports/sonic-rush/execution/p15-cutscenes.md`).

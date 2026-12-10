# P15 Report — Story Cutscenes, TransformDemo, Endings & Staff Rolls (`CUTSCENE.OVL`)

**Status:** DONE (2026-12-09). The Dreamcast cutscene modules (`dreamcast/game/cutscene/cs_*.c`) run in
`CUTSCENE.OVL` on the stock PS1: talks (on stages, over the zone map), DemoScripts 0/1/4, PlayerDemo and
TransformDemo 3D scenes through the boss runtime's GTE path, Ending, ExtraEnding, both staff rolls and
PostStaffRoll. Checked on the windowless SCPH-101 DuckStation (`tools/ps1/ds_play.sh`) with frame captures.
Brief: `docs/ports/sonic-rush/execution/p15-cutscenes.md` (decisions D15-1 … D15-17).

---

## 1. What runs, and how it is reached

| Scene | Started by | After it | Checked |
|---|---|---|---|
| DemoScript 0 (TransformDemo + PlayerDemo + talk) | a story boss act (`Game_StartStoryStage`), `core.cpp` | the boss act | `story=6,2,0`: TR0 → PD33 (talk 8, 26 pages) → z73 boss at 30 / 60 |
| DemoScript 1 (after-boss) | the boss act's results (`UI_EXIT_NEXT_ACT`, D15-9) | menus, zone map | PD07 (12 commands, captions, voices), save written |
| DemoScript 4 | the menus (`MENU_REQ_UNAVAILABLE "DemoScript4"`) | zone map (progress 24) | PD35, zone map, act select (ZONE 7) |
| Zone-map talk (D15-2) | the zone map's talk step (`"TalkMap"`) | zone map resumed at the next step | held map frame at (448,256) behind the talk, map resumes |
| Ending (Sonic) | the menus (`"Ending"`), zone 7 | StaffRoll → PostStaffRoll talk 0x37 → logo / title | pictures + captions, credits, "Thank you for playing", Eggman's talk, SEGA / Sonic Team logos, title |
| ExtraEnding | the menus (`"ExtraEnding"`), zone 8 | ExtraStaffRoll → PostStaffRoll | PD42 (494 KiB pack) + talk 56 (22 pages), the extra staff roll with its pictures |

Test aids (debug / test discs only, `SRDEBUG.TXT`): `story=zone,act,char` (a story stage without the menus, as
the zone map leaves it), `cutscene=kind,id,char` (any cutscene at boot; kinds 6 / 7 run as the menus start the
endings), `autopress=N` (Cross for 4 frames every N: talks and menus on an emulator with no pad), `autoclear=N`.

## 2. Architecture

- **Overlay and heap** (D15-1): `CUTSCENE.OVL` (197 KiB debug) in the 256 KiB slot with the stage / menus torn
  down; the cutscene heap is the merged Pack + Pool arena (729 KiB). The slot's tail past the overlay holds the
  boss runtime's work block (30,072 B), asserted at link time (`heapcap.ld`, RV-75).
- **3D** (D15-6, D15-10): one boss-format RPAK per PlayerDemo scene / TransformDemo in `CS3D.BIN`
  (`pack_cs3d.py`), resident sections at the top of the heap, `MTPG` / `MTPL` streamed into the reserved pages.
  Chain modes: the doubled heap arena when 14,848 words fit, else the 58 KiB built-in pair single-buffered
  (TR0, PD42_0).
- **2D** (D15-3/4): CSI1 pictures as 8 bpp VRAM textures with a 256-entry CLUT; staff-roll credit maps CSR4
  (4 bpp rows); sprite pages `.pt4` / `.pt8`. A 2D-only cutscene's VRAM allocator spans x 320..1023 (D15-15).
- **Talk over the zone map** (D15-2, decided): full screen over a held copy of the map's last frame (GP0 80h to
  (448,256)), then `menus_zonemap_resume` re-enters the map at the step after the talk.
- **Music** (D15-7): STRM tracks (`Final_Roll`, `Extra_Roll`, `extra_end`, scene BGM) are XA through MUSIC.TBL;
  SE / voices from the `sys_aNN` banks, read through a CD scratch borrowed from the cutscene heap when the slot is
  full (`cdScratch`).

## 3. Fixes made while finishing the phase (ledger `docs/ps1/review-2026-12.md`)

| Row | Fix |
|---|---|
| RV-70 | A chain-arena switch mid-frame left linked prims in the old arena (DuckStation hang in the transform / at the boss): `chainBegin()` after every switch |
| RV-71 | Run-time VRAM uploads wait for the chain's DMA2 (`sr::gpuUploadVram`) |
| RV-72 | `TRIG.BIN` copied for the cutscene (the pointer went into the reset Pack arena) |
| RV-73 | Menu BG pixels streamed into VRAM, atlas pages uploaded one at a time: the act select fits |
| RV-74 | 3D pack + reserved VRAM released before a staff roll; staff-roll pictures streamed; wider 2D area |
| RV-75 | PS1 quad list 160 (max measured 19): overlay 226 → 197 KiB, link assert for the work block |
| RV-76 | Debug / test crash report (`SRUSH CRASH`), chain stall report + list validator (`SRUSH GPU stall`) |
| RV-06 | Cutscene requests from the menus served (VS stage stays with P17) |

## 4. Verification

| Check | Command | Result |
|---|---|---|
| Story route | `SRDEBUG="story=6,2,0 autoclear=300 autopress=90" tools/ps1/ds_play.sh --kind playmenudbg --frames 27000` | PASS: TR0 → PD33 + talk → z73 boss (30/60) → results → script 1 (PD07) → zone map → DemoScript4 (PD35) → zone map → act select → act 1; 0 OOM, 0 stall, 0 crash |
| Sonic ending | `SRDEBUG="cutscene=6,0,0"` 18,400 frames | PASS: Ending pictures / captions, StaffRoll, PostStaffRoll talk 0x37, logos, title |
| Extra ending | `SRDEBUG="cutscene=7,0,0"` 45,000 frames | PASS (§5) |
| COP2 hazards | `make -C ps1 CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 DEBUG_OVERLAY=1 check` | PASS: 332,986 insns, 219 COP2, 0 violations |
| Soft-float | `python3 tools/ps1/floatcheck.py` | PASS: 0 helpers |
| Overlays | `ovlgraph` | PASS: `.cutsceneovl` 197 KiB, `.menusovl` 207 KiB |
| Release disc | `make -C ps1 dist` | PASS: `game.bin` 525,396,816 B; no debug strings (`GPU stall`, `SRUSH CRASH`, `autopress`, heap / VRAM dumps) in the release ELF |
| Host suites | `tools/ps1/host_tests.sh --ps1sim` | PASS: 15 / 15 |
| Cutscene / menus host tests | `make -C dreamcast/game/cutscene host-test`, `make -C dreamcast/game/menus host-test` | PASS: 2684 / 2684, 223 / 223 |
| Menus leak soak | `tools/ps1/ds_boot.sh --kind menusoak --frames 31000` | PASS: `cycles=20 drift=0 guard=0`, heap 32,952 = base, peak 54,600, `fail=0`, SPU 437,104 = base. Streamed BGs read the whole file in one read when the heap has room (8-sector chunks had halved the cycles that fit in 28,000 frames) |

## 5. Extra ending result

`SRDEBUG="cutscene=7,0,0"`, 45,000 frames on SCPH-101 DuckStation: PD42_0 (494 KiB pack, chain single 58 KiB)
and PD42_1 (104 KiB, chain doubled), talk 56, `3D pack released`, the extra staff roll's four pictures with the
credits, "Congratulations!" / "Thank you for playing", PostStaffRoll, then the SEGA logo and the title; the
attract demo starts after it. The overlay reported `end after 26577 frames, heap peak 700 KiB fails 0, VRAM
fails 0 CLUT fails 0, quads max 26`; the staff roll runs 60 / 60. Before the fixes the same run lost pictures 1–3
(`heap full`) and then failed every frame from picture 3 on (`VRAM full (128x192)`: 14 rectangles in x 320..831,
the boss pages' 192 columns unused).

## 6. Passed on

- **Speed** (P12b / P18): the transform runs 30–40 fps, PD42 34–35 fps, PD22 about 15 fps; the boss at 30 / 60.
- **Boss talks** (D15-2): the talks of Boss 7 / Boss F are deferred to P12b (they need the talk next to those
  overlays).
- The ExtraEnding / Ending loads take 2 s (120 vblanks) and 14 s (854 vblanks) before the first picture (P18
  load-time pass, RV-36).
- The three full-story autopilot runs of the brief's WP3 (`AUTOMAP=s/b/x`) need the P16 save path and a route
  driver; they move to P18's regression adapter (RV-14).

## 7. Cleanup

Scratch captures and logs of the runs deleted (scratchpad only); no `build/` output kept beyond the release disc
and the caches.

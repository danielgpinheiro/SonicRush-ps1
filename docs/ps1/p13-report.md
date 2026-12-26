# P13 Report — Special Stages

**Status:** DONE (2026-12-22) in the emulators; not tried on a console, and nobody has listened to it yet. All seven
Chaos Emerald stages play at 60 pictures a second, a boost on a special ring in an act leads to them and back, and the
emerald reaches the save. Gate G3: passed by the user on 2026-12-26 with a lower memory margin (§6).
Brief: `docs/ports/sonic-rush/execution/p13-special-stages.md`.

## 1. What is in it

- The Dreamcast's `dreamcast/game/special/*.c`, linked as they are apart from integer versions of the float parts
  (`SRUSH_PS1`), each equal to the original in the host tests.
- The half-pipe with its seven skies, all the objects, 3D Sonic, tricks, checkpoint, goal, results, controls and pause
  cards. Trick targets and cards show the PlayStation's buttons.
- **The way in and out**: the special ring (Sonic, Story Mode) → white-out → stage → the same act. Position, rings,
  extra-life count, tension, shield, water flag, clock, score, lives, broken objects and taken rings come back; there is
  no title card. The emerald is stored with the lives when the act ends or is quit.

## 2. How it is built

| Part | Where |
|---|---|
| Stage code and renderer | `SPECIAL.OVL` (145 KiB): `ps1/render/sp_ps1.cpp` (command list), `sp3d_ps1.cpp` (GTE), `sp_limb.S` |
| Data | `tools/ps1/pack_special.py`, `sp_bank.py`, `sp_matbake.c`, `sp_padart.py`: pipe cut into short limbs, seams closed offline |
| Round trip | `ps1/game/core.cpp` (`enterSpecialFromStage`, `returnToStage`); the act's object and ring lists (4–13 KiB) wait in a strip at the end of the pool (`arenaKeepTop`) that the returning act uses in place |

The brief proposed adapting `RSDKv4-ps1`'s half-pipe assembly. That one draws a flat-coloured strip; Sonic Rush's pipe
is textured limbs with moving materials, so the port has its own limb loop.

## 3. Speed (DuckStation SCPH-101, debug build with its overlay, autopilot)

| Stage | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|
| Frames at 1 vblank | 99.52 % | 99.67 % | 99.58 % | 99.89 % | 99.58 % | 99.47 % | 99.54 % |

Gate: 99.0 %. The slow frames take two vblanks and sit in the densest mine fields. The simulation never skips a tick.
Loading takes about 560 vblanks (9 s) each way.

## 4. Memory

The stage's own heap peaks at 659 of 731–747 KiB, no request refused, no packet dropped.

## 5. Checks

| Check | Result |
|---|---|
| Console against host, every 64 ticks | equal in all 7 stages: ring quota 0 and 1 between them, cleared and failed runs |
| PCSX-Redux `-2mb` | stage 1, first 32 sums equal; the other stages ran on DuckStation only |
| Round trips | z11 (through the real ring), z41, z61, z71, z72: objects and sound back |
| z41 → stage 4 → act cleared → z42 | emerald 4 in the save (`08`) |
| Every act, both characters; bosses 1–7, final, extra | loaded with objects and sound, nothing refused |
| Host suites | sim 15 / 15, special 124 / 124, menus 223 / 223, cutscene 2,684 / 2,684, computer player 24 / 24, unit tests OK |
| Memory card test, menus soak | 19 / 19; 10 cycles with no drift |
| Static gates | COP2 0 violations, soft-float 0, overlay graph PASS, `dist` built |

The brief's `z71 → ss_6` is wrong: the ring leads to the zone's own stage (z61 → 6, z71 → 7), as on the Dreamcast.

## 6. Gate G3

**Passed 2026-12-26 (the user's decision).** The 10 % memory target (205 KiB free) is **not** met and is accepted as it is: 24 of the 28
act runs and every Battle Play race have less, the tightest act 63 KiB (`z61/blz`), the tightest race 28 KiB (`cpu61`), debug build.
In the tests no request for memory was refused and the use does not grow in play. Speed at that date: acts 59.7 to 60.0, bosses about 30,
Special Stages 59.4 to 60.0 (`p19-report.md`). Not tried on a console. The table is the state on 2026-12-22.

| Asked | State |
|---|---|
| 14 acts, 9 bosses, 7 Special Stages playable on 2 MiB | yes, in the emulators |
| Console equal to the host | yes for the Special Stages, the acts (P08–P11) and Battle Play |
| Target frame rate | Special Stages yes; bosses 20–38 fps, the ring's swirl in an act about 56 (P19) |
| Peak RAM under 1,843 KiB | **no**: acts and bosses reach about 1,990 KiB in the debug build |

## 7. Found and fixed on the way

- **RV-86**: sound banks were dropped without a word when the resident heap was too small. Release: the menus had no
  effects. Debug: the acts and the extra boss too. The banks now use the scene's own room, and a refusal is printed.

## 8. Open

- Listening to the stage's music and effects; a console run.
- P19: the ring's swirl in an act; resident memory (19 KiB of heap left in the release build).

## 9. Test aids

`SRDEBUG`: `special=0..6,quota,autopilot` (a stage at boot; 9 = only the options, for one entered from an act),
`ssring=N` (to the act's special ring at stage frame N, and boost), `ssat=N` (straight in), `prof=1/2/3` (sampled profile
/ line counts and checksums / speed only). Host side: `make -C dreamcast/game/special replay`, then
`build/dreamcast/special/host/sp_replay build/dreamcast/special STAGE QUOTA`.

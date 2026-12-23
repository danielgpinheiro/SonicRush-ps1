# P18 Report — Problems the User Reports

**Status:** OPEN, the list grows (first round 2026-12-22). In the emulators; not tried on a console.
Brief: `docs/ports/sonic-rush/execution/p18-user-reports.md`. Ledger: RV-87 to RV-99 in `review-2026-12.md`.

## Round 1 (2026-12-22)

| Report | Fix | Check |
|---|---|---|
| R1 no music | static table in `sound/bgm.c`, failures printed | `SRUSH bgm: 121 streams, 0 refused` in every run; `test_bgm_table.py` |
| R2 Special Stage stops on a blank screen | `sampleDani` (`ps1/render/boss_ps1.cpp`) reads the compact animation form | PCSX-Redux with Debug on: 0 bad reads and no pause (5,045 bad reads in one run before); Sonic runs, before he stood stiff; all 14 acts enter their stage; `test_dani_compact.py` fails on the old reader |
| R3 lines in the slides before the title | `mn_project` clips with the whole picture's size; quads split at pages | 0 rows off a pure slide (22–45 before); `test_menu_quads.py` |
| R4 unreadable text | PS1 layouts at one DS pixel a pixel | Options, Difficulty and the main menu seen in PCSX-Redux; the other screens as host pictures; menus 47 / 47, flow 75 / 75, vs 223 / 223 |
| R5 green at the top of act 1 | `drawBg` in `ps1/render/stage.cpp` | looked at in the 14 acts of zones 1–7 |

Why R2 was missed in P13: the host comparison covers the game's logic, not the pose, and the test runs had the debugger
off, where the bad reads give a value and go on. The emulator's log had the lines; nothing looked for them.

Test aids: a debug build that crashes, or finishes no frame for 45 s, shows a blue box of eight-digit words (cause or
`FFFFFFFF` for a hang, address, bad address, return address, stack, v0, frame). `SRDEBUG="crash=N"` / `crash=Nh` try it.

Gates: unit tests 26 / 26; host suites 15 / 15, also as ps1sim; card test 19 / 19; menus soak 20 cycles, drift 0; COP2 hazards 0,
soft-float 0, overlay graph PASS; `dist` built. Music: 45 s without a gap in z11 with Sonic standing (captured sound), title
and menus too. Both boxes seen in PCSX-Redux (a crash and a hang). The licensed disc `d8b83459` boots on SCPH-101
(PCSX-Redux) and plays z11 with 0 bad reads. Neither emulator traps a misaligned access by default: only a console would.

Open: Battle Play's character select is drawn at 0.625; the button legends of the menus show the DS letters.

## Round 2 (2026-12-22 / 23): R6 to R13

Causes and fixes: ledger RV-92 to RV-98. What was measured, on DuckStation SCPH-101 or PCSX-Redux, never on a console:

- **Menu music (R6)**: a captured minute of the main menu has no silent half second.
- **Voices (R12)**: the same run with and without the voice call differs only at "Go!" and at the results' rank stamp.
- **Loads (R9)**, vertical blanks waiting for the disc in story zone 1: before the dialogue 426 → 215, before the boss
  617 → 385, none between the dialogue's pages. A new CD command costs about 11 vertical blanks whatever its size, so a
  transfer is one command (`sr_cdStream`: a ring buffer whose sectors are used while the next arrive). Dialogue files
  exist per conversation and language, so `CS.PAK` grew from 39 to 63 MB. A load is still silent: the music comes from
  the same drive.
- **Effects (R8, R13), trail (R10), HUD (R11), clipping (R7)**: pictures.
- The resident image was at its limit (`heapcap.ld`): the sound log left the normal builds and functions that run once a
  load are built for size (`SR_COLD`).

Gates: unit tests 32, host suites 15 + 15 (`--ps1sim`), `check_asm` 0, `floatcheck`, `ovlgraph`, menus soak of 31,000
frames, card test 19 / 19, `make dist`; a Special Stage, a boss, Battle Play and a Japanese dialogue looked at.

## Round 3 (2026-12-23): R14

The results music stopped early (RV-99). DuckStation SCPH-101 capture of act 1: the music now plays from the results'
start to its last note (6.9 s, into the total's roll), the rank and the voice come 3 s later, as the game's own frame counts
place them. Before, 2.5 s were heard. The same clock timed every track, so loops are now on time too.

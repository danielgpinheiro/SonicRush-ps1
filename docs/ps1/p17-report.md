# P17 Report — Battle Play (Split Screen and Vs CPU)

**Status:** DONE (2026-12-22) in the emulators; not tried on a console. Two players race on one screen with two
controllers, or one player races the computer, on all fourteen acts. The simulation runs at 60 Hz; the picture runs at
30 a second with short dips (§4). The brief's 15 % RAM reserve is **not** met (§3).
Brief: `docs/ports/sonic-rush/execution/p17-battle-play.md` (decisions D17-1 … D17-7).

## 1. What is in it

- **Flow**: title → BATTLE PLAY → TWO PLAYERS / ONE PLAYER → character select → act select → race → WIN / LOSE / DRAW →
  TRY AGAIN / CHANGE CHARACTER/ACT / QUIT. The two players are always different characters, as in the DS game.
- **Screen**: two 320×112 views with a 16-line bar in the player colours between them ("CPU" at its right against the
  computer). Each view has its own camera, water level, gauge, rings, clock and place. A view shows 112 of the DS
  screen's 192 lines, so its window follows the player up and down.
- **Rules**: the Dreamcast's `vs/vs.c` and `vs/vs_cpu.c`, linked as they are apart from a faster path search with the
  same result. Slow, confuse, drain and warp items show their marker over the player they hit.
- **Pause**: either controller opens it and that one drives it.
- **Controllers**: with one connected, the two-player character select says so in the game's six languages.
- **Vibration**: player 1's pad only.

## 2. How it is built

| Part | Where |
|---|---|
| Race adapter (contexts, tick order, views, bar) | `ps1/game/vs_ps1.cpp`, at the end of `ZONES.OVL`; read only for a race |
| Ordering tables, view packets, packet replay | `ps1/gpu_chain.cpp` (`chainView*`, `chainReplay`) |
| Both characters, their balls, shields and one animation set | `BATTLE.PAK` (the ROM's `son_easy` / `blz_easy`) |
| Sprites of a race | `V<zone>SPR.PAK` (no story screens) |
| The computer's 28 lines | `Z<act>_<character>.RTP`, 9–53 KB each, from `tools/ps1/pack_vsroute.py` |

Player, gimmick, boss and menu vertices went from 20 to 12 bytes. No second sound bank: the two characters' stage banks
hold the same samples (RV-64).

## 3. Memory

Room left during a race, all pools together: 30 KiB (z61) to 185 KiB (z22); 63 KiB or more elsewhere. No allocation
was refused and no packet dropped in any race. That is 1.5–9 % of 2 MiB, not the 15 % the brief asked for.

## 4. Speed (DuckStation SCPH-101, debug build with the overlay)

One picture has 526 lines. Pictures a second, counted per second of a race:

| Race | Median | Seconds at 29 or more | Lowest second |
|---|---|---|---|
| Two pads, both running (14 acts, 28 s each) | 29–30 | 67–100 % | 25 |
| Vs CPU, player 1 standing (28 races, up to 235 s) | 30 | 81–100 % | 13 (z61), 14 (z22), 15 (z71) |

When a picture is late the game slows down for that moment; nothing is skipped. Two player models cost about 200 lines
and the two simulation ticks 95–290. Open as RV-85.

## 5. Checks

| Check | Result |
|---|---|
| 28 Vs CPU races against the host simulation (`tools/ps1/vs_parity.py`, every 60 ticks: clock, positions, rings, random number) | 28 / 28 the same, up to tick 14,460. 7 reached the goal in the time recorded; in the other 21 the computer had not finished, on the host either |
| 14 acts with both players driven by the computer | 13 the same to tick 1,800; z61 has no room for the second line, a test-only case |
| 14 two-pad races on DuckStation | no crash, 0 packets dropped |
| Pause by either pad, resume, quit, results, TRY AGAIN page | seen |
| Item attacks (`SRDEBUG vsitem=N`) | markers and warp seen |
| PCSX-Redux `-2mb` | 7 Vs CPU races, one per zone, equal to the host to about tick 4,500; two-pad play and the menus were only run on DuckStation |
| Single player's draw lists against the build before P17 | 11 acts: 501 of 501 points the same. Bosses 1–7: 3,067 of 3,068 the same, the one other being the fixed pose of §6. Final and extra boss not compared |
| Menus soak, memory card test | 20 cycles with no drift; 19 / 19 |
| Host suites | sim 15 / 15, menus 223 / 223, cutscene 2,684 / 2,684, computer player 24 / 24, unit tests OK |
| Static gates | COP2 0 violations, soft-float 0, overlay graph PASS, `dist` built |

The computer often does not finish: a rival that moves or an upset can throw it off its line for good. The Dreamcast's
own full-size lines do the same (7 to 17 of 28 finished on the host).

## 6. Found and fixed on the way

- **RV-82**: Dead Line's players were created before the split line was known and started facing the wrong way.
- **RV-84**: the act select and results pages lost their background and part of the right-hand character: two uncropped
  models overflow the 7,424-word drawing list, silently. The menus now use the bosses' 14,848 words a frame, and a debug
  build prints "packets did not fit".
- A half-blended pose stayed for two pictures after an animation change (one place in boss 1).

## 7. Open

- RV-85 (dips under 30), RV-81 (backdrop seam in zones 2 and 7), RV-83 (after-image): P17b / P18.
- Never tried on a console.

## 8. Test aids

`SRDEBUG`: `vs=zone,act,c1,c2,cpu` (0 two pads, 1 Vs CPU, 2 both computer), `vslog=N`, `vsitem=N`, `prof=1` (sampled
profile, `tools/ps1/prof.py`). `tools/ps1/ds_play.sh --pad2` connects a second pad; script lines may name the pad
(`frame:2:Cross:1`).

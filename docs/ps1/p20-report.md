# Sonic Rush PS1 — P20: regression suite, console qualification, release

Status: active
Scope: sonic-rush

Brief: `docs/ports/sonic-rush/execution/p20-regression-and-release.md` (workspace). User, 2026-12-29: "Go to p20 and reg 171".

## 1. REG-171: the Special Stages while they are played

The test's limit: at least 58 pictures in the worst second of each stage, at the console's own speed, 80 s of play.

| Stage | Worst second before | Now | Late pictures before | Now |
|---|---|---|---|---|
| 1 | 49 | 58 | 24 | 2 |
| 5 | 56 | 60 | 14 | 0 |
| 6 | 51 | 60 | 60 | 0 |
| 7 | 55 | 60 | 31 | 0 |

Stages 2, 3 and 4 were fast enough and still are. **Stage 1 has no margin:** its worst second is exactly the limit.

What was slow: some 90 rings and objects a picture, each through many small routines, and routines called in turn that
lay on the same lines of the 4 KiB instruction cache. What changed is in the entry REG-171 of `REGRESSIONS.md`.
Nothing on the screen changed: with the old and the new program side by side, some 34,900 draw lists and 840 screenshots of the
seven stages are the same.

The host tests of the Special Stages pass in both builds (124 of 124 each).

## 2. The brief's layers, and what covers them

The tests are the port's own (`tools/ps1/regress.py`), not scenarios in the workspace. 265 tests.

| Layer | Covered by | State |
|---|---|---|
| L0 static | `test_reg_build`, `test_rom_tools` | done |
| L1 host | the host suites, also with the sanitizers, and the oracle's 28 acts, in `full` | done |
| L2 console logic | a Battle Play race against the host simulation | in part: acts, bosses and Special Stages are not compared with the host by a test |
| L3 pictures | tests that compare two runs, or look for a named fault in a picture | another way: no stored reference pictures (they would be pictures of the game, and need the user's eye first) |
| L4 flow | the stories, endings, demos, menus, Battle Play, saves | done |
| L5 resources | 20 rounds of the menus, reserves of every act and race, `tools/ps1/soak.py` (new) | done |
| L6 speed | acts, bosses, races, Special Stages, menus against fixed limits | done |
| L7 faults | failed CD reads, a missing file, card cases, PCSX-Redux, no controller (new), a console of 50 Hz (new) | a controller pulled out while playing is by hand: the emulator without a window cannot do it |
| L8 builder | the disc from a clean copy of the repository | see 4 |

## 3. Consoles

- **50 Hz:** the program asks for the 60 Hz picture on every console, so a European one runs at full speed. The brief
  asked for a 50 Hz mode and a switch in Options. Not made: the game counts 60 steps a second, so 50 pictures would mean
  slower play or left-out pictures, which the port's rules forbid. `test_console_of_europe` runs an act on an emulated European
console: the same number of game steps a picture, and a picture. The emulator had the American BIOS for it (there is no
European one here), so the start of a European console is not tested.
- **By hand on a console:** `hardware-checklist.md`, 15 items, all "not run". The only console run so far (2026-12-29)
  found REG-179 to REG-181; their fixes have not been on a console yet.
- **The long run:** 95 minutes of the console's time at the title and its demos on DuckStation with the SCPH-101 BIOS: 74 demos,
  nothing refused or dropped, the memory peak and the free stack the same in both halves.

## 4. Release

Owners build the disc themselves with `tools/ps1/build_disc.sh` (`build.md`), as with Sonic R. That covers what the
brief wanted from a separate builder: from a clean clone and the ROM it makes the disc in
11 minutes, and every file of the game is the same, byte for byte, as in the disc made here.
A separate `Sonic-Rush-PS1-ISO-Builder` with a finished program inside was not made; it is the user's choice.

## 5. Open

- The console: `hardware-checklist.md`. Until then "console quality" is not shown.
- The bug list still has five open entries, all about speed or loading, and one unclear: REG-091 (loading times),
  REG-119 and REG-120 (1 to 7 late pictures in 45 s of an act), REG-121 (bosses at 30), REG-122 (Battle Play's worst
  seconds at 21.6 to 30) and REG-108 (a boss demo against the DS). Their tests hold today's numbers.
- L2 as above. No automatic check reads the texts of the menus in six languages.
- The workspace runner (`tests/run.py --port sonicrush`) has an adapter written by another session, not committed.

## 6. Checks

On `819f2eb2`: full suite 269 passed, 0 failed, 1 NOT RUN (`test_REG_092_pcsx_redux`: another session held PCSX-Redux);
that test was run alone afterwards and passed. No known failures left. `prove.py REG_171`: with the old order of the code
stage 1 falls to 57 and the test fails with its own message; without it, it passes. No test and no stored number was
relaxed. REG-171's test was marked as a known failure and is now an ordinary test with the same limit.

# P19 Report — Performance and Stage Rendering (whole game)

**Status:** DONE 2026-12-26, with targets that are not met (below). In the emulator (DuckStation, SCPH-101, `playmenudbg`); not tried on a console.
Brief: `docs/ports/sonic-rush/execution/p19-performance.md`.

"Now" is commit `6e44ea9e` (drawing code of `48281847`), every scene measured with `tools/ps1/perf_sweep.py` at real speed.
"Before" is the program before P19. A line is 63.56 µs: 263 lines are one picture at 60 fps, 526 at 30 fps. Late = a picture
that missed its time. All of it with the debug counters on the screen; the release build was not measured.

The restart after a lost life now takes 37 to 56 vertical blanks behind a black screen; it took over 60. The sweep left out
only waits over 60, so it began to count restarts as play. It now leaves out waits of 20 blanks or more and counts them
(`waits` in the JSON); the slowest picture of play takes 4. "Before" and "now" are both without them.

## Targets

| Target | State |
|---|---|
| Acts 60 fps | nearly: 59.7 to 60.0; 9 of 28 rows without a late picture, the others 1 to 13 in about 45 s |
| Bosses 30 fps | met on average: 29.9 to 30.0, before 16.2 to 24.5. "None late" is not met: 0 to 17 late pictures a fight |
| Bosses p99 <= 470 lines | not met: 490 to 574; only `extra` (445) |
| Battle Play 30 pictures in every second | not met: 27.1 to 30.0; only `pads52` and `pads71` hold every second |
| Special Stages 60 fps | nearly: stages 2, 3 and 4 hold 60.0; the others 59.4 to 59.8, worst seconds 49 to 57 (REG-171) |
| Menus 60 fps | nearly: 59.1; Battle Play's character select 44, then 60 with lighter figures (2026-12-26, after this phase: REG-164) |
| 3D cutscenes 30 fps | met on average: 31.6 to 38.2; `transform` has seconds of 27.5 |
| GPU rest at most 1 line, no dropped primitives | met in every row |
| Shorter loads | met: Leaf Storm 1 waits 776 -> 509 vertical blanks for the disc, Mirage Road 1 841 -> 587; an act starts about 4 s earlier |
| 10 % of RAM (205 KiB) free | not met: see "Memory" |
| Rendering list (WP7) | done before P19, in the open-bugs pass; every scene looked at again at the end |

## Before and now

Acts:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| z11/son | 56.9 | 59.9 | 58.0 | 202 / 277 / 313 | 4 |
| z11/blz | 55.3 | 60.0 | 59.0 | 226 / 272 / 301 | 1 |
| z12/son | 50.3 | 59.9 | 58.0 | 215 / 278 / 358 | 7 |
| z12/blz | 52.1 | 59.9 | 57.0 | 230 / 278 / 364 | 6 |
| z21/son | 56.8 | 59.9 | 57.0 | 211 / 300 / 373 | 7 |
| z21/blz | 51.9 | 59.9 | 57.0 | 218 / 291 / 360 | 6 |
| z22/son | 55.8 | 59.9 | 56.0 | 201 / 290 / 339 | 7 |
| z22/blz | 55.2 | 59.8 | 58.0 | 236 / 285 / 357 | 8 |
| z31/son | 58.4 | 60.0 | 59.0 | 218 / 288 / 381 | 2 |
| z31/blz | 57.0 | 59.8 | 59.0 | 207 / 296 / 393 | 8 |
| z32/son | 56.5 | 60.0 | 59.0 | 213 / 268 / 312 | 1 |
| z32/blz | 53.7 | 60.0 | 60.0 | 204 / 289 / 330 | 0 |
| z41/son | 59.8 | 60.0 | 60.0 | 178 / 235 / 330 | 0 |
| z41/blz | 59.0 | 60.0 | 59.0 | 195 / 269 / 362 | 2 |
| z42/son | 59.8 | 60.0 | 60.0 | 190 / 271 / 334 | 0 |
| z42/blz | 56.5 | 60.0 | 60.0 | 212 / 265 / 335 | 0 |
| z51/son | 58.3 | 60.0 | 59.0 | 216 / 274 / 330 | 2 |
| z51/blz | 57.0 | 60.0 | 58.0 | 227 / 278 / 340 | 2 |
| z52/son | 59.5 | 60.0 | 58.0 | 209 / 275 / 325 | 2 |
| z52/blz | 57.5 | 59.7 | 56.0 | 231 / 284 / 459 | 13 |
| z61/son | 59.7 | 60.0 | 60.0 | 183 / 232 / 282 | 0 |
| z61/blz | 59.3 | 60.0 | 59.0 | 190 / 253 / 316 | 1 |
| z62/son | 58.1 | 59.9 | 57.0 | 194 / 283 / 301 | 5 |
| z62/blz | 57.4 | 59.8 | 57.0 | 189 / 282 / 310 | 11 |
| z71/son | 59.7 | 60.0 | 60.0 | 187 / 246 / 320 | 0 |
| z71/blz | 58.9 | 60.0 | 60.0 | 195 / 247 / 331 | 0 |
| z72/son | 60.0 | 60.0 | 60.0 | 182 / 292 / 347 | 0 |
| z72/blz | 59.1 | 60.0 | 60.0 | 186 / 306 / 386 | 0 |

Bosses:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| z13/son | 23.9 | 30.0 | 30.0 | 395 / 490 / 519 | 0 |
| z13/blz | 24.5 | 30.0 | 30.0 | 397 / 503 / 533 | 0 |
| z23/son | 16.2 | 30.0 | 29.5 | 499 / 555 / 572 | 4 |
| z23/blz | 16.2 | 30.0 | 29.0 | 495 / 566 / 578 | 7 |
| z33/son | 20.2 | 30.0 | 29.5 | 476 / 566 / 580 | 3 |
| z33/blz | 20.3 | 30.0 | 29.5 | 473 / 572 / 590 | 3 |
| z43/son | 19.5 | 30.0 | 29.0 | 463 / 545 / 608 | 5 |
| z43/blz | not measured | 30.0 | 29.5 | 460 / 544 / 613 | 4 |
| z53/son | 21.4 | 29.9 | 28.0 | 459 / 562 / 591 | 17 |
| z53/blz | 21.6 | 29.9 | 28.1 | 464 / 567 / 595 | 17 |
| z63/son | 22.0 | 30.0 | 29.5 | 444 / 564 / 665 | 6 |
| z63/blz | 22.3 | 30.0 | 29.5 | 440 / 560 / 633 | 6 |
| z73/son | 23.4 | 30.0 | 30.0 | 436 / 508 / 523 | 0 |
| z73/blz | 23.8 | 29.9 | 28.0 | 412 / 574 / 630 | 10 |
| zf3/son | 19.6 | 30.0 | 29.5 | 448 / 549 / 567 | 1 |
| zf3/blz | 19.5 | 30.0 | 29.5 | 457 / 556 / 576 | 1 |
| extra | 29.9 | 30.0 | 30.0 | 293 / 445 / 468 | 0 |

Battle Play (`cpu` = against the CPU, `pads` = two pads; the two-pad races before P19 were not measured with this sweep):

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| cpu11 | 25.9 | 29.3 | 25.0 | 478 / 683 / 820 | 81 |
| pads11 | not measured | 27.1 | 25.6 | 593 / 651 / 820 | 327 |
| cpu12 | 24.3 | 28.6 | 24.2 | 503 / 668 / 732 | 154 |
| pads12 | not measured | 28.5 | 23.6 | 514 / 683 / 773 | 171 |
| cpu21 | 23.0 | 27.7 | 21.6 | 554 / 719 / 843 | 258 |
| pads21 | not measured | 27.3 | 23.2 | 562 / 686 / 829 | 301 |
| cpu22 | 23.5 | 28.4 | 23.0 | 519 / 698 / 774 | 173 |
| pads22 | not measured | 29.9 | 27.1 | 451 / 577 / 652 | 9 |
| cpu31 | 25.7 | 29.5 | 27.5 | 508 / 600 / 677 | 58 |
| pads31 | not measured | 29.7 | 27.5 | 517 / 576 / 635 | 33 |
| cpu32 | 23.1 | 28.7 | 24.2 | 526 / 693 / 741 | 140 |
| pads32 | not measured | 30.0 | 29.0 | 447 / 545 / 643 | 3 |
| cpu41 | 27.7 | 29.8 | 26.0 | 440 / 607 / 1030 | 19 |
| pads41 | not measured | 29.9 | 28.0 | 392 / 568 / 668 | 10 |
| cpu42 | 26.4 | 29.6 | 25.6 | 474 / 640 / 717 | 49 |
| pads42 | not measured | 30.0 | 29.5 | 461 / 574 / 663 | 5 |
| cpu51 | 23.6 | 28.8 | 24.0 | 511 / 698 / 756 | 136 |
| pads51 | not measured | 29.7 | 24.2 | 482 / 653 / 694 | 35 |
| cpu52 | 27.5 | 29.7 | 23.0 | 457 / 713 / 873 | 29 |
| pads52 | not measured | 30.0 | 30.0 | 455 / 499 / 517 | 0 |
| cpu61 | 27.8 | 29.9 | 28.5 | 450 / 577 / 691 | 10 |
| pads61 | not measured | 29.9 | 27.0 | 429 / 605 / 698 | 9 |
| cpu62 | 26.7 | 29.2 | 25.2 | 445 / 683 / 739 | 92 |
| pads62 | not measured | 29.8 | 27.5 | 436 / 586 / 628 | 21 |
| cpu71 | 28.4 | 29.9 | 28.0 | 433 / 585 / 633 | 8 |
| pads71 | not measured | 30.0 | 30.0 | 447 / 496 / 523 | 0 |
| cpu72 | 26.6 | 29.7 | 25.0 | 475 / 624 / 727 | 37 |
| pads72 | not measured | 30.0 | 28.5 | 441 / 562 / 610 | 5 |

Special Stages, played (the sweep did not press Start before `9549e1ff`, so there is no comparable "before"):

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| special1 | not measured | 59.7 | 49.0 | 196 / 307 / 349 | 23 |
| special2 | not measured | 60.0 | 60.0 | 192 / 256 / 281 | 0 |
| special3 | not measured | 60.0 | 60.0 | 192 / 256 / 268 | 0 |
| special4 | not measured | 60.0 | 59.0 | 194 / 272 / 297 | 2 |
| special5 | not measured | 59.8 | 57.0 | 198 / 300 / 353 | 13 |
| special6 | not measured | 59.4 | 52.0 | 208 / 307 / 379 | 46 |
| special7 | not measured | 59.7 | 54.0 | 204 / 296 / 324 | 29 |

Other scenes:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| transform0 | 27.7 | 33.6 | 27.5 | 438 / 576 / 581 | 7 |
| demo1 | 21.0 | 31.6 | 29.5 | 485 / 532 / 534 | 2 |
| ending0 | 59.7 | 59.7 | 56.0 | 186 / 272 / 840 | 19 |
| transform1 | 27.6 | 33.2 | 28.0 | 445 / 576 / 580 | 7 |
| demo2 | 25.7 | 38.2 | 35.4 | 398 / 442 / 443 | 0 |
| ending1 | 59.9 | 59.8 | 57.0 | 161 / 266 / 833 | 14 |
| menus | 57.5 | 59.1 | 48.0 | 213 / 323 / 579 | 76 |

## Commits

| Commit | Change |
|---|---|
| `9fe63724` | perf: 3D limbs drawn with the tests a limb needs, not a face (P19); per-picture cost sweep |
| `c8b885ef` | perf: bosses skip what is out of sight and pose once a picture, shields and matrices through the GTE; fix: boss 7's rival blinks (REG-167) |
| `70e3bf36` | perf: the backdrop as ready-made runs, the stage's blocks walked once, tint without divisions into fields; perf_sweep --same |
| `b22de78a` | perf: boss models' limbs in one assembly loop with kept material looks, view sides asked only when needed, moving uv by the point; sound driver looks at the tracks in use |
| `1034a3e7` | test: REG-121's re-break follows the ball test into the assembly |
| `8c41b157` | perf: see-through textured limbs of boss models through srLimbDraw; painted colours without divisions into fields |
| `f03e63ad` | perf: boss arenas' limbs divided by place, so what is out of the view is left out |
| `5ee87657` | fix: the final boss's arena stays whole, Blaze's fight has room again (REG-168) |
| `ff46ba31` | perf: zone palettes made and sent only when they change, Water Palace's wave rows once round, a note's timer kept while it holds |
| `84871c64` | perf: probes against solid objects look at the few near the player while no object moves; one check for a scan that meets none |
| `735199f3` | perf: textures of boss models that move and repeat take the GPU's texture window in place of cuts at every repeat |
| `5810b9b6` | feature: boss textures that move and repeat are shifted by the assembly (ready texels in the pack); limb_win.o is rebuilt with limb_hot.S (REG-169) |
| `a116ab20` | chore: REG-121's re-break names the code as it is |
| `17621f43` | fix: one program at a time uses the scenario folder, a second one no longer swaps the disc under it (REG-170) |
| `9549e1ff` | chore: the speed sweep plays the Special Stages instead of watching the page of the controls (REG-171, open) |
| `fdffe733` | fix: the attract demos have room for their files again (REG-172); Water Palace's boss with Blaze loses no packets (REG-030) |
| `1faecafa` | perf: the Special Stages' object loops lie together in the instruction cache |
| `f2b75ee2` | perf: Mirage Road's heat haze is worked out for 24 rows and repeated, as its angles do |
| `df51ad64` | perf: the backdrop's rows are made when they are drawn, not for every step of the game; Water Palace's wave reads the sine table itself |
| `e01cf7a3` | fix: zonefx.c builds with the host compiler again and the debug program keeps its 1 KiB margin (REG-010): no O2 for one function |
| `97ed479e` | perf: routines that run in turn sit next to each other (ps1/hot.ld), so they stop throwing each other out of the instruction cache |
| `6b075f4a` | perf: the sound driver finds the tracks that play from their channels and advances a voice by a kept step (same registers, 1.28 million frames compared) |
| `f1ac759a` | the menus' figures: a point straight into the GTE. Menus 57.5 -> 58.4 fps, late pictures 220 -> 149, 216.6 -> 209.2 lines; 152 pictures compared, equal but for the build number |
| `ff3a0200` | loads: the title card's picture in one read, the music last on the disc, the cutscene files in reading order (REG-173). Leaf Storm 1 waits 776 -> 509 vblanks for the disc, Mirage Road 1 841 -> 587; an act starts 4 s earlier; it took 4 KiB of the heap, which the next commit gives back |
| `9871921a` | Special Stages: the strips' pieces by shifts, end points carried over: 4.5 to 4.7 lines less a picture in all seven. The act is not drawn behind its title card (REG-174). The card's picture is read through the drawing buffers, no heap |
| `0461de87` | the computer rival's search for a way: its worst step was 327 lines, late pictures in the slow stretch of Huge Crisis 2 22 -> 13 (1.68 million searches on all 28 packed routes, equal to the old one; the race's end state equal) |
| `fac60a0d` | the bosses' models: the pack's tables, the camera's planes and the view matrix are found once and not for every model; joints and matrices copied as words; one GTE matrix load for a whole palette; faces that pass the camera listed by the assembly and cut by faster code; points inside the view skip their sorting. Same input, processor times 4: zone 2 538 -> 509 lines a picture, zone 5 490 -> 477, zone 1 act 1 210 -> 209; 1,494 pictures of nine scenes equal but for the build number |
| `8aa6440c` | the limbs' texels are read while the GTE turns the points; Egg Eagle's node table is read for the nodes it names only; 64-bit divisions left out where 32 bits hold the numbers; palettes copied once. Same input: zone 2's boss 509 -> 502 lines a picture, zone 5's 477 -> 466, zone 6's 472 -> 446, Leaf Storm 1 209 -> 208, a race 575 -> 568; 830 pictures of seven scenes equal |
| `11607f9c` | a player's material is looked up once for the limbs that share it, joints with a scale are multiplied by the GTE, a battle's second image is copied in fewer steps, hit boxes read their second axis only when the first one meets, Water Palace's wave is made for the rows shown. Same input: a race 568 -> 555 lines a picture, Water Palace's 574 -> 563, Leaf Storm 1 208 -> 205 |
| `d25b2092` | the front end's 3D figures in assembly, their points in the scratchpad (`limb_hot.S` `srMenuLimb`), their matrices on the GTE. Battle Play's character select: 403 -> 353 lines a picture, 38 -> 44 pictures a second (REG-164, still open: 5,400 points); 43 pictures of the way there equal |
| `48281847` | Special Stages: the limbs' texels are read while the GTE works, 3 lines less a picture (204.8 -> 201.5, 217.3 -> 214.4, 214.6 -> 211.7 in stages 1, 6, 7) |

`df51ad64` was committed with the fast suite failing (REG-010; the camera and vs host suites did not compile). `e01cf7a3`
fixes it: do not stop at `df51ad64` when bisecting.

## Memory

Least free memory in each kind of scene, debug build, KiB: Special Stages 405, bosses 355 to 377 (the zone map after a fight 197),
cutscenes 364 to 412, acts 63 to 224, races 28 to 167. The tightest are `cpu61` 28, `cpu12` 41, `pads61` 53, `z61/blz` 63.
Under 205 KiB: 24 of the 28 acts and every race. The memory in use does not grow in play (REG-014), and no request was refused.

## Checks

- After the phase the user agreed to change the seven tests below and to store new numbers: see "After the phase".
- Full suite on `48281847`: 249 passed, 7 failed, 2 known failures (REG-164, REG-171), 0 NOT RUN. No test and no baseline was
  changed in the phase. The cause of all seven: loads are about 4 s shorter, and the tests press buttons or look at
  pictures at fixed times counted from power-on.
  - REG-046, REG-054 (`z23/blz`), REG-161, REG-166: what they look for is right but comes before they look. Seen in pictures:
    the infinite boost flashes until about frame 1860, the test looks from 1900; the navigator's face is drawn from frame 2120 to 2360, the test looks from 2500; the pause menu is right, the button that hides
    the counters is pressed during a load.
  - REG-014 `z33/blz`: 197 KiB, not 375: the run now reaches the zone map after the fight.
  - REG-091 `z61/son`: the last life is lost sooner, so the menus' load after it (116 + 55 + 45 + 71 vertical blanks and more)
    falls in the measured time. REG-119 `z41/blz`: one restart more does.
- `tools/ps1/prove.py`: five re-breaks no longer fitted the code (REG-015, REG-024, REG-099, REG-137, REG-152); they do again, and
  each test fails with its bug back. All the others still find their text.
- Pictures equal before and after for the drawing changes since `f2b75ee2`, in the scenes compared (the sound driver was compared by registers). Exception: after `df51ad64` Zone 2 act 1
  could not be compared (a different load time shifts the run); its line table was compared on the host instead
  (400,000 random cases, 0 differ).
- Sound driver: 1.28 million driver frames over 32 banks with random orders, 0 register differences.
- A real-speed run is not exactly repeatable between two programs: a late picture moves the recorded buttons. For a small
  difference use the exact comparison. Example: Special Stage 6 shows 59.2 -> 58.9 fps over the last changes, but the same
  work costs 224.0 -> 223.2 lines.

## Tried and dropped

- A player model with fewer faces: holes in Sonic's head for about 10 lines.
- `sp3d_sprite_view` with values kept in registers: 0.1 to 0.8 lines.
- Shared GTE work between the steps of `mtx43Mul`: 1.3 lines more, not less.
- The character select's points grouped by matrix in play: 382 lines against 369; the converter has sorted them already.

## What is left

- Battle Play and the bosses' slowest pictures: two simulations or two game steps in each picture (130 to 225 lines), then
  drawing. More speed there means less to draw, which changes the picture.

## After the phase (2026-12-26, the user's yes to three questions)

- **Tests count from the start of the act.** `emu.act_start` finds the frame where an act or a boss starts, in a short run; the
  buttons, the length of the run and the pictures looked at count from there, and the runs start with nine lives (`lives=9`, debug disc
  only), so the route does not end in the menus. REG-046 looks from the item, REG-054 from the fight, REG-166 for the panel
  itself; REG-161 holds L2 + R2 for long enough. New numbers stored for REG-014, REG-091, REG-119 (reason in `baseline.json`): nearly all
  are stricter than before. Worse: 3 to 4 KiB of memory in some acts and bosses, and the pictures of `z41/blz`,
  `z52/blz`, `z61/son` (a restart more in the same time).
- **Battle Play's character select: 44 -> 60 pictures a second**, 353 -> 253 lines, with light figures of about 40 % of the
  triangles there only (REG-164). MN3D.PAK 313 -> 293 KB: the four heads of each figure share their points.
- The longer runs found a slow leak in zone 7's boss, fixed (REG-175).
- Full suite on `7d5f43ec`: 259 passed, 0 failed, 1 known failure (REG-171), 0 NOT RUN, 716 s. The changed and new tests fail with
  their bugs back (`prove.py`, 12 re-breaks). Not tried on a console.

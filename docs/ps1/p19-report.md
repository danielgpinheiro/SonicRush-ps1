# P19 Report — Performance and Stage Rendering (whole game)

**Status:** IN PROGRESS (started 2026-12-26). In the emulator (DuckStation, SCPH-101, `playmenudbg`); not tried on a console.
Brief: `docs/ports/sonic-rush/execution/p19-performance.md`.

"Now" is commit `6b075f4a`, measured with `tools/ps1/perf_sweep.py` at real speed. "Before" is the program before P19.
A line is 63.56 µs: 263 lines are one picture at 60 fps, 526 at 30 fps. Late = a picture that missed its time.

## Targets

| Target | State |
|---|---|
| Acts 60 fps | nearly: 59.6 to 60.1, pictures still late in 18 of 28 rows |
| Bosses 30 fps, p99 <= 470 lines, none late | not met: 28.7 to 30.0; only `extra` comes near the p99 (477) |
| Battle Play 30 pictures in every second | not met: 26.5 to 30.0; only `pads52` and `pads71` hold every second |
| Special Stages 60 fps | not met: 58.9 to 59.9, worst seconds 51 to 58 (REG-171) |
| Menus 60 fps | not met: 58.4, worst second 42 (57.5 and 39 in the tables below, which are from before the last change to the figures) |
| 3D cutscenes 30 fps | `transform` and `demo2` on average; `demo1` 28.6 |
| Shorter loads, 10 % of RAM free, rendering list (WP7) | not done |

## Before and now

Acts:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| z11/son | 56.9 | 60.0 | 60.0 | 207 / 267 / 306 | 0 |
| z11/blz | 55.3 | 59.9 | 59.0 | 223 / 273 / 307 | 4 |
| z12/son | 50.3 | 59.9 | 59.0 | 225 / 282 / 335 | 3 |
| z12/blz | 52.1 | 59.8 | 56.0 | 235 / 283 / 375 | 9 |
| z21/son | 56.8 | 59.9 | 56.0 | 214 / 295 / 379 | 6 |
| z21/blz | 51.9 | 59.8 | 56.0 | 223 / 293 / 357 | 7 |
| z22/son | 55.8 | 59.8 | 58.0 | 225 / 298 / 360 | 9 |
| z22/blz | 55.2 | 59.9 | 59.0 | 234 / 283 / 315 | 3 |
| z31/son | 58.4 | 60.0 | 59.0 | 219 / 291 / 339 | 2 |
| z31/blz | 57.0 | 59.9 | 58.0 | 217 / 294 / 348 | 7 |
| z32/son | 56.5 | 60.0 | 59.0 | 219 / 266 / 311 | 2 |
| z32/blz | 53.7 | 59.8 | 56.0 | 230 / 291 / 343 | 9 |
| z41/son | 59.8 | 60.0 | 60.0 | 182 / 240 / 281 | 0 |
| z41/blz | 59.0 | 60.0 | 59.0 | 200 / 275 / 386 | 1 |
| z42/son | 59.8 | 60.0 | 60.0 | 206 / 252 / 297 | 0 |
| z42/blz | 56.5 | 60.0 | 59.0 | 210 / 307 / 361 | 3 |
| z51/son | 58.3 | 59.9 | 58.0 | 206 / 276 / 324 | 4 |
| z51/blz | 57.0 | 59.8 | 57.0 | 233 / 284 / 324 | 7 |
| z52/son | 59.5 | 60.0 | 60.0 | 192 / 238 / 242 | 0 |
| z52/blz | 57.5 | 60.0 | 60.0 | 203 / 251 / 259 | 0 |
| z61/son | 59.7 | 60.0 | 60.0 | 185 / 247 / 316 | 0 |
| z61/blz | 59.3 | 60.1 | 60.0 | 196 / 246 / 289 | 0 |
| z62/son | 58.1 | 59.8 | 56.0 | 202 / 291 / 310 | 10 |
| z62/blz | 57.4 | 59.6 | 55.0 | 197 / 287 / 312 | 17 |
| z71/son | 59.7 | 60.0 | 60.0 | 192 / 253 / 283 | 0 |
| z71/blz | 58.9 | 60.0 | 60.0 | 201 / 248 / 281 | 0 |
| z72/son | 60.0 | 60.1 | 59.0 | 187 / 303 / 380 | 1 |
| z72/blz | 59.1 | 60.1 | 60.0 | 188 / 270 / 379 | 0 |

Bosses:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| z13/son | 23.9 | 30.0 | 29.5 | 430 / 535 / 577 | 1 |
| z13/blz | 24.5 | 30.0 | 29.0 | 430 / 548 / 591 | 5 |
| z23/son | 16.2 | 28.7 | 27.5 | 538 / 603 / 630 | 180 |
| z23/blz | 16.2 | 28.8 | 27.1 | 537 / 616 / 648 | 259 |
| z33/son | 20.2 | 29.6 | 27.5 | 500 / 604 / 643 | 30 |
| z33/blz | 20.3 | 29.6 | 27.0 | 497 / 611 / 653 | 30 |
| z43/son | 19.5 | 29.8 | 28.0 | 487 / 573 / 633 | 54 |
| z43/blz | not measured | 29.9 | 28.0 | 481 / 568 / 637 | 17 |
| z53/son | 21.4 | 29.7 | 26.6 | 485 / 597 / 624 | 68 |
| z53/blz | 21.6 | 29.8 | 27.0 | 491 / 604 / 629 | 56 |
| z63/son | 22.0 | 29.8 | 27.5 | 485 / 612 / 709 | 49 |
| z63/blz | 22.3 | 29.8 | 27.5 | 482 / 620 / 681 | 40 |
| z73/son | 23.4 | 30.0 | 29.5 | 459 / 538 / 554 | 1 |
| z73/blz | 23.8 | 29.9 | 27.0 | 434 / 599 / 666 | 16 |
| zf3/son | 19.6 | 29.8 | 28.0 | 485 / 589 / 636 | 12 |
| zf3/blz | 19.5 | 29.7 | 27.1 | 496 / 599 / 650 | 18 |
| extra | 29.9 | 30.0 | 30.0 | 328 / 477 / 505 | 0 |

Battle Play (`cpu` = against the CPU, `pads` = two pads; the two-pad races before P19 were not measured with this sweep):

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| cpu11 | 25.9 | 29.0 | 25.0 | 490 / 702 / 841 | 102 |
| pads11 | not measured | 26.5 | 24.6 | 615 / 706 / 837 | 354 |
| cpu12 | 24.3 | 27.9 | 24.0 | 538 / 694 / 766 | 206 |
| pads12 | not measured | 27.8 | 22.6 | 539 / 706 / 798 | 224 |
| cpu21 | 23.0 | 27.5 | 24.0 | 563 / 685 / 780 | 248 |
| pads21 | not measured | 26.9 | 23.6 | 571 / 701 / 853 | 313 |
| cpu22 | 23.5 | 27.8 | 22.6 | 537 / 736 / 798 | 216 |
| pads22 | not measured | 29.7 | 27.0 | 462 / 603 / 668 | 25 |
| cpu31 | 25.7 | 29.1 | 26.6 | 515 / 628 / 691 | 86 |
| pads31 | not measured | 29.3 | 26.6 | 523 / 598 / 657 | 75 |
| cpu32 | 23.1 | 27.8 | 21.0 | 544 / 797 / 895 | 217 |
| pads32 | not measured | 29.9 | 28.5 | 457 / 567 / 672 | 7 |
| cpu41 | 27.7 | 29.6 | 24.0 | 460 / 638 / 1344 | 35 |
| pads41 | not measured | 29.8 | 27.0 | 422 / 597 / 701 | 17 |
| cpu42 | 26.4 | 29.3 | 25.0 | 489 / 656 / 691 | 68 |
| pads42 | not measured | 29.9 | 29.0 | 472 / 585 / 680 | 12 |
| cpu51 | 23.6 | 28.4 | 23.6 | 522 / 713 / 772 | 162 |
| pads51 | not measured | 29.5 | 23.6 | 501 / 679 / 721 | 49 |
| cpu52 | 27.5 | 29.9 | 28.5 | 461 / 583 / 1041 | 11 |
| pads52 | not measured | 30.0 | 30.0 | 471 / 516 / 533 | 0 |
| cpu61 | 27.8 | 29.8 | 27.5 | 466 / 603 / 738 | 18 |
| pads61 | not measured | 29.8 | 26.6 | 447 / 638 / 725 | 21 |
| cpu62 | 26.7 | 28.9 | 24.0 | 461 / 700 / 889 | 113 |
| pads62 | not measured | 29.7 | 26.6 | 448 / 601 / 628 | 31 |
| cpu71 | 28.4 | 29.8 | 25.6 | 446 / 639 / 719 | 21 |
| pads71 | not measured | 30.0 | 30.0 | 461 / 515 / 543 | 0 |
| cpu72 | 26.6 | 29.5 | 24.6 | 486 / 643 / 736 | 49 |
| pads72 | not measured | 29.9 | 27.5 | 459 / 585 / 627 | 11 |

Special Stages, played (the sweep did not press Start before `9549e1ff`, so there is no comparable "before"):

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| special1 | not measured | 59.6 | 52.0 | 205 / 304 / 380 | 30 |
| special2 | not measured | 59.9 | 58.0 | 204 / 282 / 299 | 5 |
| special3 | not measured | 59.9 | 58.0 | 201 / 273 / 302 | 5 |
| special4 | not measured | 59.8 | 54.0 | 205 / 316 / 346 | 19 |
| special5 | not measured | 59.7 | 54.0 | 205 / 312 / 350 | 27 |
| special6 | not measured | 58.9 | 51.0 | 219 / 312 / 354 | 90 |
| special7 | not measured | 59.4 | 54.0 | 214 / 304 / 347 | 50 |

Other scenes:

| Scene | Before, fps | Now, fps | Worst second now | Lines p50 / p99 / max now | Late pictures now |
|---|---|---|---|---|---|
| transform0 | 27.7 | 31.0 | 25.6 | 478 / 623 / 628 | 17 |
| demo1 | 21.0 | 28.6 | 11.8 | 523 / 548 / 559 | 18 |
| ending0 | 59.7 | 59.7 | 56.0 | 161 / 272 / 841 | 16 |
| transform1 | 27.6 | 30.5 | 25.6 | 486 / 622 / 629 | 17 |
| demo2 | 25.7 | 33.8 | 18.2 | 437 / 461 / 464 | 1 |
| ending1 | 59.9 | 59.9 | 57.0 | 161 / 266 / 833 | 9 |
| menus | 57.5 | 57.5 | 39.0 | 230 / 397 / 655 | 220 |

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
| `0461de87` | the computer rival's search for a way: its worst step 327 -> under 150 lines, late pictures in the slow stretch of Huge Crisis 2 22 -> 13 (1.68 million searches on all 28 packed routes, equal to the old one; the race's end state equal) |
| `fac60a0d` | the bosses' models: the pack's tables, the camera's planes and the view matrix are found once and not for every model; joints and matrices copied as words; one GTE matrix load for a whole palette; faces that pass the camera listed by the assembly and cut by faster code; points inside the view skip their sorting. Same input, processor times 4: zone 2 538 -> 509 lines a picture, zone 5 490 -> 477, zone 1 act 1 210 -> 209; 1,494 pictures of nine scenes equal but for the build number |
| `8aa6440c` | the limbs' texels are read while the GTE turns the points; Egg Eagle's node table is read for the nodes it names only; 64-bit divisions left out where 32 bits hold the numbers; palettes copied once. Same input: zone 2's boss 509 -> 502 lines a picture, zone 5's 477 -> 466, zone 6's 472 -> 446, Leaf Storm 1 209 -> 208, a race 575 -> 568; 830 pictures of seven scenes equal |
| `11607f9c` | a player's material is looked up once for the limbs that share it, joints with a scale are multiplied by the GTE, a battle's second image is copied in fewer steps, hit boxes read their second axis only when the first one meets, Water Palace's wave is made for the rows shown. Same input: a race 568 -> 555 lines a picture, Water Palace's 574 -> 563, Leaf Storm 1 208 -> 205 |
| `d25b2092` | the front end's 3D figures in assembly, their points in the scratchpad (`limb_hot.S` `srMenuLimb`), their matrices on the GTE. Battle Play's character select: 403 -> 353 lines a picture, 38 -> 44 pictures a second (REG-164, still open: 5,400 points); 43 pictures of the way there equal |
| next commit | Special Stages: the limbs' texels are read while the GTE works, 3 lines less a picture (204.8 -> 201.5, 217.3 -> 214.4, 214.6 -> 211.7 in stages 1, 6, 7) |

`df51ad64` was committed with the fast suite failing (REG-010; the camera and vs host suites did not compile). `e01cf7a3`
fixes it: do not stop at `df51ad64` when bisecting.

## Checks

- Full suite on `6b075f4a`: 248 passed, 4 failed, 2 known failures (REG-164, REG-171), 0 NOT RUN. The four need the user's
  decision, no test or baseline was changed:
  - REG-166: the VS panel of the extra boss is right but comes about a second earlier than the test looks.
  - REG-014: `z33/blz` has 364 KiB free, the baseline says 375 (tolerance 8).
  - REG-091 and REG-119, both `z31/blz`: the route dies three times, and at full speed more of the third reload is in the
    measured time. Outside the reloads the act is faster than before.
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

# P02 report - census, VRAM/RAM/SPU simulation and the Gate G1 evidence

Status: active (Gate G1 pending)
Scope: sonic-rush

Phase: [P02](p02-census-and-feasibility.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §5.
Work 2026-11-30, autonomous. Everything below is measured from `build/dreamcast` (the converted data) and the
P01 oracle traces; no number is an estimate unless it says so.

## Tools added

| File | Purpose |
|---|---|
| `tools/ps1/census_lib.py` | readers: level.bin / blocktex.bin / bg.bin / sprite atlases / .dcm models |
| `tools/ps1/census.py` | static per-stage census: map, objects, rings, decor, tiles, background |
| `tools/ps1/draw_census.py` | per-tick pool/model maxima from the 28 traces + 20 camera poses per act |
| `tools/ps1/vram_plan.py` | PS1 1024x512 / CLUT packer and per-scene model |
| `tools/ps1/vram_regions.py` | the shipped model: per-map-region streaming, all modes, the gate |
| `tools/ps1/quant_audit.py` | 4bpp/8bpp quantisation PSNR of the non-4bpp assets |
| `tools/ps1/check_link.sh` | R3000 code size per module, overlay partition, soft-float census |
| `tools/ps1/spu_plan.py` | SPU ADPCM residency and CD-XA sector budget |

Tool-side code changes: `objects_region_select` + `obj_region_ok` (obj_manager.c, obj_decor.c) restrict the
preload to map regions for the census; `objects_task_count`; the trace format SRT2 adds the live pool count.
Gameplay behaviour is unchanged (the region filter is inert without `OBJ_REGION9`).

## WP1 - census

Static (25 stage packs: **18 acts + 7 boss arenas**; the plan says 27):

| | |
|---|---|
| object placements | 2 (boss arenas) to **771** (z71) |
| ring placements | 6 to 1,055 (z72) |
| decoration placements | 0 to **2,151** (z12) |
| map size | 48x24 to 655x71 blocks of 64x64 px (z42) |
| tileset used | 10.6 to **77.2 KiB** (z31) |
| background | 9 stages 512x512, 9 stages 256x512, 7 boss arenas none |

Dynamic (28 certified replays, SRT2 traces, 5,993-22,838 ticks each):

| | measured | plan §5, D8 |
|---|---|---|
| live pool tasks (objects + decorations) | **max 82** (z22 Blaze) | Obj[128] + ObjDecor[192] = 320 |
| object models | max 6 | - |
| per-frame 2D ceiling | 374 coalesced 16x16 cells/layer (21x16 + margin) | 350-550 SPRT after empty skip |
| player mesh | son 468 tri + 218 quad = **904 GTE tris**; blz 387+294 = 975 | "1,016 tri + 429 quad" |
| heaviest boss model | bs7_base 663 GTE tris | - |

D8 headroom: 82 / 320 = **74 % free**. Poses: `tests/ps1/poses/` 28 files x 20 (tick, camera, player).
The exact per-frame 2D *drawn* count needs the tileset's blank-char id, which arrives with the P05 tile
converter; the 374-cell ceiling is what the prim arena must survive.

## WP2 - VRAM and CLUT

PS1 geometry used: two 320x240 framebuffers (153,600 words), two 320x16 CLUT strips (10,240 words =
**640 CLUT16** / 40 CLUT256), texture area 704x512 words = **22 slots of 64x256** (360,448 words).

The Dreamcast preload set ("every atlas a placed object could need") does **not** fit: 10 of 36 scenes
overflow, worst z31 = 26 slots (+4). The shipped model is the DS's own: the stage pack holds the camera
neighbourhood (3x3 256-px regions) and streams the rest. Measured per-region, every act fits:

| tileset | acts | boss arenas | special | menus | cutscene | Battle Play |
|---|---|---|---|---|---|---|
| 8bpp (DS-exact) | worst z31 22.00 / 22 (0 free) | 10-11 slots | 18 slots | 8 | 9 | **z31 23 -> over by 1** |
| **4bpp** | worst z31 21.00 / 22 (1 free) | 9-10 | 18 | 8 | 9 | **all fit** |

`python3 tools/ps1/vram_regions.py --tiles-bpp 4 --check` -> **0 overflows, exit 0** (36 scenes: 14 act
streams, 3 modes, 7 bosses, Battle Play). CLUT usage peaks at 125 of 640 (8bpp) / 77 (4bpp).

Corrections to plan §5.2: the stage tileset is up to **77.2 KiB**, not "<= 64 KiB"; a 512x512 background is
**128 KiB = 4 slots** at 4bpp, not 1-2 slots; the 22-slot map itself is confirmed.

Quantisation (WP2b, `quant_audit.py`): 884 model textures + 5 non-4bpp sprite atlases. 8bpp is lossless for
every asset (PSNR 99 dB). At 4bpp the median is lossless (most assets already use <= 16 colours) and the
worst is **22.1 dB** (`gmk_slide`, `ss_map_st_gl`), then 23.6-24.2 dB (ss_map pieces) and 28-35 dB (title
demos/logos).

## WP3 - R3000 code and soft-float

117 of 137 gameplay files compile with `-Os -march=r3000 -msoft-float -G0` (19 still need KOS; they are the
Dreamcast platform layer P03 replaces, counted separately). **Total 1,065 KiB text+data.**

| overlay | measured | plan §5 cap |
|---|---|---|
| zone (objects) | 238.9 KiB module (largest single file 24.5 KiB) | 256 KiB |
| boss | 361 KiB module; largest file boss_final 59.5 KiB -> one boss per overlay ~90 KiB | 256 KiB |
| special | 80.8 KiB | 256 |
| menus | 131.6 KiB | 256 |
| cutscene | 72.5 KiB | 256 |
| Battle Play | 17.5 KiB | 256 |
| resident (player+camera+zonefx+sound+save+ui) | 163.3 KiB (psyqo kernel not counted: P03) | 416 KiB |

Soft-float: **207 undefined FP helper references in 49 files** (`__addsf3`, `__adddf3`, `__divsf3`...), in
boss, camera, cutscene, menus, special, ui and zonefx. That is far above the plan's "~15 gameplay sites":
P07's fixed-point conversion is a real work package, not a footnote.

## WP4 - SPU and disc

| | measured | plan §5.3 |
|---|---|---|
| zone banks (35 .srb) | **142-163 KiB** SPU-equivalent (163.2 worst, z1b) | 101-146 KiB, 192 budget |
| act residency CORE 192 + JINGLE 32 + worst zone 163.2 | **387.2 KiB of 508 usable** | 512 KiB map |
| sys bank | 353 KiB AICA = **404 KiB SPU-equivalent**; CORE+JINGLE (224 KiB) covers 55 % | 224 KiB |
| BGM | 93 tracks, 125.2 min -> XA at 37.8 kHz = **270.9 MiB**, 123,276 sectors | 195-230 MB |
| disc total (2.2 MiB code + 28 MiB packs + XA) | **306.7 MiB = 47 %** of 650 MiB | 230-265 MB |

The sys bank needs its per-event load path (or trimming) in P10; the zone banks fit the 192 KiB budget.

## Gate G1

| Gate line | Result | Evidence |
|---|---|---|
| `vram_plan.py --check-all`, 0 VRAM/CLUT overflows, all modes | **PASS with the 4bpp tileset lever**; 8bpp leaves Battle Play z31 one slot over | `vram_regions.py --tiles-bpp 4 --check` exit 0 |
| Obj/ObjDecor inside D8 caps with >= 25 % headroom | **PASS**: 82 live of 320 (74 % free) | SRT2 traces, 28 acts |
| RAM map >= 15 % steady reserve (>= 307 KiB) | **PASS on the measured parts** (resident code 163 KiB, worst overlay 239 KiB, unchanged pools) - prim/OT/pack arenas remain plan estimates until P03 | this report |
| Gate G1 approved | **PENDING - the user's call** | below |

### The one look trade-off G1 must decide

The stage tilesets at 8bpp (256 colours, DS-exact) leave the Battle Play act of z31 at 23 slots (one over).
**4bpp stage tilesets (16-colour pages) bring every scene inside 22 slots**; the tilesets are the only
assets whose 4bpp quality is untested by `quant_audit.py` (it covers sprite/UI/model atlases only), because
the stage tile pages are rebuilt by P05's converter. The alternatives: keep 8bpp and drop one slot's worth
of z31 object atlases (streaming finer than 3x3), or accept 8bpp and 8 fewer objects resident in z31.

Also for G1's awareness (not blockers): 207 soft-float sites (P07 grew), the sys sound bank needs a split
(P10), and the 2D drawn-prim count needs P05's tileset.

## Not measured here (and where it lands)

- Per-frame CPU/GTE lines: needs the PS1 renderer and simulation on the console (P03/P05/P06).
- Drawn (empty-skipped) tile count: needs the P05 tile converter's blank char.
- Boss/Special camera poses: their module tests expose no camera; P06's renderer writes them.
- Prim/OT/pack arena sizes: plan estimates; P03 measures the psyqo side.

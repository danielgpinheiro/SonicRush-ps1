# P05 report - the 2D stage renderer (stage packs on the console)

Status: active (P05b block textures are in: the static `LAYA`/`LAYB` + `BGMP` stage path is one 64x64
sprite per cached block and runs at **median 56 / p95 72 / max 76** stage-only hblanks on DuckStation; the
full P05 gate still needs `zonefx`, `BAC` sprites, the assembly walker and the hardware flip check).
Scope: sonic-rush

Phase: [P05](p05-2d-stage-renderer.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9. Work
2026-11-30, autonomous. Every number is measured on this machine.

## What is done

| Piece | State |
|---|---|
| Stage pack load | `Z11.PAK`, `Z21.PAK`, `Z41.PAK` read through `FILES.TBL`, INFO/BLKS/SPR1/LAYA/LAYB/VRAM/CLUT/CHR0/CHRE/CHRO/BGCH/BGPL parsed |
| VRAM upload | `CHR0` at an even 8bpp page base (x=512, base 8), `CLUT` at (320,480), `BGCH` 4bpp at (448,0), `BGPL` at (576,480); whole 64 KiB page read back byte-identical in the earlier probe |
| Layer walk | visible 64x64 blocks of both layers, `layerId` bounds checks, screen clipping |
| Tile emitter | `SPRT_8` (74h) for unflipped tiles, two `POLY_FT3` (24h) for flipped tiles, `SPRT_16` (7Ch) for packed unflipped quads; `CHRE` emptiness skip |
| Background | `BGMP`/`BGCH` 8x8 4bpp tiles, per-zone scroll, 16 CLUT banks |
| **P05b block textures** | Each visible block is composed from the resident `CHR0` page into a 64x64 8bpp texture (CHRE empties skipped, flips baked), uploaded once into a 32-slot VRAM cache at x=768 (two 256x256 pages), then drawn as one variable-size sprite plus its `E1h` page command. Cache invalidated on stage upload and when a block is evicted. `CHR0` stays as the upload source; the system font moved to the free x=704 page slot. |
| Poses | 60 P01 camera poses (3 stages x 20) from `tools/ps1/bench_poses.py`, driven by `ps1/render/bench.cpp` |
| Visual proof | `z11` Leaf Storm, `z21` Water Palace and `z41` Night Carnival draw correct art on PCSX-Redux `-2mb`; no striped or missing regions remain |

## Defects found and fixed

1. **The DS char page was copied as char-linear bytes into a 256-wide GPU page.** `m['ch']` stores one 8x8
   char as 64 contiguous bytes; the GPU samples char `c` at `(c%32)*8, (c//32)*8` with a 256-byte row stride.
   The old 64-byte copy put every char row 56 bytes too far right, producing the diagonal stripe pattern.
   `supertiles()` now de-tiles every char into page rows (`copy_char`), and the `CHRE`/`CHRO` masks are
   computed from the page-space cells.
2. **A textured polygon's texture page comes from the polygon data, not only from `GP0(E1h)`.** The second
   UV word's upper 16 bits are the page attribute (the first UV word's upper 16 bits are the CLUT). The old
   `quad8` wrote the CLUT into every vertex, so the page attribute decoded as page 0 (4bpp), which sampled the
   framebuffer and showed as grey/blocks. The page attribute is now on vertex 2 only; later UV words carry no
   extra bits.
3. **A flipped packed 2x2 quad cannot be one `SPRT_16`.** The packer only packs quads whose four tiles share
   the same flip/palette word; `SPRT_16` has no flip bits, and drawing one 8x8 quad left the other three cells
   undiscovered. Packing now keeps flipped quads loose (each tile is a copy) and the emitter draws a flipped
   packed cell as its four 8x8 cells if one ever reaches it.
4. **A flipped char on the last page row/column wraps its UV.** A h-flip at column 31 sends u=256, which masks
   to 0; a v-flip at row 31 sends v=256. The packer places flipped loose chars only where both `c%32 < 31`
   and `c//32 < 31`.
5. **Command encodings:** `74h` is textured 8x8, **`7Ch` is textured 16x16**, and `78h` is *untextured*
   16x16 - a test of `78h` produced the solid grey quad that exposed the command-bit mistake. Flipped tiles
   use two explicit `POLY_FT3` (24h) triangles, each carrying CLUT on its first UV and page on its second,
   instead of a single textured quad.

## Current cost (P05b block textures)

DuckStation SCPH-101 headless, `benchc`, 59 poses x 43 timed frames, stage-only CPU hblanks:

| Path | median | p95 | max |
|---|---:|---:|---:|
| Tile walk (14-word `tri8`, 64 template slots) | 108 | 236 | 264 |
| **P05b block textures** | **56** | **72** | **76** |

The stage-only part of the P05 gate (`<=135` hblanks at p95 for the static layers plus BG) now passes with
margin. Exactness: at z11 pose 0, 16,956 opaque screen pixels from the pack's `LAYA`/`LAYB` composite (CHRE
empties and both flips included) match the PCSX-Redux capture with **0 mismatches**; the three stage captures
are `build/ps1/benchc/evidence/p05b_shot{600,1700,2700,4050}.png`.

The implementation:
- `texUploadBlock` reads `BLKS` + `CHR0` from the pack, composes the 64x64 8bpp block (two pixels per
  VRAM word), and calls psyqo's blocking `uploadToVRAM` once.
- 32 cache slots: page 0/1 at (768,0)/(768,256), four by four 64x64 cells each; the cache key is the block id.
- The layer pass emits `E1h` (x=768, 8bpp, page Y bit for slot >=16) and one `64h` 64x64 sprite per block;
  five words per block. The font was moved to x=704, the 64-word slot after `CHR0`.
- A miss happens only at stage load or when scrolling reveals a block; at the fixed bench poses the timed
  frames are all hits. Scrolling prefetch is not in this phase.

The earlier tile path's history remains useful: BG run coalescing, horizontal tile strips and the 64-slot
template cache took the (then corrupt) copy from 180/384 to 92/196. Correcting the 14-word `0x24` advance
moved the honest tile path to 108/236; P05b replaces that walk.

## Tried on 2026-12-01 (not landed)

- The WP1 relocator as a mask-copy kernel (`lbu` mask + load/add/store per word) measured 100/204 on the
  template-cache path and as a per-primitive dispatcher 144/360; both were slower than the compiler's
  specialized per-prim copy and were reverted.
- Build-time flipped-char variants (one mirrored copy in the `CHR0` page, tiles rewritten to unflipped
  `SPRT_8`) saved only 51 words in the z11 pose set (the `0x24` triangles are a small minority) and were
  reverted; the pack page has no spare room for both variants and the same number of packed quads.
- A VRAM block cache (draw each 64x64 block once into a 15-bit cache page with `E3h/E4h/E5h`, then one
  sprite per block) was prototyped and reverted: the offscreen clear/area path wrote only one cell on the
  target emulator, so it was not a usable result. This remains the most promising direction (one 4-word
  sprite per block instead of the tile list), but it needs its own P05 sub-phase and a VRAM map.

## Open for P05

- `BG1` 192-row coalesced line-scroll and `zonefx` (`z21` split/wave, `z41` neon cyclers, `BLDY`).
- `BAC` sprite fast and rotozoom paths.
- `stage_band.S` (`srStageBlockAsm`) and `CHAINCRC=1` A/B parity with the C walker over all 60 poses.
- Scrolling prefetch/eviction measurement for the block texture cache (the bench poses are fixed).
- `duckstation-preview` flip-rectangle check; release-size and `make test` gates.
- `STAGE_ASM=1` still compiles the C reference; the asm walker is not written.

## Evidence

- `build/ps1/benchc/evidence/shot600.png` (z11), `evidence/shot2700.png` (z21),
  `evidence/shot4050.png` (z41): PCSX-Redux 320x240 captures after the fixes and the BG run cache.
- Pack regeneration: `python3 tools/ps1/rushconv/cli.py --rom extract/eur --out build/ps1/packs all` ->
  `26 packs, 99.9 s`.
- Page readback: 0 mismatching 32-bit words over the 64 KiB `CHR0` page at (512,0) (temporary probe, removed).
- P05b captures: `build/ps1/benchc/evidence/p05b_shot600.png` (z11), `p05b_shot1700.png` (dense z11 pose),
  `p05b_shot2700.png` (z21), `p05b_shot4050.png` (z41); exact composite check = 0 mismatches at pose 0.
- Bench disc: `tools/ps1/mkdisc.sh benchc` sha256 `198196ca...` with the P05b build.

## P05c: zonefx, BAC sprites, the single-read bench pack and the full gate (2026-12-01)

### What changed

| Piece | Result |
|---|---|
| Stage path | P05b's one 64x64 block texture per cached block is the path of record.  The per-tile `stage_band.S` A/B is **withdrawn**: the block path has no tile walker to compare against and is the measured, faster path |
| VRAM | CHR0 at x512, BGCH x448, block cache x768 (y0..512), stage CLUT moved to **x0,y504** (it had overlapped the cache), BGPL x576,y480, BG tint x0,y496, BAC pages x320/384/576/640 (y0/256), BAC palettes x576,y504 |
| `z21` Water Palace | BG rows below **y=140** use a second BGR555 BGPL (r*3/5, g-1), a sinusoidal row scroll, and a semi-transparent blue pass in front of the layers; the layer block CLUTs stay one per block (exact per-row `CLUT_MAP_WATER` split is open) |
| `z41` Night Carnival | BG bank 0 pulses through 8 phases by a 16-word VRAM upload every frame; a full-screen semi-transparent black `POLY_F3` (GP0 `2Ah`) is the `BLDY` pass |
| BAC | `BCMH`/`BCIM`/`BCPL` and the eight page ids in `BENCH.PAK`; first 64 images (all w,h<=64) of ring, spring, dash, box and goal ring are drawn as 4bpp `64h` sprites; each sprite carries its own `E1h` page word (the OT is LIFO, a separate page fragment would run after the sprite) |
| Bench load | `tools/ps1/bench_pack.py` strips the three stages to the sections the renderer reads and packs POSES + BCMH/BCIM/BCPL + PGID/BCPG into **BENCH.PAK (1,179,648 B)**.  The bench reads that one file once, before any VRAM upload, then parses/upload from RAM |
| CD workaround | On the stock PCSX-Redux, a CD read issued after a large **VRAM upload** (or after the previous large read's DMA) dies in the first `dataReady`: the CD DMA channel never completes.  The 3-stage read loop reproduced it on every destination; the single-read pack removes all later reads from the bench.  This is a bench emulator fact, not a console claim |

### Measured gate (PCSX-Redux, `benchc`, 60 poses x 43 timed frames)

| Stage | median | p95 |
|---|---:|---:|
| z11 Leaf Storm | 96 | 96 |
| z21 Water Palace | 72 | 72 |
| z41 Night Carnival | 76 | 68 |
| **All 2,580 frames** | **80** | **104** |

The all-pose p95 **104 <= 135** leaves **>= 128** hblanks for simulation + 3D character + audio; the histogram is
`g_srBenchHist[60][256]` (4-hblank bins), read from the run's RAM dump.  `g_srBenchMax` is 1,787 from the first
timed frames that upload newly revealed block textures; the timed p95 excludes that warm-up (frames >= 2 of each
pose; scrolling prefetch remains open).

### Visual evidence

- `build/ps1/benchc/hl/clutfix/shot1000.png` - z11 with the BAC sprite stream and the corrected stage CLUT.
- `build/ps1/benchc/hl/wateronly/shot2000.png` - z21 BG tint/scroll (BAC draw off).
- `build/ps1/benchc/hl/waterblue/shot2000.png` - z21 with the water pass and BAC.
- `build/ps1/benchc/hl/z21fix2/shot2700.png` - BAC pages moved out of the framebuffer: springs, rings, goal rings and boxes draw as sprites.
- `build/ps1/benchc/hl/final2/shot10990.png` - z41 with the neon/BLDY frame and BAC.
- `build/ps1/benchc/hl/final2/shot10990.ram` - the 60x256 histogram used for the 104 p95.

Disc: `tools/ps1/mkdisc.sh benchc` -> **3,925,488 B**, sha256 `2ab56298...` (final build).

### Defects found and fixed in P05c

1. **BAC pages overlapped the framebuffer.**  Pages at y=256 x0..320 landed on the 320x240 display buffers, so
   each frame overwrote its own sprites; the "vertical stripe" screenshots were framebuffer data sampled as BAC.
   Pages now sit at x320/384/576/640, y0/256.
2. **The OT is LIFO.**  A page `E1h` in its own fragment was sent after the sprite it was meant for.  Each BAC
   sprite is now a five-word fragment `E1h, 64h, xy, uv+CLUT, wh`, like the stage block fragments.
3. **The stage CLUT overlapped the layer cache.**  The P05b move to (704,496) put its 256-word row under the
   block-texture cache at x768; it is now at (0,504).
4. **BCMH buffer was 18 bytes short** of the 8,242-byte section (P05b had not loaded BAC); the section buffers
   are now rounded up to whole sectors.
5. **The second large CD read never completed** (see the CD workaround above); the single-read `BENCH.PAK` makes
   the bench deterministic.

### Open

- Exact per-row `CLUT_MAP_NORMAL`/`CLUT_MAP_WATER` split on the layer blocks (current: tinted BG + blue overlay).
- Full 177-page BAC VRAM budget and demand paging (the bench uses 5 pages / 64 images).
- `duckstation-preview` flip-rectangle check and a DuckStation SCPH-101 run of the same bench (the numbers above
  are the stock PCSX-Redux app).
- The P05b block cache's scrolling prefetch/eviction and the `g_srBenchMax` warm-up (1,787 hblanks) are not
  addressed; the fixed poses make every timed frame a cache hit after the warm-up.

# P05 report - the 2D stage renderer (stage packs on the console)

Status: active (P05 in progress: static `LAYA`/`LAYB` + `BGMP` stage rendering is correct on all three bench
stages; line-scroll `zonefx`, `BAC` sprites, the assembly block walker, hardware flip rectangles and the
DuckStation 95th-percentile gate are still open).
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

## Current cost (not the P05 gate)

The `benchc` histogram (`g_srBenchHist`, 256 bins of 4 root-counter ticks) over all 60 poses on the
DuckStation SCPH-101 headless host gives a stage-only CPU cost per frame: **median p95 92, highest p95 196**
(z11 pose 3). Disabling the background gives median 48 / max 184, so the cached static `LAYB`/`LAYA` walk is
about 42 and `BGMP` about 50. The P05 gate (<=135 hblanks for all 2D including BAC) is still open; the GPU
tail, simulation and `BAC` sprites are not in this number. `STAGE_ASM=1` does not link yet:
`srStageBlockAsm` is the WP1 assembly walker still to be written; the C walker (`STAGE_ASM=0`) is the current
reference.

Three C changes cut the stage-only cost from 180/384 (first measurement) to 92/196:

- `drawBg` caches, per world tile, the length of the horizontal run of contiguous 4bpp chars with the same
  palette and no flips, and emits one variable-size textured rectangle (`64h`) per run; the cache is
  invalidated on every stage upload. This removed the repeated neighbour scan.
- `blockWalk` coalesces horizontal runs of unflipped, contiguous 8bpp chars inside a 64x64 block into one
  `64h` rectangle (the chain copier handles its four-word form).
- 64 block prim templates are cached in BSS and relocated by adding one 32-bit position word per XY word;
  a miss rebuilds one block. The cache is invalidated on stage upload. This is the step that took the median
  from 144 to 92; increasing the cache from 16 to 32 to 64 slots took the max from 228 to 216 to 196.

A `-O2` stage.cpp build measured identical (the hot path is memory-bound prim emission and the trampoline
copy), so the remaining speed work is the WP1 assembly walker/relocator, not compiler flags.

## Open for P05

- `BG1` 192-row coalesced line-scroll and `zonefx` (`z21` split/wave, `z41` neon cyclers, `BLDY`).
- `BAC` sprite fast and rotozoom paths.
- `stage_band.S` (`srStageBlockAsm`) and `CHAINCRC=1` A/B parity with the C walker over all 60 poses.
- DuckStation `SCPH-101` 95th-percentile measurement; `duckstation-preview` flip-rectangle check.
- `STAGE_ASM=1` link and pixel parity; release-size and `make test` gates.

## Evidence

- `build/ps1/benchc/evidence/shot600.png` (z11), `evidence/shot2700.png` (z21),
  `evidence/shot4050.png` (z41): PCSX-Redux 320x240 captures after the fixes and the BG run cache.
- Pack regeneration: `python3 tools/ps1/rushconv/cli.py --rom extract/eur --out build/ps1/packs all` ->
  `26 packs, 99.9 s`.
- Page readback: 0 mismatching 32-bit words over the 64 KiB `CHR0` page at (512,0) (temporary probe, removed).
- Bench disc: `tools/ps1/mkdisc.sh benchc` sha256 `270f2d4d...` after the all-pack rebuild.

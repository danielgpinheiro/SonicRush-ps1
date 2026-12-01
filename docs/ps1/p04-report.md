# P04 report - the stage, model, animation and audio packs

Status: active (P04 done 2026-11-30: stage packs with super-tiles and opacity bitmaps, backgrounds, BAC, models
with player LODs, animations, 8x-interleaved dual-layer XA, SRB banks; the optional MODELS/ANIMS console streaming
probe is the only item left out of the phase).
Scope: sonic-rush

Phase: [P04](p04-converter.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9. Work 2026-11-30,
autonomous. Every number below is measured on this machine; the packs are regenerated from the EUR ROM tree.

## What is done

| Piece | State |
|---|---|
| `tools/ps1/rushconv/` (`nds.py`, `pak.py`, `stage.py`, `audio.py`, `model.py`, `srb.py`, `cli.py`) | all 26 stage slots with map data convert |
| RPAK v1 container | section directory, per-section CRC-32, whole-pack CRC-32, 2,048-byte alignment |
| Stage sections | `INFO`, `BLKS`, `SPR1`, `LAYA`, `LAYB`, `COLH`, `COLA`, `COLX`, `SPLT`, `OBJS`, `OBJR`, `RNGS`, `RNGR`, `DECO`, `DECR`, `BGPT`, `BGMP`, `VRAM`, `CLUT`, `CHR0`, `CHRE`, `CHRO`, `BGPL`, `BGCH` |
| Super-tiles | the most frequent aligned 2x2 char quads are packed adjacently; every block tile is rewritten to the new char ids; `SPR1` carries 16 flags per 64x64 block; `64x64` blocks draw `SPRT_16` for a flagged quad and `SPRT_8` for the rest |
| Opacity bitmaps | `CHRE`/`CHRO` are 128 B each: `isEmpty` = all 16 words of the char are zero, `isOpaque` = all 16 words are non-zero |
| Water Palace CLUT | `z21`/`z22`/`z23` get the brief's `r-10, g-1` tint in BGR555, then the index-0/STP policy |
| Collision identity | `COLH/COLA/COLX` are byte-identical to the DS `.df/.di/.at` |
| PS1 palette | 256 BGR555 words: index 0 `0x0000`, every other entry STP=1 (black outlines stay opaque) |
| Character page | 65,536 B, 256x256 8bpp (DS-exact, no quantisation), char `c` at `((c%32)*8, (c/32)*8)` |
| Backgrounds | 93 `.bbg` files: 4bpp pages + 16 CLUT16 banks + tilemap (`BGCH`/`BGPL`/`BGPT`) |
| BAC atlases | 412 BACs, 4,062 images, 5,762 frames, 441 events, 177 4bpp pages, 1 px gutter |
| Models | 370: 368 `.dcm` + `son_lod`/`blz_lod`; 1,502 joints, 1,515 palette entries, 1,461 materials, 884 textures, 4,177 limbs, 113,272 vertices, 42,799 faces, 69 4bpp pages, 615 CLUTs |
| Player LODs | `son_lod` 613 faces, `blz_lod` 620 faces, joints/palette/material/UVs reused from `son`/`blz` |
| Animations | 1,598 records: 927 joint, 437 visibility, 146 material colour, 27 texture pattern, 61 texture SRT |
| Music | 12 interleaved XA files, 121 table records, 173,600 sectors, 405,529,600 B, 92 loops; Water Palace/Dead Line normal and alternate layers on channels 0/1 of one file |
| SFX | 33 FIR-pre-emphasised PS1 SRSB banks, 859 waves, 4,590,460 B; `CORE` 167,444 B (cap 196,608), every per-zone bank at or under the 149,504 B cap |
| Console acceptance | Z11.PAK through FILES.TBL, pack CRC, VRAM upload, GP0(C0h) readback, byte compare on PCSX-Redux and DuckStation |
| Not run | console streaming of `MODELS.PAK`/`ANIMS.PAK` (the P04 probe reads only `Z11.PAK` today) |

The 26 slots are the 25 map NARCs of the P02 census plus `z92` (both Extra Zone arenas carry map data). The plan's
27 and the census's 25 were estimates; the converter's 26 is the measured set, and every slot has map data. The
370 models are the 368 `.dcm` files in the DC tree (two more than the census's 366) plus the two player LODs.

## Host conversion

```
python3 tools/ps1/rushconv/cli.py all     26 stage packs + BAC + MODELS + ANIMS + MUSIC + SRB, 114.9 s
python3 tools/ps1/rushconv/cli.py check   all 26 packs and every asset verified, 27.5 s
```

`all` and `check` together take 142.4 s (< 3 minutes) and two clean `all` runs produce a byte-identical
`manifest.json` (`sha256 fbfa50df3be1575a2fc7efa6f61e7e8d8e4eea717f721210cc48a61146b899c9`); the manifest no longer
holds the wall-clock timing, so the digest is a content digest.

`check` rebuilds every pack in memory, compares its SHA-256 with the manifest, re-parses the RPAK (pack and section
CRCs), compares `COLH/COLA/COLX/SPLT` with the DS files byte for byte, checks the palette policy, the VRAM table
(bounds, no overlap), the region prefix sums and that every placement round-trips. It also validates `SPR1` (each
bit is a contiguous, aligned 2x2 quad with one flip/palette word), `CHRE`/`CHRO` sizes and the model/animation
tables.

`z11.PAK` is 317,440 B = 155 sectors; its directory:

```
INFO 36  BLKS 60,160  SPR1 940  LAYA/LAYB 37,936 each  COLH 8,192  COLA/COLX 1,024 each  SPLT 4,746
OBJS 3,360  OBJR 4,924  RNGS 1,596  RNGR 4,924  DECO 7,320  DECR 4,924  BGPT 4  BGMP 8,196
VRAM 64  CLUT 512  CHR0 65,536  CHRE 128  CHRO 128  BGPL 512  BGCH 32,768
```

Counts: 470 blocks, 280 objects, 399 rings, 915 decorations, 82x15 regions.

## Super-tile measurements

Across the 26 stage pages there are 55,013 flagged 2x2 quad occurrences, average 2,116 per stage and maximum 4,933
(`z71`). The packer chooses the highest-frequency quads first and stops when `4 x unique_quads + unique_loose_chars >
1024`; `z11` fits 41 unique quads and 858 loose chars (1,022 of 1,024 slots), `z21` 79, `z71` 84.

The opacity bitmaps cover 26,624 char slots (1,024 per stage): 8,822 are empty and 13,400 are fully opaque. The
renderer can skip empty quads and use the opaque bit for the fast sprite path without reading the tile page.

The 2x2 rewrite is a build-time permutation of the same DS 8bpp char images: no char is decoded, quantised or
redrawn. The only pixel change is the Water Palace palette tint.

## P04-B model and animation packs

`MODELS.PAK` is 5,148,672 B and holds 10 sections: `MDLH` (64 B per model), `MJNT` (64 B per joint: parent, ssc,
flags and bind t/r/s as Q12), `MPAL`, `MMAT` (28 B: texture, flags, diffuse, uv affine Q12), `MTEX` (12 B),
`MLIM` (16 B: palette, vertex/face ranges, material, visibility node), `MVTX` (20 B: SVECTOR, normal, uv in 1.11),
`MFAC` (8 B: three u8 limb-local indices), `MTPG` (69 x 32 KiB 4bpp pages) and `MTPL` (615 x 32 B CLUTs).

Every strip is expanded to triangles with alternating winding, matching the Dreamcast renderer's PVR triangle strip;
a limb holds at most 64 vertices and one palette/material/visibility node. The mixed-palette flag is set when a limb's
vertices use more than one matrix palette entry (the renderer transforms those per vertex). Positions use a
per-model power-of-two shift so the largest coordinate is at most 32,000. Model UVs reach 10.0, so they are stored
in 1.11 (0.0005 precision, 0.13 texel at 256). Nine of the 884 textures exceed 256 pixels; they are nearest-scaled into
one page. Every texture is quantised to at most 16 colours into a shared page pool and a 16-entry CLUT.

The two LODs are built from the converted `son`/`blz` limbs by edge-collapse decimation to a 600-face target; the
result is 613 and 620 faces, with the base joint, palette, material and visibility tables reused. They are the
split-screen/battle budget (DS `e_son` 615) and an optional boss/boost LOD.

`ANIMS.PAK` is 17,901,568 B. `ANMH` holds 32 B records (name, kind, frames, nodes, blob offset/size) and `ANMB` the
sample blobs. Kind 1 joint translations and scales become Q12 s32; quaternions stay 1.14 s16 and the 18-byte 1.14
matrix form is copied. Visibility bits (kind 2) are copied. Material colour, texture pattern and texture SRT samples
(kinds 3-5) are already integer and are rebased. Counts: 927 kind 1, 437 kind 2, 146 kind 3, 27 kind 4, 61 kind 5.

The checker re-parses `MODELS.PAK` and every model table: section sizes match the manifest, every joint/palette/
material/texture/limb/vertex/face range is inside its section, every limb has at most 64 vertices, every face is a
triangle whose indices are inside the limb, every vertex palette is inside the model's palette table, and every
texture rect is inside a page. For `ANIMS.PAK` it checks the record count, kinds, frame/node counts and that every
blob is inside `ANMB`.

## P04-C audio

The 93 tracks of the DC audio tree are rendered to PCM (`sseqrender aicadec` for the `.lyr` pairs, the Dreamcast
WAVs for the rest) and encoded to 37.8 kHz stereo 4-bit XA by `psxavenc`. The layout is the 8x interleave used by
the earlier ports: physical sector `r*8 + k` carries row `r` of channel `k`, so each channel gets 18.75 sectors/s,
exactly 37,800 stereo frames/s. Tracks are bin-packed per channel; the Water Palace and Dead Line normal/alternate
pairs are fixed on channels 0/1 of the same file, from row 0, so `CdlSetfilter` switches them with no seek. The two
STRM tracks are included.

`MUSIC.TBL` holds 40-byte records: slug hash, slug (24 B), file (1..12), channel (0..7), flags, sector count and
track-relative loop row (`0xFFFFFFFF` = no loop). It has 121 records for the 12 files, 92 loops; the total is 173,600
sectors = 405,529,600 B. The table's 5,880 B is its size. psxavenc leaves 24 uninitialised bytes at the end of every
2,336-byte sector; `audio.py` zeroes them, which makes the output byte-deterministic.

`.SRB` is the PS1 SRSB v3 bank set: every SWAV is decoded, FIR-pre-emphasised with the 15-tap inverse-Gaussian
filter and 3 ms limiter, and encoded by `psxavenc -t spu` with the 28-sample loop flags preserved. The 33 banks hold
859 waves in 4,590,460 B; the per-bank caps are 196,608 B (`CORE`) and 149,504 B (each zone), and every bank fits.

## Pack layout (RPAK v1)

```
0   'RPAK'
4   u16 version = 1
6   u16 section count
8   u32 total size
12  u32 pack CRC-32 (the file with these four bytes zeroed)
16  4 x u32 reserved
32  directory: count x { tag[4], u32 offset, u32 size, u32 crc32 }
```

Sections start on 2,048-byte boundaries. `VRAM` holds 16-byte entries
`{tag[4], u16 x, y, w, h, u8 bpp, u8 kind, u16 reserved}`; the upload sections sit at the tail (`CLUT`, `CHR0`,
`CHRE`, `CHRO`, background pages) so a loader can read them, DMA them and free the RAM. The character entry is
`CHR0` at (320,0) 128x256 words, 8bpp; `CLUT` at (320,480) 256x1 words; `BGPL`/`BGCH` follow when the stage has a
background.

## Console acceptance (WP4)

The `pakt` kind (`make -C ps1 TEST=1 PAK=1`, `tools/ps1/mkdisc.sh pakt`) adds `Z11.PAK` to the disc and compiles
`ps1/pakprobe.cpp`. The boot reads the pack through FILES.TBL, checks its own CRC and every directory CRC, uploads
each VRAM-table entry with psyqo's DMA upload, reads the rectangle back with GP0(C0h), compares all bytes and checks
the palette invariants.

| Emulator | Result |
|---|---|
| PCSX-Redux `-2mb` (OpenBIOS, 900 vsyncs) | pass `0xff`, fail `0`; pack `317,440` B, 24 sections, crc `2171becb`; CHR0 readback `20a07794`; CLUT `662237ee`; BG `c579d78c`; mismatches `0` |
| DuckStation `SCPH-101` (headless, fastboot) | pass `0xff`, fail `0`; the same pack/CHR0/CLUT/BG CRCs; mismatches `0` |

The CHR0 readback CRC equals the section CRC, so the whole 64 KiB character page survived the upload and readback.
The old P04 CRCs (`f72605f0`/`d7528719`) belong to the pre-super-tile pack; the section set changed, so they changed.
A 300-vsync run is still loading the pack on PCSX-Redux (the boot completed around vsync 780); the test needs 900.

The P03 release gate was re-run after these changes: PCSX `pass 0000007f fail 0`, DuckStation `pass 7f fail 0`,
1 vblank a frame. The `pakt` disc is a test-only kind; `make dist` and the release image are untouched.

## Two measured gotchas

- GPUSTAT bit 26 is **not** a data-word wait inside a `GP0(A0h)` transfer: on a spec-following GPU it reads 0 until
  the transfer ends, so waiting on it between data words deadlocks (PCSX tolerates it, DuckStation does not). Use
  psyqo's `uploadToVRAM` (DMA) or wait on bit 28.
- A `VRAM` table entry is 16 bytes. The first version used a packed 14-byte struct; the console parser read 16-byte
  strides and silently found no entries, so the test failed with `mism 0` and two zero CRCs. Fixed by making the
  entry explicitly 16 bytes with a reserved word.

## Next

1. P05: the 2D stage renderer (band lists, line-scroll parallax, `zonefx`, BAC sprites) using `SPR1`/`CHRE`/`CHRO`.
2. Optional P04 console item: stream `MODELS.PAK`/`ANIMS.PAK` through FILES.TBL and verify their pack CRCs on both
   emulators (the host `check` already validates every section).

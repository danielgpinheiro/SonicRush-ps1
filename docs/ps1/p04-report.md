# P04 report - the stage, model and animation packs (P04-A core and P04-B done; P04-C open)

Status: active (P04-A stage core, backgrounds, BAC and P04-B models/animations done; audio, super-tiles and LOD remaining)
Scope: sonic-rush

Phase: [P04](p04-converter.md). Master: `docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md` §9. Work 2026-11-30,
autonomous. Every number below is measured on this machine; the packs are regenerated from the EUR ROM tree.

## What is done

| Piece | State |
|---|---|
| `tools/ps1/rushconv/` (`nds.py`, `pak.py`, `stage.py`, `cli.py`) | all 26 stage slots with map data convert |
| RPAK v1 container | section directory, per-section CRC-32, whole-pack CRC-32, 2,048-byte alignment |
| Stage sections | `INFO`, `CLUT`, `BLKS`, `LAYA`, `LAYB`, `COLH`, `COLA`, `COLX`, `SPLT`, `OBJS`, `OBJR`, `RNGS`, `RNGR`, `DECO`, `DECR`, `VRAM`, `CHR0` |
| Collision identity | `COLH/COLA/COLX` are byte-identical to the DS `.df/.di/.at` |
| PS1 palette | 256 BGR555 words: index 0 `0x0000`, every other entry STP=1 (black outlines stay opaque) |
| Character page | 65,536 B, 256x256 8bpp (DS-exact, no quantisation), char `c` at `((c%32)*8, (c/32)*8)` |
| Console acceptance | Z11.PAK through FILES.TBL, pack CRC, VRAM upload, GP0(C0h) readback, byte compare |
| Backgrounds | 93 `.bbg` files: 4bpp pages + 16 CLUT16 banks + tilemap (`BGCH`/`BGPL`/`BGPT`) |
| BAC atlases | 412 BACs, 4,062 images, 5,762 frames, 441 events, 177 4bpp pages, 1 px gutter |
| Models | 368 DCM files: 1,502 joints, 1,515 palette entries, 1,461 materials, 884 textures, 3,906 limbs, 110,595 vertices, 64,109 faces, 69 4bpp pages, 615 CLUTs |
| Animations | 1,598 records: 927 joint, 437 visibility, 146 material colour, 27 texture pattern, 61 texture SRT |
| Music | 93 XA streams (89 BGM + 4 jingles), 77 looped, 140,936 sectors, 329,226,496 B |
| Console acceptance for MODELS/ANIMS | not run yet |
| Not yet | `.SRB` SFX banks, stage super-tile reordering, `son_lod`/`blz_lod` |

P04-C's XA music is done; the `.SRB` SFX banks and the remaining P04-B look items (decimated LOD meshes) are open. Super-tiles stay P05's measurement.

## Host conversion

```
python3 tools/ps1/rushconv/cli.py all     26 stage packs + BAC + MODELS + ANIMS, 3.4 s, manifest build/ps1/packs/manifest.json
python3 tools/ps1/rushconv/cli.py check   all 29 packs verified, 0 failed, 6.6 s
```

The 26 slots are the 25 map NARCs of the census plus `z92` (both Extra Zone arenas carry map data). Total 5.3 MiB.
`check` rebuilds every pack in memory, compares its SHA-256 with the manifest, re-parses the RPAK (pack and section
CRCs), compares `COLH/COLA/COLX/SPLT` with the DS files byte for byte, checks the palette policy, the VRAM table
(bounds, no overlap), the region prefix sums and that every placement round-trips.

`z11.PAK` is 264,192 B = 129 sectors; its directory:

```
INFO 36  CLUT 512  BLKS 60,160  LAYA/LAYB 37,936 each  COLH 8,192  COLA/COLX 1,024 each  SPLT 4,746
OBJS 3,360  OBJR 4,924  RNGS 1,596  RNGR 4,924  DECO 7,320  DECR 4,924  VRAM 32  CHR0 65,536
```

Counts: 470 blocks, 280 objects, 399 rings, 915 decorations, 82x15 regions.

## P04-B model and animation packs

`MODELS.PAK` is 5,261,312 B and holds 10 sections: `MDLH` (64 B per model), `MJNT` (64 B per joint: parent, ssc,
flags and bind t/r/s as Q12), `MPAL`, `MMAT` (28 B: texture, flags, diffuse, uv affine Q12), `MTEX` (12 B),
`MLIM` (16 B: palette, vertex/face ranges, material, visibility node), `MVTX` (20 B: SVECTOR, normal, uv in 1.11),
`MFAC` (8 B: three u8 limb-local indices), `MTPG` (69 x 32 KiB 4bpp pages) and `MTPL` (615 x 32 B CLUTs).

Every strip is expanded to triangles with alternating winding, matching the Dreamcast renderer's PVR triangle strip;
a limb holds at most 64 vertices and one palette/material/visibility node. The mixed-palette flag is set when a limb's
vertices use more than one matrix palette entry (the renderer transforms those per vertex). Positions use a
per-model power-of-two shift so the largest coordinate is at most 32,000. Model UVs reach 10.0, so they are stored
in 1.11 (0.0005 precision, 0.13 texel at 256). Nine of the 884 textures exceed 256 pixels; they are nearest-scaled into
one page. Every texture is quantised to at most 16 colours into a shared page pool and a 16-entry CLUT.

There are 368 `.dcm` files in the DC build tree, not the census's 366; all 368 convert. The two extra records and
whether any model name is a duplicate are left for the P04 console/look pass.

`ANIMS.PAK` is 17,901,568 B. `ANMH` holds 32 B records (name, kind, frames, nodes, blob offset/size) and `ANMB` the
sample blobs. Kind 1 joint translations and scales become Q12 s32; quaternions stay 1.14 s16 and the 18-byte 1.14
matrix form is copied. Visibility bits (kind 2) are copied. Material colour, texture pattern and texture SRT samples
(kinds 3-5) are already integer and are rebased. Counts: 927 kind 1, 437 kind 2, 146 kind 3, 27 kind 4, 61 kind 5.

The checker re-parses `MODELS.PAK` and every model table: section sizes match the manifest, every joint/palette/
material/texture/limb/vertex/face range is inside its section, every limb has at most 64 vertices, every face is a
triangle whose indices are inside the limb, every vertex palette is inside the model's palette table, and every
texture rect is inside a page. For `ANIMS.PAK` it checks the record count, kinds, frame/node counts and that every
blob is inside `ANMB`.

## P04-C music (XA)

The 93 rendered AICA tracks under `build/dreamcast/audio/music` are decoded to PCM by `sseqrender aicadec`, encoded
to 37.8 kHz stereo 4-bit XA by `psxavenc`, and written to `build/ps1/audio/xa/<sdat>__<name>.XA`. psxavenc leaves 24
uninitialised bytes at the end of every 2,336-byte sector; `audio.py` zeroes them, which makes the output
byte-deterministic (re-encoding `SEQ_TITLE` gives the identical file). `MUSIC.TBL` holds 40-byte records: slug hash,
slug (24 B), file (1..), XA channel (0..31), sector count and loop sector. 77 of the 93 tracks loop; the loop sector
is the manifest's loop start converted from 32,728 Hz to 37.8 kHz and floored to a sector.

The complete set is 140,936 sectors = 329,226,496 B. The table's file/channel numbering is 32 streams per file.

The brief's 8x-interleaved containers, the two-channel Water Palace / Dead Line streams (normal and underwater on
channels 0 and 1 of one file) and the two STRM tracks are **not** implemented yet; the table gives every stream its
own file and channel, which the P10 driver can use but which costs a seek on a track switch. `.SRB` is still open.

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
`{tag[4], u16 x, y, w, h, u8 bpp, u8 kind, u16 reserved}`; the upload sections sit at the tail (`CLUT`, `CHR0`) so a
loader can read them, DMA them and free the RAM. The two entries are `CHR0` at (320,0) 128x256 words, 8bpp, and
`CLUT` at (320,480) 256x1 words.

## Console acceptance (WP4)

The `pakt` kind (`make -C ps1 TEST=1 PAK=1`, `tools/ps1/mkdisc.sh pakt`) adds `Z11.PAK` to the disc and compiles
`ps1/pakprobe.cpp`. The boot reads the pack through FILES.TBL, checks its own CRC and every directory CRC, uploads
each VRAM-table entry with psyqo's DMA upload, reads the rectangle back with GP0(C0h), compares all bytes and checks
the palette invariants.

| Emulator | Result |
|---|---|
| PCSX-Redux `-2mb` (OpenBIOS) | pass `0xff`, fail `0`; pak crc `f72605f0`; CHR0 readback `d7528719`; CLUT `662237ee`; mismatches `0` |
| DuckStation `SCPH-101` (headless, fastboot) | pass `0xff`, fail `0`; the same three CRCs; mismatches `0` |

The CHR0 readback CRC equals the section CRC, so the whole 64 KiB character page survived the upload and readback.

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

1. Audio (P04-C): the 1,315 SWAVs to FIR-pre-emphasised PS1 `.SRB` banks (XA music is done).
2. `son_lod`/`blz_lod`: the 600-polygon battle/split-screen meshes (a P06 renderer-budget decision, like super-tiles).
3. Stage super-tiles: the char page is currently in DS order (SPRT_8 draws). P05's measurement decides whether the
   2x2 reorder and its SPRT_16 flags are needed.
4. Console acceptance for `MODELS.PAK` and `ANIMS.PAK` (the P04 console probe reads only `Z11.PAK` today).

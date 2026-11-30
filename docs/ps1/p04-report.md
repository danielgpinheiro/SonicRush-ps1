# P04 report - the stage pack converter and its console acceptance (P04-A, in progress)

Status: active (P04-A stage core done; P04-B/C/D remaining)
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
| Not yet | `.bbg` background section, BAC atlases, `.pm1`/`.pa1` models, XA/`.SRB` audio, super-tile reordering |

P04-B (models), P04-C (audio) and the remaining P04-A pieces (backgrounds, BAC) are still open; the phase is in
progress, not done.

## Host conversion

```
python3 tools/ps1/rushconv/cli.py all     26 packs, 0.6 s, manifest build/ps1/packs/manifest.json
python3 tools/ps1/rushconv/cli.py check   26 packs verified, 0 failed, 0.45 s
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

1. `.bbg` background section (4bpp pages + 16 CLUT16 banks + tilemap; the P05 renderer decides the draw strategy).
2. BAC atlases (`256x256` 4bpp pages, even `u`, 1 px gutter) and `.hbx` hitboxes.
3. `.pm1`/`.pa1` models and `son_lod`/`blz_lod`.
4. Audio: XA streams and the FIR-pre-emphasised `.SRB` banks.
5. Stage super-tiles: the char page is currently in DS order (SPRT_8 draws). P05's measurement decides whether the
   2x2 reorder and its SPRT_16 flags are needed.

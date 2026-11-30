#!/usr/bin/env python3
"""P01: the owner's ROM -> `extract/eur/`, the layout the repo's converters read.

The Dreamcast-port converters (`stage2dc.py`, `bac2dc.py`, `nsbmd2dc.py`, `sdatlib`,
`objdata.py`, `zonefxdata.py`, `bacos …`) read this dsd-style tree:

    extract/eur/files/<NitroFS path>       the 2,245 FNT-named files, leading "/" dropped
    extract/eur/arm9/arm9.bin              header.arm9_rom_offset, arm9_size (stored uncompressed)
    extract/eur/arm7/arm7.bin              header.arm7_rom_offset, arm7_size (stored uncompressed)
    extract/eur/arm9_overlays/ovNNN.bin    the ARM9 overlay table's files, raw FAT content at ram_address
    extract/eur/banner/{bitmap,palette}.png  the DS banner icon (32x32, 4bpp, 16 colours) and its palette, which
                                           menudata.py turns into the VMU icon (dsd writes the same two files)

`dsd` is not needed: the EUR ROM's ARM9/ARM7 and both ARM9 overlays are stored uncompressed (checked in P01:
`ffdeffe7…` ARM branches at the ARM9 offset, `flags 0` in the overlay table), so no BLZ/Huffman stage exists to
reproduce. The ROM's identity is checked against the pinned dump before anything is written, and `extract.json`
records the completion marker (hash and counts, no ROM bytes).

Nothing here is committed: `extract/` is gitignored, like every file derived from the ROM.

Usage: tools/ps1/extract_rom.py ROM [--out extract/eur] [--force]
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]  # tools/ps1/extract_rom.py -> repository root
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools"))

import manifest  # noqa: E402  (and manifest puts tools/ on sys.path for ndslib)

STAMP = "extract.json"


def write_png(path: Path, width: int, height: int, rgba: bytes) -> None:
    """A minimal RGBA8 PNG (stdlib zlib; the two files menudata.py opens with PIL)."""
    stride = width * 4
    raw = b"".join(b"\0" + rgba[y * stride:(y + 1) * stride] for y in range(height))

    def chunk(kind: bytes, body: bytes) -> bytes:
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"\x89PNG\r\n\x1a\n"
                     + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 9))
                     + chunk(b"IEND", b""))


def write_banner(rom, out: Path) -> None:
    """The DS banner icon: 32-byte header, 32x32 4bpp tiles at 0x20, 16 BGR555 colours at 0x220."""
    base = rom.header.banner_offset
    data = rom.data
    palette = []
    for i in range(16):
        v = struct.unpack_from("<H", data, base + 0x220 + 2 * i)[0]
        r = ((v >> 10) & 0x1F) << 3   # BGR555: bits 10-14 red, 5-9 green, 0-4 blue
        g = ((v >> 5) & 0x1F) << 3
        b = (v & 0x1F) << 3
        palette.append((r, g, b, 0 if i == 0 else 255))
    pixels = bytearray(32 * 32 * 4)
    tiles = base + 0x20
    for y in range(32):
        for x in range(32):
            tile = (y // 8) * 4 + (x // 8)
            byte = data[tiles + tile * 32 + (y % 8) * 4 + (x % 8) // 2]
            nib = (byte >> 4) if x & 1 else (byte & 0x0F)
            pixels[(y * 32 + x) * 4:(y * 32 + x) * 4 + 4] = bytes(palette[nib])
    write_png(out / "banner" / "bitmap.png", 32, 32, bytes(pixels))
    write_png(out / "banner" / "palette.png", 16, 1, bytes(c for p in palette for c in p))


def write_tree(rom, out: Path) -> dict:
    """Write the files/arm9/arm7/overlays tree and return the stamp."""
    files = manifest.named_files(rom)
    total = 0
    for f in files:
        dst = out / "files" / f.path.lstrip("/")
        if not dst.parent.is_dir():
            dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(rom.data[f.start:f.end])
        total += f.size

    h = rom.header
    for name, offset, size in (("arm9/arm9.bin", h.arm9_rom_offset, h.arm9_size),
                               ("arm7/arm7.bin", h.arm7_rom_offset, h.arm7_size)):
        dst = out / name
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(rom.data[offset:offset + size])

    overlays = []
    for i, ov in enumerate(rom.arm9_overlays):
        entry = rom.files[ov.file_id]
        dst = out / "arm9_overlays" / f"ov{i:03d}.bin"
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(rom.data[entry.start:entry.end])
        overlays.append({"file": dst.name, "ram_address": ov.ram_address, "size": entry.size,
                         "file_id": ov.file_id, "flags": ov.flags})

    return {
        "rom_sha1": manifest.SHA1,
        "named_files": len(files),
        "named_bytes": total,
        "arm9_size": h.arm9_size,
        "arm7_size": h.arm7_size,
        "arm9_overlays": overlays,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Extract the pinned ROM into the converters' extract/eur tree.")
    ap.add_argument("rom", help="the user's EUR ASCP ROM")
    ap.add_argument("--out", default=str(ROOT / "extract" / "eur"), help="output tree (default extract/eur)")
    ap.add_argument("--force", action="store_true", help="replace a tree made from a different ROM")
    args = ap.parse_args(argv)

    out = Path(args.out)
    try:
        rom = manifest.load_verified_rom(args.rom)
    except manifest.RomError as exc:
        print(f"extract_rom: {exc}", file=sys.stderr)
        return 2

    write_banner(rom, out)
    stamp_path = out / STAMP
    if stamp_path.is_file():
        try:
            old = json.loads(stamp_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            old = {}
        if old.get("rom_sha1") == manifest.SHA1:
            print(f"extract_rom: {out} is already the extraction of the pinned ROM "
                  f"({old.get('named_files'):,} files, {old.get('named_bytes'):,} bytes) — nothing to do")
            return 0
        if not args.force:
            print(f"extract_rom: {out} was made from another ROM; rerun with --force to replace it", file=sys.stderr)
            return 2
    elif out.is_dir() and any(out.iterdir()) and not args.force:
        print(f"extract_rom: {out} is not empty and has no {STAMP}; rerun with --force to replace it", file=sys.stderr)
        return 2

    stamp = write_tree(rom, out)
    stamp_path.write_text(json.dumps(stamp, indent=1) + "\n", encoding="utf-8")
    print(f"extract_rom: {stamp['named_files']:,} files, {stamp['named_bytes']:,} bytes, "
          f"arm9 {stamp['arm9_size']:,} B, arm7 {stamp['arm7_size']:,} B, "
          f"{len(stamp['arm9_overlays'])} ARM9 overlay(s) -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

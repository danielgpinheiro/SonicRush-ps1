"""PS1 zone-background sections (P04-A): a DS `.bbg` -> 4bpp page + 16 CLUT banks + tilemap.

The DS background is a 4bpp char set with a per-tile palette bank (bits 12-15 of each screen entry)
and a 16 x 16-colour palette.  The PS1 side keeps that structure: a 4bpp 256x256 char page
(1024 chars), the u16 tilemap unchanged, and 16 CLUT16 banks in one 256-word block, so the renderer
can pick the bank per tile or per coalesced run.  Tile index 0 of every bank is transparent; the
backdrop colour (palette entry 0 of bank 0) travels separately as a 24-bit PS1 fill colour.

A palette-only `.bbg` (the z4pn/z5pn/z7pn animation sets) contributes a 512-byte CLUT block too.
"""

from __future__ import annotations

import struct

from . import nds

HEADER = 32
CHAR_BYTES = 32          # 8x8 4bpp
PAGE_CHARS = 1024        # 32 x 32 chars = 256x256 at 4bpp
PAGE_BYTES = 32768


def parse(raw: bytes) -> dict:
    """Decode one `.bbg` header and its three compressed resources."""
    if len(raw) < HEADER or raw[:4] != b"BBG\0":
        raise ValueError("not a BBG")
    size, chr_off, scr_off, pal_off, flags, wt, ht, unk = struct.unpack_from("<IIIIIHHI", raw, 4)
    if not (0 < chr_off < len(raw) and 0 < scr_off < len(raw) and 0 < pal_off < len(raw)):
        raise ValueError("BBG sub-resource offset out of bounds")
    kind = flags & 0xF
    if kind != 1:
        raise ValueError("BBG type %d is not a 4bpp stage background" % kind)
    palette = nds.decompress(raw[pal_off:])
    if len(palette) < 512:
        raise ValueError("BBG palette is not 512 bytes")
    if chr_off == scr_off == pal_off:
        # palette-only animation BG (z4pn/z5pn/z7pn): all three offsets name the palette
        return {"chars": b"", "screen": b"", "palette": palette, "width": 0, "height": 0,
                "kind": kind, "flags": flags}
    chars = nds.decompress(raw[chr_off:])
    screen = nds.decompress(raw[scr_off:])
    if len(screen) != wt * ht * 2:
        raise ValueError("BBG screen is %d bytes, expected %d" % (len(screen), wt * ht * 2))
    if len(chars) > PAGE_CHARS * CHAR_BYTES:
        raise ValueError("BBG has %d chars, the PS1 page holds %d" % (len(chars) // CHAR_BYTES, PAGE_CHARS))
    return {"chars": chars, "screen": screen, "palette": palette, "width": wt, "height": ht,
            "kind": kind, "flags": flags}


def ps1_page(chars: bytes) -> bytes:
    """4bpp 256x256 page, char c at ((c%32)*8, (c/32)*8); the DS blob is already 4bpp packed."""
    page = bytearray(PAGE_BYTES)
    count = len(chars) // CHAR_BYTES
    for c in range(count):
        src = chars[c * CHAR_BYTES:(c + 1) * CHAR_BYTES]
        cx, cy = c % 32, c // 32
        for r in range(8):
            row = cy * 8 + r
            page[row * 128 + cx * 4: row * 128 + cx * 4 + 4] = src[r * 4:r * 4 + 4]
    return bytes(page)


def ps1_palette(pal: bytes) -> bytes:
    """16 CLUT16 banks: index 0 of each bank transparent, the other entries opaque (STP=1)."""
    out = []
    for i in range(256):
        colour = struct.unpack_from("<H", pal, i * 2)[0] & 0x7FFF
        out.append(0x0000 if i % 16 == 0 else (colour | 0x8000))
    return struct.pack("<256H", *out)


def backdrop(pal: bytes) -> int:
    """Palette entry 0 as a PS1 24-bit fill colour, 0x00BBGGRR."""
    v = struct.unpack_from("<H", pal, 0)[0] & 0x7FFF
    r = (v & 0x1F) << 3
    g = ((v >> 5) & 0x1F) << 3
    b = ((v >> 10) & 0x1F) << 3
    return ((b | b >> 5) << 16) | ((g | g >> 5) << 8) | (r | r >> 5)


def sections(bbg: bytes, extra: list[bytes]) -> list[tuple[str, bytes]]:
    """Background sections for a stage pack, in pack order (RAM first, uploads last handled by stage.py)."""
    bg = parse(bbg)
    out = [
        ("BGPT", struct.pack("<I", backdrop(bg["palette"]))),
        ("BGMP", struct.pack("<HH", bg["width"], bg["height"]) + bg["screen"]),
        ("BGPL", ps1_palette(bg["palette"])),
    ]
    if extra:
        palettes = b"".join(ps1_palette(parse(raw)["palette"]) for raw in extra)
        out.append(("BGAP", struct.pack("<H", len(extra)) + palettes))
    out.append(("BGCH", ps1_page(bg["chars"])))
    return out


def page_rect_ok(x: int, y: int, words: int, rows: int) -> bool:
    return x % 64 == 0 and 0 <= x and x + words <= 1024 and 0 <= y and y + rows <= 512

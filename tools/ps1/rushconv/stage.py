"""PS1 stage packs (P04-A): DS map/eve NARCs -> one RPAK, no runtime decoding.

Sections (see `docs/ps1/p04-report.md` for the byte layout):

    INFO  slot, map size, counts, region grid, flags
    PAL   256 x BGR555, index 0 transparent, every other entry STP=1
    BLK   u16[64] tile words per block (char id, h-flip, v-flip)
    LA/LB layer A/B: u16 w, u16 h, u16 block ids
    DF    raw 8,192-byte height/width masks (identity with the DS ROM)
    DI    raw 1,024-byte surface angles
    AT    raw 1,024-byte collision attributes
    CA    raw split-line file (u16 w, u16 h, 2 bits per block)
    OBJ   placements: 12 bytes each (absolute px, type, flags, p0..p3)
    ORJ   region prefix sums for OBJ
    RNG   4 bytes each; RRJ prefix sums
    DEC   8 bytes each; DRJ prefix sums
    VRAM  upload table: tag, x, y, w, h (VRAM words), bpp, kind
    CHR   256x256 8bpp texture page, DS char c at ((c%32)*8, (c/32)*8)

PAL and CHR are the upload sections and sit at the tail: the loader reads
them, DMAs them into VRAM and frees their RAM before it reads the rest.

The stage tileset stays DS-exact at 8bpp (zero quantisation).  P02's 4bpp
lever would rebuild this page and the palette; it is not needed by P04.
"""

from __future__ import annotations

import hashlib
import struct
from pathlib import Path

from . import bg, nds, pak

MAP_EXT = ["at", "bk", "ca", "ch", "df", "di", "pl", "a", "b"]
MAP_AT, MAP_BK, MAP_CA, MAP_CH, MAP_DF, MAP_DI, MAP_PL, MAP_A, MAP_B = range(9)
SECTOR = pak.SECTOR

INFO_FMT = "<BBBBHHHHBBBBIIIII"
INFO_SIZE = struct.calcsize(INFO_FMT)
VRAM_FMT = "<4sHHHHBBH"  # 16 bytes: tag, rect in VRAM words, depth, kind, reserved
VRAM_ENTRY = struct.calcsize(VRAM_FMT)
VRAM_KIND_TEXTURE = 0
VRAM_KIND_CLUT = 1

# The level pages and their CLUT live in the 704x512-word texture area right of
# the two 320x240 framebuffers (P02 WP2): 8bpp page 128 words wide.
CHR_RECT = ("CHR0", 320, 0, 128, 256, 8, VRAM_KIND_TEXTURE)
PAL_RECT = ("CLUT", 320, 480, 256, 1, 8, VRAM_KIND_CLUT)
# 4bpp page right of the 8bpp stage page; its 16 CLUT banks after the stage CLUT
BG_CHR_RECT = ("BGCH", 448, 0, 64, 256, 4, VRAM_KIND_TEXTURE)
BG_PAL_RECT = ("BGPL", 576, 480, 256, 1, 4, VRAM_KIND_CLUT)


def slots() -> list[tuple[int, int, int, str]]:
    """27 slots: stage = zone*3 + act, zone/act 0-based (DC `stage_slots`)."""
    out = []
    for zone in range(9):
        for act in range(3):
            stage = zone * 3 + act
            if zone <= 6:
                sid = "z%d%d" % (zone + 1, act + 1)
            elif zone == 7:
                sid = ["z81", "z82", "zf3"][act]
            else:
                sid = ["z91", "z92", None][act]
            out.append((stage, zone, act, sid))
    return out


def slot_for(sid: str) -> tuple[int, int, int, str]:
    for slot in slots():
        if slot[3] == sid:
            return slot
    raise ValueError("unknown stage id %r" % (sid,))


def available(rom: Path) -> list[tuple[int, int, int, str]]:
    narc = Path(rom) / "files" / "narc"
    return [s for s in slots() if s[3] and (narc / (s[3] + "_map.narc")).exists()]


def sha1_file(path: Path) -> str:
    return hashlib.sha1(Path(path).read_bytes()).hexdigest()


def load_map(rom: Path, sid: str) -> dict:
    files, names = nds.read_narc((Path(rom) / "files" / "narc" / (sid + "_map.narc")).read_bytes())
    if len(files) != 9:
        raise ValueError("%s_map: expected 9 files, got %d" % (sid, len(files)))
    data = {}
    for ext, raw in zip(MAP_EXT, files):
        data[ext] = nds.decompress(raw)
    data["names"] = names
    return data


def load_eve(rom: Path, sid: str) -> dict:
    files, names = nds.read_narc((Path(rom) / "files" / "narc" / (sid + "_eve.narc")).read_bytes())
    data = {"names": names, "dc": nds.decompress(files[0]), "ev": nds.decompress(files[1]),
            "rg": nds.decompress(files[2])}
    data["bbg"] = files[3] if len(files) > 3 else None
    data["bbg_name"] = names[3] if len(files) > 3 else None
    data["extra_bbg"] = [(names[i], files[i]) for i in range(4, len(files))]
    return data


def layer_words(mp: bytes) -> tuple[int, int, bytes]:
    w, h = struct.unpack_from("<HH", mp, 0)
    if 4 + w * h * 2 > len(mp):
        raise ValueError("layer map truncated")
    return w, h, mp[4:4 + w * h * 2]


def region_entries(data: bytes, entry_size: int) -> tuple[int, int, list, list]:
    """u16 cols, u16 rows, u32 offsets; per region u16 count + count entries."""
    if len(data) < 4:
        raise ValueError("region file truncated")
    cols, rows = struct.unpack_from("<HH", data, 0)
    nreg = cols * rows
    if nreg == 0 or 4 + nreg * 4 > len(data):
        raise ValueError("region table truncated")
    items = []
    counts = [0] * nreg
    for r in range(nreg):
        off = struct.unpack_from("<I", data, 4 + r * 4)[0]
        if off + 2 > len(data):
            raise ValueError("region %d offset out of bounds" % r)
        count = struct.unpack_from("<H", data, off)[0]
        if off + 2 + count * entry_size > len(data):
            raise ValueError("region %d entries out of bounds" % r)
        counts[r] = count
        for i in range(count):
            items.append((r, data[off + 2 + i * entry_size: off + 2 + (i + 1) * entry_size]))
    return cols, rows, items, counts


def prefix(counts: list[int]) -> bytes:
    starts = [0] * (len(counts) + 1)
    for i, count in enumerate(counts):
        starts[i + 1] = starts[i] + count
    return struct.pack("<%dI" % len(starts), *starts)


def ps1_palette(pl: bytes, tint: tuple[int, int, int] | None = None) -> bytes:
    """BGR555 -> PS1 BGR555 with the STP policy the brief fixes.

    Index 0 stays 0x0000 (transparent).  Every other entry is opaque: bit 15
    set, so a black outline (0x0000 RGB) becomes 0x8000 and never reads as
    transparent on the GPU.
    """
    if len(pl) < 512:
        raise ValueError("palette too short")
    out = []
    for i in range(256):
        colour = struct.unpack_from("<H", pl, i * 2)[0] & 0x7FFF
        if i == 0:
            out.append(0x0000)
            continue
        if tint is not None:
            r, g, b = colour & 0x1F, (colour >> 5) & 0x1F, (colour >> 10) & 0x1F
            r = max(0, min(31, r + tint[0]))
            g = max(0, min(31, g + tint[1]))
            b = max(0, min(31, b + tint[2]))
            colour = r | (g << 5) | (b << 10)
        out.append(colour | 0x8000)
    return struct.pack("<256H", *out)


def _entries(eve: dict, sid: str) -> dict:
    ev_cols, ev_rows, ev, ev_counts = region_entries(eve["ev"], 12)
    rg_cols, rg_rows, rg, rg_counts = region_entries(eve["rg"], 2)
    dc_cols, dc_rows, dc, dc_counts = region_entries(eve["dc"], 4)
    if (ev_cols, ev_rows) != (rg_cols, rg_rows) or (ev_cols, ev_rows) != (dc_cols, dc_rows):
        raise ValueError("%s: event region grids differ" % sid)
    objects, rings, decor = [], [], []
    for r, raw in ev:
        x, y, typ, flags, p0, p1, p2, p3, _runtime = struct.unpack("<BBHHbbBBH", raw)
        if x != 0xFF:
            objects.append((r, (r % ev_cols) * 256 + x, (r // ev_cols) * 256 + y,
                            typ, flags, p0, p1, p2, p3))
    for r, raw in rg:
        x, y = struct.unpack("<BB", raw)
        if x != 0xFF:
            rings.append((r, (r % ev_cols) * 256 + x, (r // ev_cols) * 256 + y))
    for r, raw in dc:
        x, y, typ = struct.unpack("<BBH", raw)
        if x != 0xFF:
            decor.append((r, (r % ev_cols) * 256 + x, (r // ev_cols) * 256 + y, typ))
    for name, counts, items in (("objects", ev_counts, objects), ("rings", rg_counts, rings),
                                ("decorations", dc_counts, decor)):
        if sum(counts) != len(items):
            raise ValueError("%s: %s region counts do not match" % (sid, name))
    return {"cols": ev_cols, "rows": ev_rows, "objects": objects, "rings": rings, "decor": decor,
            "obj_prefix": prefix(ev_counts), "ring_prefix": prefix(rg_counts),
            "decor_prefix": prefix(dc_counts)}


def supertiles(blocks: bytes, page: bytes) -> tuple[bytes, bytes, bytes, bytes, bytes, dict]:
    """Pack frequent 2x2 char quads into aligned SPRT_16 slots and rewrite the blocks.

    Returns (BLKS, page, SPR1 flags, isEmpty, isOpaque, stats).  A block is 64
    u16 tiles (8x8); a quad is one of its 16 2x2 cells.  Only quads whose four
    tiles share the flip/palette bits are packed.  Chars used outside a chosen
    quad get one loose copy; the page always has at most 1,024 chars.
    """
    if len(blocks) % 128 or len(page) != 65536:
        raise ValueError("supertiles: bad block or page size")
    nblocks = len(blocks) // 128
    words = [list(struct.unpack_from("<64H", blocks, b * 128)) for b in range(nblocks)]
    quads: dict[tuple, int] = {}
    for block in words:
        for y in range(4):
            for x in range(4):
                i = (y * 2) * 8 + x * 2
                ws = (block[i], block[i + 1], block[i + 8], block[i + 9])
                if any((w & 0x3FF) >= 1024 for w in ws):
                    continue
                if len({w >> 10 for w in ws}) != 1:
                    continue
                if ws[0] >> 10:
                    continue  # a flipped quad cannot be one 16x16 SPRT_16; keep it loose
                quads[tuple(ws)] = quads.get(tuple(ws), 0) + 1
    ranked = sorted(quads.items(), key=lambda e: (-e[1], e[0]))
    # Pack the most frequent quads while 4*Q + uncovered chars fits 1,024.
    chosen = []
    for key, _count in ranked:
        if 4 * (len(chosen) + 1) > 1024:
            break
        chosen.append(key)
    while True:
        packed = {key: i for i, key in enumerate(chosen)}
        covered = set()
        for block in words:
            for y in range(4):
                for x in range(4):
                    i = (y * 2) * 8 + x * 2
                    key = (block[i], block[i + 1], block[i + 8], block[i + 9])
                    if key in packed:
                        covered.update(key)
        loose = []
        for block in words:
            for w in block:
                ch = w & 0x3FF
                if ch < 1024 and ch not in covered and ch not in loose:
                    loose.append(ch)
        if 4 * len(chosen) + len(loose) <= 1024:
            break
        if not chosen:
            loose = sorted({w & 0x3FF for block in words for w in block if (w & 0x3FF) < 1024})
            break
        chosen.pop()
    packed = {key: i for i, key in enumerate(chosen)}
    new_page = bytearray(65536)
    new_id: dict[tuple, int] = {}
    char_map: dict[int, int] = {}
    inv_map = [0] * 1024

    def copy_char(dst: int, src: int) -> None:
        """De-tile one 8x8 char from the DS char-linear page into PS1 page rows.

        The source page stores char c as 64 contiguous bytes (8 rows of 8);
        the GPU samples a 256-wide page, so char c lives at (c%32)*8,
        (c//32)*8 with a 256-byte row stride.  A straight 64-byte copy puts
        each row 56 bytes too far right (the P05 stripe bug).
        """
        inv_map[dst] = src
        dx, dy = (dst % 32) * 8, (dst // 32) * 8
        for row in range(8):
            new_page[(dy + row) * 256 + dx:(dy + row) * 256 + dx + 8] = \
                page[src * 64 + row * 8:src * 64 + row * 8 + 8]
    for key, slot in packed.items():
        sx, sy = (slot % 16) * 2, (slot // 16) * 2
        base = sy * 32 + sx
        for k, ch in enumerate(key):
            dx, dy = k % 2, k // 2
            dst = base + (dx + dy * 32)
            copy_char(dst, ch & 0x3FF)
            char_map[ch & 0x3FF] = dst
        new_id[key] = base
    # loose chars into the remaining char slots (single cells, any position)
    occupied = set()
    for key in packed:
        slot = packed[key]
        sx, sy = (slot % 16) * 2, (slot // 16) * 2
        base = sy * 32 + sx
        occupied.update((base, base + 1, base + 32, base + 33))
    loose_map: dict[int, int] = {}
    free = [i for i in range(1024) if i not in occupied]
    # A loose char used with a flip samples v..v+8; v=248 wraps to 0 on the
    # GPU, so keep flipped loose chars off the last page row.
    flipped_chars = set()
    for block in words:
        for w in block:
            if w & 0xC00:
                flipped_chars.add(w & 0x3FF)
    loose_chars = []
    for block in words:
        for w in block:
            ch = w & 0x3FF
            if ch < 1024 and ch not in covered and ch not in loose_chars:
                loose_chars.append(ch)
    if len(free) < len(loose_chars):
        raise ValueError("supertiles: no room for loose chars")
    safe = [i for i in free if i // 32 < 31 and i % 32 < 31]
    edge = [i for i in free if i not in set(safe)]
    flipped_loose = [ch for ch in loose_chars if ch in flipped_chars]
    plain_loose = [ch for ch in loose_chars if ch not in flipped_chars]
    slot_iter = iter(safe[:len(flipped_loose)] + safe[len(flipped_loose):] + edge)
    assigned = {}
    for ch in flipped_loose:
        assigned[ch] = next(slot_iter)
    for ch in plain_loose:
        assigned[ch] = next(slot_iter)
    for ch in loose_chars:
        slot = assigned[ch]
        loose_map[ch] = slot
        char_map[ch] = slot
        copy_char(slot, ch)
    # rewrite tiles
    spr = bytearray()
    for block in words:
        flags = 0
        for y in range(4):
            for x in range(4):
                i = (y * 2) * 8 + x * 2
                key = (block[i], block[i + 1], block[i + 8], block[i + 9])
                if key in packed:
                    base = new_id[key]
                    high = block[i] & 0xFC00
                    block[i], block[i + 1] = base | high, (base + 1) | high
                    block[i + 8], block[i + 9] = (base + 32) | high, (base + 33) | high
                    flags |= 1 << (y * 4 + x)
                else:
                    for j in (i, i + 1, i + 8, i + 9):
                        ch = block[j] & 0x3FF
                        if ch in char_map:
                            block[j] = (block[j] & 0xFC00) | char_map[ch]
        spr += struct.pack("<H", flags)
    empty = bytearray(128)
    opaque = bytearray(128)
    for ch in range(1024):
        cx, cy = (ch % 32) * 8, (ch // 32) * 8
        cell = b"".join(new_page[(cy + row) * 256 + cx:(cy + row) * 256 + cx + 8] for row in range(8))
        if not any(cell):
            empty[ch >> 3] |= 1 << (ch & 7)
        if all(cell):
            opaque[ch >> 3] |= 1 << (ch & 7)
    out = b"".join(struct.pack("<64H", *block) for block in words)
    return (out, bytes(new_page), bytes(spr), bytes(empty), bytes(opaque),
            {"quads": len(packed), "loose": len(loose_chars), "inv_map": inv_map})


def build_sections(sid: str, rom: Path) -> list[tuple[str, bytes]]:
    """Convert one stage from the extracted ROM tree; returns RPAK sections."""
    stage, zone, act, known = slot_for(sid)
    if known != sid:
        raise ValueError("slot mismatch for %s" % sid)
    m = load_map(rom, sid)
    e = load_eve(rom, sid)
    w, h, _la = layer_words(m["a"])
    w2, h2, _lb = layer_words(m["b"])
    if (w, h) != (w2, h2):
        raise ValueError("%s: layer A/B sizes differ" % sid)
    nblocks = len(m["bk"]) // 128
    if nblocks == 0:
        raise ValueError("%s: empty block set" % sid)
    if len(m["ch"]) != 65536:
        raise ValueError("%s: char page is %d bytes, expected 65,536" % (sid, len(m["ch"])))
    if len(m["df"]) != 8192 or len(m["di"]) != 1024 or len(m["at"]) != 1024:
        raise ValueError("%s: collision files are not 8192/1024/1024 bytes" % sid)
    placements = _entries(e, sid)
    if placements["cols"] != ((w * 64 - 1) >> 8) + 1:
        raise ValueError("%s: region cols do not match the map width" % sid)
    if placements["rows"] != ((h * 64 - 1) >> 8) + 1:
        raise ValueError("%s: region rows do not match the map height" % sid)

    flags = (1 if act == 2 else 0) | (2 if e["bbg"] is not None else 0) | 4
    info = struct.pack(INFO_FMT, stage, zone, act, flags, w, h, nblocks, 1024,
                       placements["cols"], placements["rows"], 0, 0, len(placements["objects"]),
                       len(placements["rings"]), len(placements["decor"]), w * 64, h * 64)

    obj = b"".join(struct.pack("<HHHHbbBB", x, y, typ, fl, p0, p1, p2, p3)
                   for _r, x, y, typ, fl, p0, p1, p2, p3 in placements["objects"])
    ring = b"".join(struct.pack("<HH", x, y) for _r, x, y in placements["rings"])
    decor = b"".join(struct.pack("<HHHH", x, y, typ, 0) for _r, x, y, typ in placements["decor"])

    uploads = [CHR_RECT, PAL_RECT]
    blks, chr0, spr1, empty, opaque, st = supertiles(m["bk"], m["ch"])
    # Decode DS .df packed nibbles into signed int8 height/width tables and remap
    # all collision tables (COLH/COLW/COLA/COLX) into the supertile char space so
    # rlvl_map_t queries work in-place on BLKS without duplicating 60 KiB of blocks.
    inv_map = st["inv_map"]
    df_raw = m["df"]
    di_raw = m["di"]
    at_raw = m["at"]
    colh_buf = bytearray(1024 * 8)
    colw_buf = bytearray(1024 * 8)
    cola_buf = bytearray(1024)
    colx_buf = bytearray(1024)
    for dst_ch in range(1024):
        src_ch = inv_map[dst_ch]
        cola_buf[dst_ch] = di_raw[src_ch] if src_ch < len(di_raw) else 0
        colx_buf[dst_ch] = at_raw[src_ch] if src_ch < len(at_raw) else 0
        s_off = src_ch * 8
        d_off = dst_ch * 8
        for k in range(8):
            b = df_raw[s_off + k] if (s_off + k) < len(df_raw) else 0
            sb = b - 256 if b >= 128 else b
            hn = sb >> 4
            wn = b & 0xF
            if wn & 8:
                wn -= 16
            if hn == -8:
                hn = 8
            if wn == -8:
                wn = 8
            colh_buf[d_off + k] = hn & 0xFF
            colw_buf[d_off + k] = wn & 0xFF
    tint = (-10, -1, 0) if zone == 1 else None   # the brief's Water Palace CLUT tint
    tail: list[tuple[str, bytes]] = [("CLUT", ps1_palette(m["pl"], tint)), ("CHR0", chr0),
                                     ("CHRE", empty), ("CHRO", opaque)]
    bg_sections: list[tuple[str, bytes]] = []
    if e["bbg"] is not None:
        bg_sections = bg.sections(e["bbg"], [raw for _name, raw in e["extra_bbg"]])
        uploads += [BG_CHR_RECT, BG_PAL_RECT]
        # BGPL/BGCH are VRAM uploads too: keep them after the stage uploads
        tail += [sec for sec in bg_sections if sec[0] in ("BGPL", "BGCH")]
        bg_sections = [sec for sec in bg_sections if sec[0] not in ("BGPL", "BGCH")]
    vram = b"".join(struct.pack(VRAM_FMT, tag.encode(), *rect, 0)
                    for tag, *rest in uploads for rect in [rest])

    return [
        ("INFO", info),
        ("BLKS", blks),
        ("SPR1", spr1),
        ("LAYA", m["a"]),
        ("LAYB", m["b"]),
        ("COLH", bytes(colh_buf)),
        ("COLW", bytes(colw_buf)),
        ("COLA", bytes(cola_buf)),
        ("COLX", bytes(colx_buf)),
        ("SPLT", m["ca"]),
        ("OBJS", obj),
        ("OBJR", placements["obj_prefix"]),
        ("RNGS", ring),
        ("RNGR", placements["ring_prefix"]),
        ("DECO", decor),
        ("DECR", placements["decor_prefix"]),
        *bg_sections,
        ("VRAM", vram),
        *tail,
    ]


def convert(sid: str, rom: Path) -> bytes:
    return pak.build(build_sections(sid, rom))


def describe(sid: str, rom: Path) -> dict:
    """Manifest record for one stage, from the same parse the pack uses."""
    stage, zone, act, _ = slot_for(sid)
    m = load_map(rom, sid)
    e = load_eve(rom, sid)
    w, h, _ = layer_words(m["a"])
    p = _entries(e, sid)
    data = convert(sid, rom)
    return {
        "id": sid, "stage": stage, "zone": zone, "act": act,
        "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        "size_blocks": [w, h], "size_px": [w * 64, h * 64],
        "num_blocks": len(m["bk"]) // 128, "num_chars": 1024,
        "region_grid": [p["cols"], p["rows"]],
        "counts": {"objects": len(p["objects"]), "rings": len(p["rings"]),
                   "decorations": len(p["decor"])},
        "background": e["bbg_name"],
        "sources": {sid + "_map.narc": sha1_file(Path(rom) / "files" / "narc" / (sid + "_map.narc")),
                    sid + "_eve.narc": sha1_file(Path(rom) / "files" / "narc" / (sid + "_eve.narc"))},
    }

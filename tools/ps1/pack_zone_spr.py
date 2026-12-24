#!/usr/bin/env python3
"""P11: Pack ANY Sonic Rush zone's (Zones 1..7 + z81..z92) object BACs + stage UI BACs + data tables
into one PS1 RPAK (Z<N>SPR.PAK).

Usage:
    pack_zone_spr.py OUT.PAK --zone 1..7 [--stage z21]

Sections emitted:
    VFS0  read-only virtual file table {fnv1a_path_hash, offset, size} + raw files:
            objdata.bin (trimmed to this zone's 2 or 3 stage slots: act0, act1, [z8x/z9x]),
            palanim.bin, uidata.bin, navidata.bin, zonefx.bin, <id>/frames.bin, hbx/<id>.hbx
    STBL  PS1 sprite atlas lookup table (identical layout to ps1_spr.cpp)
    SPPG  (TAIL - streamed to VRAM then reclaimed!) N x 32 KiB 4bpp 256x256 PS1 texture pages
    SPCL  (TAIL - streamed to VRAM then reclaimed!) M x 32 B PS1 BGR555 16-color CLUTs
"""
import hashlib
import struct
import sys
from pathlib import Path

PAGE = 256
PAGE_BYTES = 32768
CLUT_BYTES = 32
MAX_PAGES = 14   # 14 disjoint 256x256 4bpp slots in 1 MiB VRAM
MAX_CLUTS = 120  # rows 499..504 (20 CLUTs/row)

# Exact mapping from Zone 1..7 -> list of (stage_id, rlvl_stage_index)
ZONE_STAGES: dict[int, list[tuple[str, int]]] = {
    1: [("z11", 0), ("z12", 1), ("z81", 21)],
    2: [("z21", 3), ("z22", 4)],
    3: [("z31", 6), ("z32", 7), ("z82", 22)],
    4: [("z41", 9), ("z42", 10), ("z91", 24)],
    5: [("z51", 12), ("z52", 13), ("z92", 25)],
    6: [("z61", 15), ("z62", 16)],
    7: [("z71", 18), ("z72", 19)],
}

# OBJ_BAC_* indices matching dreamcast/game/objects/obj_types.h (1:1 with objdata.bin v4 nslots=152)
BAC = {
    "RING": 0, "SPRING": 1, "DASH_P": 2, "DASH_C": 3, "DASH_CT": 4, "ITEMBOX": 5, "NEEDLE": 6,
    "GOALRING": 7, "MARKER": 8, "EGGPAWN": 9, "EGGPAWN_M": 10, "ZAKO_BOMB": 11, "HAHEN": 12,
    "PLAYER": 13, "TRAMPOLINE": 14, "BEND_STICK": 15, "ROCK_BREAK": 16, "ROPE": 17,
    "ROPE_C_LAND": 18, "ROPE_C_SPRING": 19, "ROPE_C": 20, "JUMP_PEDESTAL": 21, "FLOOR_BREAK": 22,
    "LAND": 23, "WALL_BREAK": 24, "IRON_BALL": 25, "SPECIAL": 26, "CARGO": 27, "FLAPPER": 28,
    "EGG_DIVER": 29, "DEC_FLOWER": 30, "DEC_VINE": 31, "DEC_BIRD_NEST": 32, "DEC_BIRD": 33,
    "DEC_LEAF": 34, "EFF_FOUND": 35, "EFF_BRAKE": 36, "ANIMAL01": 37,
    # Zone 2 (Water Palace): ANIMAL01..ANIMAL16 = 37..52
    "LAND_UNREST": 53, "WHEEL2D": 54, "MINE": 55, "BUBBLE": 56, "WATER_JET": 57,
    "KURAGEN_BOMB": 58, "KURAGEN_BLITZ": 59, "EGG_LANCER": 60, "EFF_WATER": 61,
    "EFF_WATER_GMK": 62, "FIX_MOJI": 63, "DEC_FOUNTAIN": 64, "WATER_FALL": 65,
    "GMK_WHEEL": 66, "DEC_ALGAE": 67, "DEC_CORAL": 68, "DEC_FISH": 69,
    # Zone 3 (Mirage Road)
    "EGG_BISHOP": 70, "EGG_HAMMER": 71, "HAND2D": 72, "ROCK": 73, "SAND_SLIDER": 74,
    "EFF_SAND": 75, "EFF_SHADOW": 76, "GMK_RAIL": 77, "GMK_WALL": 78, "GMK_HAND": 79,
    "DEC_SAND": 80, "DEC_DECORA": 81, "DEC_RELIEF": 82, "DEC_STATUE": 83, "DEC_TORCH": 84,
    "DEC_CANOPS": 85, "DEC_BED": 86, "DEC_BOX": 87, "DEC_TABLE_WATER": 88, "EFF_ENTRANCE": 89,
    "GMK_RAIL6": 90,
    # Zone 4 (Night Carnival)
    "CRANE_SLIDE": 91, "NEON_ROUTE": 92, "SHOOTER": 93, "SWING_SKY": 94, "SWITCH": 95,
    "FIX_INFORMATION": 96, "DEC_SONIC_NEON": 97, "DEC_NEON_FLOOR": 98, "DEC_NEON_LAND": 99,
    "DEC_SWING_SKY_HANG": 100, "DEC_NEON_BALL": 101, "DEC_NEON_PILLAR": 102, "DEC_LIGHT4": 103,
    "DEC_NEON_BALL2": 104, "DEC_NEON_STAR": 105,
    # Zone 6 (Altitude Limit)
    "GLIDER": 106, "NEEDLE_G": 107, "PARACHUTE": 108, "SAUCER": 109, "CLOUD_3": 110,
    "RING_GRAIDER": 111, "FLAPPER3D": 112, "DEC_CLOUD": 113, "DEC_CLOUD_W": 114,
    "DEC_INNER_PILLAR": 115, "DEC_PROPELLER": 116, "DEC_JET": 117, "DEC_LIGHT": 118, "DEC_LASER": 119,
    # Zone 5 (Huge Crisis)
    "CRANE": 120, "PIPE": 121, "PISTON": 122, "VALVE": 123, "JET_CATAPULT": 124,
    "EFF_JET": 125, "EFF_STEAM": 126, "DEC_PIPE": 127, "DEC_PLANE": 128,
    # Zone 7 (Dead Line)
    "AIR": 129, "CANNON": 130, "DUCT": 131, "ROCKET": 132, "SWING": 133, "DEC_ARROW": 134,
    # Enemies
    "EGG_SF": 135, "EGG_SOLID": 136, "GUN_HUNTER": 137, "RHINO": 138, "EGG_BUNNY": 139,
    "EGG_FLAPPER_LASER": 140, "BOMB_HAWK": 141, "FLAPPER_BAT": 142, "FLAPPER_CANNON": 143, "FALCO": 144,
    # Player effects + VS + Special
    "EFF_BOOST": 145, "EFF_SPIN1": 146, "EFF_SPIN2": 147, "EFF_TRICK": 148,
    "EFF_VS": 149, "FIX_VS": 150, "EFF_SPECIAL": 151,
}


def obj_type_slots(t: int, zone0: int) -> list[int]:
    """Exact mirror of dreamcast/game/objects/obj_manager.c:type_slots()."""
    o: list[int] = []
    if t <= 0x01 or t == 0x03 or (0x07 <= t <= 0x0A) or (0x0D <= t <= 0x0F) or t in (0x14, 0x15):
        m = {3: "EGG_LANCER", 7: "EGG_BISHOP", 0x15: "EGG_BISHOP", 8: "EGG_HAMMER",
             9: "EGG_SF", 0xA: "EGG_SOLID", 0xD: "GUN_HUNTER", 0xE: "RHINO", 0xF: "EGG_BUNNY"}
        o.append(BAC[m.get(t, "EGGPAWN")])
        if t == 0xE:
            o.append(BAC["EFF_BRAKE"])
        o.append(BAC["EGGPAWN_M"] if t == 1 else BAC["EFF_FOUND"])
        if t in (0x14, 0x15, 7):
            o.append(BAC["EFF_SHADOW"])
    elif t in (0x02, 0x04, 0x0B, 0x0C, 0x10, 0x11, 0x12):
        m = {4: "EGG_DIVER", 0xB: "EGG_FLAPPER_LASER", 0xC: "BOMB_HAWK",
             0x10: "FLAPPER_BAT", 0x11: "FLAPPER_CANNON", 0x12: "FALCO"}
        o.append(BAC[m.get(t, "FLAPPER")])
        o.append(BAC["EFF_FOUND"])
        if t == 0xC:
            o += [BAC["ZAKO_BOMB"], BAC["HAHEN"]]
    elif 0x2B <= t <= 0x31:
        o.append(BAC["ITEMBOX"])
    elif (0x43 <= t <= 0x4C) or t == 0xE0:
        o.append(BAC["SPRING"])
    elif (0x4D <= t <= 0x50) or t in (0x5D, 0x5E):
        o.append(BAC["NEEDLE"])
    elif t == 0x5C or (0x5F <= t <= 0x62) or (0x98 <= t <= 0x9B):
        o.append(BAC["DASH_P"])
    elif (0x63 <= t <= 0x66) or (0x6A <= t <= 0x6D):
        o += [BAC["DASH_C"], BAC["DASH_CT"]]
    elif t == 0x6E:
        o.append(BAC["MARKER"])
    elif t == 0x71:
        o.append(BAC["GOALRING"])
    elif t in (0x51, 0x52, 0x53, 0x54, 0x76, 0xAF, 0xEF, 0xAA):
        o.append(BAC["FLOOR_BREAK"] if t == 0x76 else BAC["LAND"])
    elif t == 0x55:
        o.append(BAC["TRAMPOLINE"])
    elif t in (0x56, 0x57):
        o.append(BAC["BEND_STICK"])
    elif t == 0x58:
        o.append(BAC["ROPE"])
    elif t == 0x67:
        o.append(BAC["JUMP_PEDESTAL"])
    elif t == 0x6F:
        o.append(BAC["ROCK_BREAK"])
    elif t == 0x77:
        o.append(BAC["WALL_BREAK"])
    elif t in (0x78, 0x79):
        o.append(BAC["IRON_BALL"])
    elif t == 0x7A:
        o += [BAC["ROPE_C"], BAC["ROPE_C_LAND"], BAC["ROPE_C_SPRING"], BAC["SPRING"]]
    elif t == 0x9E:
        o += [BAC["SPECIAL"], BAC["CARGO"], BAC["EFF_SPECIAL"]]
    elif t == 0xDF:
        o.append(BAC["EGGPAWN_M"])
    elif t in (0x05, 0x06):
        o += [BAC["KURAGEN_BOMB"], BAC["KURAGEN_BLITZ"]]
    elif t in (0x7D, 0x80):
        o.append(BAC["EFF_WATER_GMK"])
    elif t == 0x7F:
        o += [BAC["MINE"], BAC["FIX_MOJI"]]
    elif t == 0x81:
        o.append(BAC["LAND_UNREST"])
    elif t == 0x82:
        o += [BAC["WHEEL2D"], BAC["BUBBLE"]]
    elif t in (0x84, 0xE8, 0xE9, 0xEA):
        o.append(BAC["BUBBLE"])
    elif t in (0x85, 0x86, 0x87):
        o.append(BAC["WATER_JET"])
    elif t == 0x7B:
        o.append(BAC["EFF_WATER"])
    elif t == 0x88:
        o.append(BAC["GMK_RAIL6"] if zone0 == 5 else BAC["GMK_RAIL"])
    elif t == 0x89:
        o.append(BAC["CARGO"])
    elif t == 0x8A:
        o.append(BAC["HAND2D"])
    elif t == 0x8B:
        o += [BAC["EFF_SHADOW"], BAC["ZAKO_BOMB"]]
    elif t in (0x8C, 0x8D, 0x8E, 0x8F):
        if t == 0x8E:
            o.append(BAC["GMK_WALL"])
        if t == 0x8D:
            o += [BAC["EFF_ENTRANCE"], BAC["EGGPAWN"], BAC["EGG_HAMMER"]]
    elif t in (0x90, 0x91):
        o += [BAC["SAND_SLIDER"], BAC["EFF_SAND"]]
    elif t == 0x92:
        o += [BAC["ROCK"], BAC["EFF_SHADOW"]]
    elif t == 0xE4:
        o.append(BAC["EGG_BISHOP"])
    elif t == 0xA9:
        o.append(BAC["EFF_SAND"])
    elif t == 0xAE:
        o.append(BAC["CRANE_SLIDE"])
    elif t in (0xBB, 0xBC):
        o.append(BAC["SHOOTER"])
    elif t == 0xBD:
        o += [BAC["SWING_SKY"], BAC["FIX_INFORMATION"]]
    elif t in (0xBE, 0xBF):
        o.append(BAC["SWITCH"])
    elif t in (0xC0, 0xC1):
        o.append(BAC["NEON_ROUTE"])
    elif t == 0xB5:
        o.append(BAC["GLIDER"])
    elif t in (0xB1, 0xB2):
        o.append(BAC["NEEDLE_G"])
    elif t == 0xB4:
        o.append(BAC["PARACHUTE"])
    elif t == 0xB3:
        o += [BAC["SAUCER"], BAC["ZAKO_BOMB"], BAC["HAHEN"]]
    elif t in (0x13, 0xB8, 0xB9, 0xBA):
        o.append(BAC["FLAPPER3D"] if t == 0x13 else (BAC["RING_GRAIDER"] if t == 0xB8 else BAC["CLOUD_3"]))
    elif t == 0xC7:
        o.append(BAC["DEC_CLOUD_W"])
    elif t in (0xA0, 0xA1):
        o.append(BAC["PISTON"])
    elif t in (0xA2, 0xA3, 0xA4, 0xA5):
        o += [BAC["VALVE"], BAC["EFF_STEAM"]]
    elif t in (0xA6, 0xAB, 0xAC, 0xAD):
        o.append(BAC["PIPE"])
    elif t == 0xA7:
        o += [BAC["JET_CATAPULT"], BAC["EFF_JET"], BAC["HAHEN"]]
    elif t in (0xA8, 0xED, 0xEE):
        o.append(BAC["CRANE"])
    elif t == 0xF1:
        o.append(BAC["EFF_STEAM"])
    elif t == 0x93:
        o += [BAC["ROCKET"], BAC["ZAKO_BOMB"], BAC["HAHEN"]]
    elif t == 0x94:
        o.append(BAC["AIR"])
    elif t == 0x95:
        o += [BAC["CANNON"], BAC["ZAKO_BOMB"]]
    elif t == 0x96:
        o += [BAC["SWING"], BAC["FIX_INFORMATION"]]
    elif t == 0x97:
        o.append(BAC["DUCT"])
    return o


def dec_type_slots(t: int) -> list[int]:
    """Exact mirror of dreamcast/game/objects/obj_decor.c:dec_type_slots()."""
    if t <= 0x0E or t == 0x87:
        return [BAC["ANIMAL01"] + (0xF if t == 0x87 else t)]
    if 0x0F <= t <= 0x18: return [BAC["DEC_FLOWER"]]
    if (0x19 <= t <= 0x34) or (0x3B <= t <= 0x40): return [BAC["DEC_VINE"]]
    if t == 0x3A: return [BAC["DEC_BIRD_NEST"]]
    if t in (0x35, 0x36): return [BAC["DEC_LEAF"]]
    if 0x37 <= t <= 0x39: return [BAC["DEC_BIRD"]]
    if t == 0x41: return [BAC["DEC_FOUNTAIN"]]
    if (0x42 <= t <= 0x44) or t == 0xF1: return [BAC["WATER_FALL"]]
    if t in (0x4D, 0x4E): return [BAC["GMK_WHEEL"]]
    if t in (0x4F, 0x50, 0x90): return [BAC["EFF_WATER_GMK"]]
    if 0x9D <= t <= 0xA0: return [BAC["DEC_ALGAE"]]
    if 0xA1 <= t <= 0xA4: return [BAC["DEC_CORAL"]]
    if 0xA5 <= t <= 0xAE: return [BAC["DEC_FISH"]]
    if t in (0x54, 0x55, 0x5F, 0x60): return [BAC["DEC_STATUE"]]
    if 0x64 <= t <= 0x66: return [BAC["GMK_HAND"]]
    if t in (0x56, 0x57): return [BAC["DEC_RELIEF"]]
    if t in (0x58, 0x59): return [BAC["DEC_BED"]]
    if 0x5A <= t <= 0x5D: return [BAC["DEC_CANOPS"]]
    if t == 0x5E: return [BAC["DEC_BOX"]]
    if t == 0x61: return [BAC["DEC_TORCH"]]
    if t in (0x62, 0x63): return [BAC["DEC_DECORA"]]
    if 0x45 <= t <= 0x49: return [BAC["GMK_RAIL"]]
    if 0x4A <= t <= 0x4C: return [BAC["DEC_SAND"]]
    if t == 0x53: return [BAC["DEC_TABLE_WATER"]]
    if 0xAF <= t <= 0xC2: return [BAC["DEC_NEON_FLOOR"]]
    if t == 0xC3: return [BAC["DEC_NEON_BALL"]]
    if t == 0xC4: return [BAC["DEC_NEON_PILLAR"]]
    if t == 0xD8: return [BAC["DEC_LIGHT4"]]
    if (0xD9 <= t <= 0xDB) or t == 0xE2: return [BAC["DEC_SWING_SKY_HANG"]]
    if t in (0xE3, 0xE4): return [BAC["DEC_NEON_LAND"]]
    if t == 0xE8: return [BAC["DEC_NEON_BALL2"]]
    if t in (0xE9, 0xEA): return [BAC["DEC_NEON_STAR"]]
    if 0xEB <= t <= 0xEF: return [BAC["DEC_SONIC_NEON"]]
    if t == 0xCF: return [BAC["CRANE_SLIDE"]]
    if 0x67 <= t <= 0x86: return [BAC["DEC_PIPE"]]
    if 0x88 <= t <= 0x8F: return [BAC["DEC_ARROW"]]
    if 0x91 <= t <= 0x94: return [BAC["DEC_PLANE"]]
    if (0x96 <= t <= 0x9B) or (0xDC <= t <= 0xE1): return [BAC["DEC_CLOUD"]]
    if t == 0x95: return [BAC["DEC_INNER_PILLAR"]]
    if t == 0x9C: return [BAC["DEC_PROPELLER"]]
    if t == 0xC5: return [BAC["DEC_JET"]]
    if (0xC6 <= t <= 0xCE) or t in (0xD6, 0xD7): return [BAC["GMK_RAIL6"]]
    if 0xD0 <= t <= 0xD5: return [BAC["DEC_LIGHT"]]
    if 0xE5 <= t <= 0xE7: return [BAC["DEC_LASER"]]
    return []


def fnv1a(s: str) -> int:
    h = 2166136261
    for b in s.encode("latin-1"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def write_pak(items: list[tuple[str, bytes]]) -> bytes:
    hdr = 32 + len(items) * 16
    off = (hdr + 2047) & ~2047
    ents = []
    for tag, data in items:
        ents.append((tag, off, len(data)))
        off += (len(data) + 2047) & ~2047
    out = bytearray(off)
    struct.pack_into("<4sHHII", out, 0, b"RPAK", 1, len(items), off, 0)
    dmap = dict(items)
    for i, (tag, o, ln) in enumerate(ents):
        struct.pack_into("<4sII", out, 32 + i * 16, tag.encode(), o, ln)
        out[o:o + ln] = dmap[tag]
    return bytes(out)


def read_rpak_sec(pak: bytes, tag: bytes) -> bytes | None:
    n = struct.unpack_from("<H", pak, 6)[0]
    for i in range(n):
        t, off, sz = struct.unpack_from("<4sII", pak, 32 + i * 16)
        if t == tag:
            return pak[off:off + sz]
    return None


def argb1555_to_ps1(c: int) -> int:
    if not (c & 0x8000):
        return 0x0000
    r = (c >> 10) & 31
    g = (c >> 5) & 31
    b = c & 31
    return 0x8000 | (b << 10) | (g << 5) | r


def bgr555_to_ps1(c: int) -> int:
    return 0x8000 | (c & 0x7FFF)


def twiddle_idx(x: int, y: int, w: int, h: int) -> int:
    s = w if w < h else h
    blk = (x // s) if w > h else (y // s)
    x %= s
    y %= s
    m = 0
    bit = 0
    while (1 << bit) < s:
        m |= ((y >> bit) & 1) << (2 * bit) | ((x >> bit) & 1) << (2 * bit + 1)
        bit += 1
    return blk * s * s + m


def quantize_argb1555(pixels: list[int]) -> tuple[list[int], list[int]]:
    hist: dict[int, int] = {}
    for c in pixels:
        if c & 0x8000:
            p = argb1555_to_ps1(c)
            hist[p] = hist.get(p, 0) + 1
    if len(hist) <= 15:
        chosen = sorted(hist.keys())
    else:
        boxes = [[((c & 31, (c >> 5) & 31, (c >> 10) & 31, c), w) for c, w in hist.items()]]
        while len(boxes) < 15:
            best_i, best_span, best_ax = -1, -1, 0
            for i, box in enumerate(boxes):
                if len(box) < 2:
                    continue
                tot = sum(w for _, w in box)
                for ax in range(3):
                    vals = [t[ax] for t, _ in box]
                    span = (max(vals) - min(vals)) * tot
                    if span > best_span:
                        best_i, best_span, best_ax = i, span, ax
            if best_i < 0:
                break
            box = boxes.pop(best_i)
            box.sort(key=lambda e: (e[0][best_ax], e[0][3]))
            tot = sum(w for _, w in box)
            acc, cut = 0, 1
            for cut in range(1, len(box)):
                acc += box[cut - 1][1]
                if acc * 2 >= tot:
                    break
            boxes.append(box[:cut])
            boxes.append(box[cut:])
        chosen = []
        for box in boxes:
            tot = sum(w for _, w in box) or 1
            r = int(round(sum(t[0] * w for t, w in box) / tot))
            g = int(round(sum(t[1] * w for t, w in box) / tot))
            b = int(round(sum(t[2] * w for t, w in box) / tot))
            chosen.append(0x8000 | (b << 10) | (g << 5) | r)
    clut = [0x0000] + chosen + [0x0000] * (15 - len(chosen))
    ctriples = [(c & 31, (c >> 5) & 31, (c >> 10) & 31) for c in chosen]
    cmap: dict[int, int] = {}
    for c in hist:
        if c in chosen:
            cmap[c] = chosen.index(c) + 1
        else:
            r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
            best = min(range(len(chosen)),
                       key=lambda i: abs(r - ctriples[i][0]) + abs(g - ctriples[i][1]) + abs(b - ctriples[i][2]))
            cmap[c] = best + 1
    out = [0 if not (c & 0x8000) else cmap[argb1555_to_ps1(c)] for c in pixels]
    return clut, out


class PagePacker:
    """MaxRects Best-Short-Side-Fit 4bpp 256x256 page packer (keeps x+pw <= 254, y+h <= 255)."""
    def __init__(self, by_area: bool = False):
        self.by_area = by_area      # the place with the least area left over, not the shortest side: tighter for some sets
        self.pages: list[bytearray] = []
        self.free: list[list[tuple[int, int, int, int]]] = []  # per page: [(x, y, w, h), ...]
        self.cache: dict[bytes, tuple[int, int, int]] = {}

    def _split_free(self, pi: int, px: int, py: int, pw: int, ph: int):
        new_free: list[tuple[int, int, int, int]] = []
        for fx, fy, fw, fh in self.free[pi]:
            if px >= fx + fw or px + pw <= fx or py >= fy + fh or py + ph <= fy:
                new_free.append((fx, fy, fw, fh))
                continue
            if px > fx:
                new_free.append((fx, fy, px - fx, fh))
            if px + pw < fx + fw:
                nx = (px + pw + 1) & ~1
                if nx < fx + fw:
                    new_free.append((nx, fy, fx + fw - nx, fh))
            if py > fy:
                new_free.append((fx, fy, fw, py - fy))
            if py + ph < fy + fh:
                new_free.append((fx, py + ph, fw, fy + fh - (py + ph)))
        # Prune rectangles wholly contained inside another free rectangle
        pruned: list[tuple[int, int, int, int]] = []
        for i, a in enumerate(new_free):
            if a[2] < 2 or a[3] < 1:
                continue
            contained = False
            for j, b in enumerate(new_free):
                if i != j and b[0] <= a[0] and b[1] <= a[1] and b[0] + b[2] >= a[0] + a[2] and b[1] + b[3] >= a[1] + a[3]:
                    contained = True
                    break
            if not contained:
                pruned.append(a)
        self.free[pi] = pruned

    def add(self, w: int, h: int, indices: list[int]) -> tuple[int, int, int]:
        pw = (w + 1) & ~1
        if pw > PAGE or h > PAGE:
            raise ValueError(f"sprite image {w}x{h} exceeds 256x256 PS1 page")
        raw = bytearray((pw // 2) * h)
        for row in range(h):
            dst = row * (pw // 2)
            for col in range(0, w, 2):
                lo = indices[row * w + col] & 0xF
                hi = (indices[row * w + col + 1] & 0xF) if (col + 1 < w) else 0
                raw[dst + (col >> 1)] = lo | (hi << 4)
        key = hashlib.sha1(struct.pack("<HH", pw, h) + raw).digest()
        if key in self.cache:
            return self.cache[key]
        best = None
        best_score = (10**9, 10**9)
        for pi, rects in enumerate(self.free):
            for fx, fy, fw, fh in rects:
                # Keep u+w <= 255 (except full-256px banners which sit at x=0 and clamp u1=255)
                if pw <= fw and h <= fh and (fx == 0 or fx + pw <= PAGE - 2) and (fy == 0 or fy + h <= PAGE - 1):
                    short_s = min(fw - pw, fh - h)
                    long_s = max(fw - pw, fh - h)
                    sc = (fw * fh - pw * h, short_s) if self.by_area else (short_s, long_s)
                    if sc < best_score:
                        best_score = sc
                        best = (pi, fx, fy)
        if best is None:
            pi = len(self.pages)
            self.pages.append(bytearray(PAGE_BYTES))
            self.free.append([(0, 0, PAGE, PAGE)])
            best = (pi, 0, 0)
        p, x, y = best
        self._split_free(p, x, y, pw, h)
        stride = pw // 2
        for row in range(h):
            off = (y + row) * (PAGE // 2) + (x >> 1)
            self.pages[p][off:off + stride] = raw[row * stride:(row + 1) * stride]
        self.cache[key] = best
        return best


def trim_objdata_for_stages(raw: bytes, stage_indices: list[int]) -> tuple[bytes, int, int, int]:
    """Trim ROBJ v4 objdata.bin to the specified stage indices (in order -> slots 0..len-1)."""
    magic, ver, nslots, nstages, idlen = struct.unpack_from("<4sHHHH", raw, 0)
    if magic != b"ROBJ" or ver != 4:
        raise SystemExit(f"bad objdata.bin: {magic} v{ver}")
    sizes = [0xF2, 2, 8, 8, 0x68, 384, 24, 16, 4, 28, 48, 0xF2, 16, 32, 32, 48]
    off = 12
    for sz in sizes:
        off += sz
        off = (off + 3) & ~3
    hdr_and_tables = bytearray(raw[:off])
    keep_n = len(stage_indices)
    struct.pack_into("<H", hdr_and_tables, 8, keep_n)

    ids_table_off = off
    slot_ids = bytearray()
    for st in stage_indices:
        base = ids_table_off + st * nslots * idlen
        slot_ids += raw[base:base + nslots * idlen]

    df_tab_off = ids_table_off + nstages * nslots * idlen
    old_offs = struct.unpack_from(f"<{nstages + 1}I", raw, df_tab_off)
    df_blobs = [raw[old_offs[st]:old_offs[st + 1]] for st in stage_indices]
    new_df_base = len(hdr_and_tables) + len(slot_ids) + (keep_n + 1) * 4
    new_offs = []
    cur = new_df_base
    for b in df_blobs:
        new_offs.append(cur)
        cur += len(b)
    new_offs.append(cur)

    out = bytes(hdr_and_tables) + bytes(slot_ids) + struct.pack(f"<{keep_n + 1}I", *new_offs) + b"".join(df_blobs)
    return out, off, nslots, idlen


def load_bac_images(spr_dir: Path):
    fb = (spr_dir / "frames.bin").read_bytes()
    magic, ver, npg, nimg, nanm, nfrm = struct.unpack_from("<4sHHHHH", fb, 0)
    if magic != b"DSPR" or ver != 1:
        raise ValueError(f"bad frames.bin in {spr_dir}")
    pages_wh = [struct.unpack_from("<HH", fb, 16 + i * 4) for i in range(npg)]
    img_off = 16 + npg * 4
    imgs = [struct.unpack_from("<HHHHHhhH", fb, img_off + i * 16) for i in range(nimg)]

    pal_path = spr_dir / "palettes.bin"
    page_fmt = [0] * npg
    pals_ps1: list[list[int]] = []
    img_pal = [0xFFFF] * nimg
    anim_pal = [0xFFFF] * nanm
    if pal_path.exists():
        pb = pal_path.read_bytes()
        if pb[:4] == b"DCPL":
            _m, _v, p_npg, p_nimg, p_nanm, p_npal = struct.unpack_from("<4sHHHHH", pb, 0)
            page_fmt = list(pb[16:16 + p_npg])
            o = 16 + ((p_npg + 3) & ~3)
            for pi in range(p_npal):
                raw_p = struct.unpack_from("<16H", pb, o + pi * 32)
                pals_ps1.append([0x0000] + [argb1555_to_ps1(c) for c in raw_p[1:]])
            o += 32 * p_npal + 2 * p_npal
            img_pal = list(struct.unpack_from(f"<{p_nimg}H", pb, o))
            o += 2 * p_nimg
            anim_pal = list(struct.unpack_from(f"<{p_nanm}H", pb, o))

    src_pt4 = [None] * npg
    src_argb = [None] * npg
    for p in range(npg):
        if page_fmt[p] == 1 and (spr_dir / f"atlas{p}.pt4").exists():
            src_pt4[p] = (spr_dir / f"atlas{p}.pt4").read_bytes()
        elif (spr_dir / f"atlas{p}.argb1555").exists():
            src_argb[p] = (spr_dir / f"atlas{p}.argb1555").read_bytes()

    out_imgs = []
    for i, (pg, ix, iy, w, h, ox, oy, fl) in enumerate(imgs):
        pw, ph = pages_wh[pg]
        if src_pt4[pg] is not None and img_pal[i] != 0xFFFF:
            pt4 = src_pt4[pg]
            indices = [0] * (w * h)
            for row in range(h):
                for col in range(w):
                    m = twiddle_idx(ix + col, iy + row, pw, ph)
                    indices[row * w + col] = (pt4[m >> 1] >> ((m & 1) * 4)) & 0xF
            clut = pals_ps1[img_pal[i]]
        elif src_argb[pg] is not None:
            buf = src_argb[pg]
            pix = [struct.unpack_from("<H", buf, ((iy + row) * pw + (ix + col)) * 2)[0]
                   for row in range(h) for col in range(w)]
            clut, indices = quantize_argb1555(pix)
        else:
            clut = [0] * 16
            indices = [0] * (w * h)
        out_imgs.append({"w": w, "h": h, "indices": indices, "clut": clut})
    return fb, out_imgs, pals_ps1, anim_pal


VS_BACS = ["act__ac_eff_vs", "act__ac_fix_vs"]
# the story screens a battle never shows (--vs)
DEMO_LABELS = ["act__dm_demoplay" + x for x in ("", "_eng", "_fra", "_deu", "_ita", "_spa")]
VS_DROP = {"act__dm_cldm", "act__navi_b", "act__ac_fix_bosshelp", "act__ac_fix_gameover", *DEMO_LABELS}


def collect_zone_bacs(root: Path, zone1: int, trimmed_objdata: bytes, ids_off: int, nslots: int, idlen: int,
                      stage_list: list[tuple[str, int]]) -> list[str]:
    zone0 = zone1 - 1
    # Always preloaded + player effects (preload_resources in obj_manager.c)
    slots: set[int] = {
        BAC["RING"], BAC["ZAKO_BOMB"], BAC["HAHEN"], BAC["PLAYER"], BAC["EFF_FOUND"],
        BAC["EFF_BOOST"], BAC["EFF_SPIN1"], BAC["EFF_SPIN2"], BAC["EFF_BRAKE"], BAC["EFF_TRICK"],
    }
    if zone0 == 1:
        slots |= {BAC["EFF_WATER"], BAC["BUBBLE"]}
    # Freed animals of this zone (from objdata animal[8][3] table)
    # animal table offset: 12 + align(0xF2)+align(2)+align(8)+align(8)+align(0x68)+align(384)
    aoff = 12
    for sz in [0xF2, 2, 8, 8, 0x68, 384]:
        aoff += sz
        aoff = (aoff + 3) & ~3
    for k in range(3):
        ani = trimmed_objdata[aoff + zone0 * 3 + k]
        slots.add(BAC["ANIMAL01"] + ani)

    # Scan every stage PAK's OBJS and DECO sections for placed types
    for sid, _stidx in stage_list:
        pak_p = root / f"build/ps1/packs/{sid}.PAK"
        if not pak_p.exists():
            continue
        pak = pak_p.read_bytes()
        objs = read_rpak_sec(pak, b"OBJS")
        if objs:
            for o in range(0, len(objs), 12):
                t = struct.unpack_from("<H", objs, o + 4)[0]
                for s in obj_type_slots(t, zone0):
                    slots.add(s)
        deco = read_rpak_sec(pak, b"DECO")
        if deco:
            for o in range(0, len(deco), 8):
                t = struct.unpack_from("<H", deco, o + 4)[0]
                for s in dec_type_slots(t):
                    slots.add(s)

    ids: list[str] = []
    seen: set[str] = set()
    for local_st in range(len(stage_list)):
        base = ids_off + local_st * nslots * idlen
        for s in sorted(slots):
            if s >= nslots:
                continue
            name = trimmed_objdata[base + s * idlen:base + (s + 1) * idlen].split(b"\0")[0].decode("latin-1")
            if name and name not in seen:
                seen.add(name)
                ids.append(name)

    ui_bacs = [
        "act__ac_fix_moji", "act__ac_fix_pause", "act__ac_fix_pause_frame",
        "act__ac_fix_gameover", "act__dm_stdm", "act__dm_stdm_eng", "act__dm_stdm_jpn",
        "act__dm_cldm", "act__navi_b", "act__ac_fix_bosshelp", "act__ac_eff_enemyroom_fix",
    ]
    if zone1 in (1, 2):  # the attract demos play zones 1 and 2 (demotab.bin): their "DEMO PLAY" label
                         # in the six languages (the title card has two: Japanese, and one for the others)
        ui_bacs += DEMO_LABELS
    for name in ui_bacs:
        if name not in seen:
            seen.add(name)
            ids.append(name)
    return ids


def main():
    args = sys.argv[1:]
    vs = "--vs" in args  # P17: V<n>SPR.PAK, the battle's sprites
    args = [a for a in args if a != "--vs"]
    if len(args) < 3 or args[1] != "--zone":
        raise SystemExit(__doc__)
    out_path = Path(args[0])
    is_boss = (args[2] == "boss")
    zone1 = 0 if is_boss else int(args[2])
    if not is_boss and zone1 not in ZONE_STAGES:
        raise SystemExit(f"bad --zone {zone1}")
    stage_list = [("z13", 2)] if is_boss else ZONE_STAGES[zone1]
    if not is_boss and len(args) >= 5 and args[3] == "--stage":
        want = args[4]
        stage_list = [x for x in stage_list if x[0] == want]
        if not stage_list:
            raise SystemExit(f"stage {want} not in zone {zone1}")

    root = Path(__file__).resolve().parents[2]
    spr_root = root / "build/dreamcast/sprites/bac"
    extra_spr_root = root / "build/dreamcast/boss/extra/sprites"
    obj_root = root / "build/dreamcast/objects"
    ui_root = root / "build/dreamcast/ui"
    zfx_path = root / "build/dreamcast/zonefx/zonefx.bin"

    full_stage_list = stage_list if is_boss else ZONE_STAGES[zone1]
    trimmed_objdata, ids_off, nslots, idlen = trim_objdata_for_stages(
        (obj_root / "objdata.bin").read_bytes(), [st for _sid, st in full_stage_list]
    )
    if is_boss:
        bac_ids = [
            # Core objects & 2D player FX
            "act__ac_itm_ring", "act__ac_itm_ring3d",
            "act__ac_eff_zako_bomb", "act__ac_eff_hahen_zako",
            "act__ac_sonic", "act__ac_blaze",
            "act__ac_eff_found", "act__ac_eff_kemuri_brake",
            "act__ac_eff_boost", "act__ac_eff_kemuri_spin01", "act__ac_eff_kemuri_spin02", "act__ac_eff_trick",
            # Boss 3D FX sprites (Boss 1..7 / Final)
            "act__ac_eff_kemuri_brake3d", "act__ac_eff_kemuri_spin01_3d", "act__ac_eff_kemuri_spin02_3d",
            "act__eff_b_jet_3d", "act__eff_sb_boost_a_3d", "act__eff_sb_boost_a2_3d", "act__eff_bb_boost_a2_3d",
            "act__ac_eff_b7_3d", "act__ac_eff_water_3d", "act__ac_fix_moji3d",
            # Stage UI + Boss Help (kept rendered in boss mode!)
            "act__ac_fix_moji", "act__ac_fix_pause", "act__ac_fix_pause_frame",
            "act__ac_fix_gameover", "act__dm_stdm", "act__dm_stdm_eng", "act__dm_stdm_jpn",
            "act__dm_cldm", "act__navi_b", "act__ac_fix_bosshelp", "act__ac_eff_enemyroom_fix",
        "act__dm_demoplay_eng",  # attract demo "DEMO PLAY" label (ui_tahud.c ui_demo_label)
            # Extra Boss HUD, rings & VS splash
            "ex_fix_moji", "itm_ring", "ex_vs",
        ]
    else:
        bac_ids = collect_zone_bacs(root, zone1, trimmed_objdata, ids_off, nslots, idlen, stage_list)
        if vs:
            bac_ids = [b for b in bac_ids if b not in VS_DROP] + [b for b in VS_BACS if b not in bac_ids]

    vfs_files: dict[str, bytes] = {
        "objects/objdata.bin": trimmed_objdata,
        "objects/palanim.bin": (obj_root / "palanim.bin").read_bytes(),
        "ui/uidata.bin": (ui_root / "uidata.bin").read_bytes(),
        "ui/navidata.bin": (ui_root / "navidata.bin").read_bytes(),
    }
    if zfx_path.exists():
        vfs_files["zonefx/zonefx.bin"] = zfx_path.read_bytes()

    uid = vfs_files["ui/uidata.bin"]
    gauge_bgr = [0x7FFF] * 7
    un = struct.unpack_from("<H", uid, 6)[0]
    for i in range(un):
        sname = uid[8 + 20 * i:8 + 20 * i + 12].split(b"\0")[0].decode("latin-1")
        if sname == "gauge_pal":
            soff, _ssz = struct.unpack_from("<II", uid, 8 + 20 * i + 12)
            gauge_bgr = list(struct.unpack_from("<7H", uid, soff))

    cluts: list[bytes] = []
    clut_map: dict[bytes, int] = {}

    def intern_clut(c16: list[int]) -> int:
        b = struct.pack("<16H", *c16)
        if b not in clut_map:
            clut_map[b] = len(cluts)
            cluts.append(b)
        return clut_map[b]

    # Pure 3D-model stand-in BACs: keep frames.bin + .hbx in VFS0 (for animation timing & hitboxes),
    # skip packing their unused 2D placeholder pixels into VRAM since real 3D .pm1 models draw them!
    standin_3d_bacs = {
        "act__ac_gmk_crane",
        "act__ac_gmk_wheel2d",
        "act__ac_gmk_hand2d",
        "act__ac_gmk_glider",
        "act__ac_gmk_rope_c",
    }
    if is_boss:
        # Boss stages always draw 3D Sonic/Blaze models; keep act__ac_sonic/blaze frames.bin + .hbx only!
        standin_3d_bacs |= {"act__ac_sonic", "act__ac_blaze"}
    else:
        standin_3d_bacs |= {"act__ac_fix_bosshelp", "act__navi_b"}      # the boss acts' help and panel: they load BSPR

    loaded_bacs = []
    all_pack_jobs = []
    for bid in bac_ids:
        bdir = spr_root / bid
        if not (bdir / "frames.bin").exists():
            bdir = extra_spr_root / bid
        if not (bdir / "frames.bin").exists():
            continue
        fb, imgs, pals_ps1, anim_pal = load_bac_images(bdir)
        vfs_files[f"sprites/{bid}/frames.bin"] = fb
        hbx = obj_root / "hbx" / f"{bid}.hbx"
        if hbx.exists():
            vfs_files[f"objects/hbx/{bid}.hbx"] = hbx.read_bytes()
        if bid in standin_3d_bacs:
            imgs = [{"w": 0, "h": 0, "indices": [], "clut": [0] * 16} for _ in imgs]
            pals_ps1 = []
            anim_pal = []
        ridx = len(loaded_bacs)
        loaded_bacs.append((bid, imgs, pals_ps1, anim_pal))
        for ii, im in enumerate(imgs):
            all_pack_jobs.append((im["h"], im["w"], ridx, ii))

    if is_boss:
        # Boss NaviB panel background (UI_RES_NAVI image 0: 105x56 gray BOSS box for Tails/Sonic & Cream/Blaze)
        ui_res_root = ui_root / "res"
        for nid in ("navi_t_eng", "navi_c_eng"):
            ndir = ui_res_root / nid
            if not (ndir / "frames.bin").exists():
                continue
            fb, imgs, pals_ps1, anim_pal = load_bac_images(ndir)
            vfs_files[f"ui/res/{nid}/frames.bin"] = fb
            # Pack ONLY image 0 (105x56 gray BOSS health box); omit balloon/messages so no empty balloon draws
            trimmed = []
            for ii, im in enumerate(imgs):
                if ii == 0:
                    trimmed.append(im)
                else:
                    trimmed.append({"w": 0, "h": 0, "indices": [], "clut": [0] * 16})
            ridx = len(loaded_bacs)
            loaded_bacs.append((nid, trimmed, pals_ps1, anim_pal))
            for ii, im in enumerate(trimmed):
                all_pack_jobs.append((im["h"], im["w"], ridx, ii))

    max_pages_eff = 8 if is_boss else MAX_PAGES
    max_cluts_eff = 120 if is_boss else MAX_CLUTS
    tag_name = "boss" if is_boss else f"z{zone1}"
    placed_map: dict[tuple[int, int], tuple[int, int, int]] = {}
    all_pack_jobs.sort(key=lambda t: (-t[0], -t[1], t[2], t[3]))
    for by_area in (False, True):
        packer = PagePacker(by_area)
        for _h, _w, ridx, ii in all_pack_jobs:
            im = loaded_bacs[ridx][1][ii]
            placed_map[(ridx, ii)] = packer.add(im["w"], im["h"], im["indices"]) if im["w"] and im["h"] else (0, 0, 0)
        if len(packer.pages) <= max_pages_eff:
            break
    if len(packer.pages) > max_pages_eff:
        raise SystemExit(f"pack_zone_spr({tag_name}): overflowed {len(packer.pages)} > {max_pages_eff} 4bpp pages!")

    res_entries = bytearray()
    img_entries = bytearray()
    anim_cluts = bytearray()
    total_imgs = 0
    total_anim_cluts = 0
    moji_white_clut = None

    for ridx, (bid, imgs, pals_ps1, anim_pal) in enumerate(loaded_bacs):
        first_img = total_imgs
        first_ac = total_anim_cluts
        for ii, im in enumerate(imgs):
            pg, u, v = placed_map[(ridx, ii)]
            cidx = intern_clut(im["clut"])
            if bid == "act__ac_fix_moji" and moji_white_clut is None and 0xFFFF in im["clut"]:
                moji_white_clut = im["clut"]
            img_entries += struct.pack("<BBBBBBH", pg, u, v, max(0, im["w"] - 1), max(0, im["h"] - 1), 0, cidx)
            total_imgs += 1
        for ap in anim_pal:
            if ap != 0xFFFF and ap < len(pals_ps1):
                ac = intern_clut(pals_ps1[ap])
            else:
                ac = 0xFFFF
            anim_cluts += struct.pack("<H", ac)
            total_anim_cluts += 1
        res_entries += struct.pack("<IHHHH", fnv1a(bid), first_img, len(imgs), first_ac, len(anim_pal))

    # Title-card / results backgrounds (DC ui/ui_bg.c): not resident in VRAM. Their frames.bin go to VFS0 and their
    # images to STBL on the time-shared UI page 14 with CLUT 119 (tcbg) / 118 (cldm); tools/ps1/pack_uibg.py writes
    # the pixels (UIBG.BIN) that ps1_spr.cpp loads when the card or the tally starts.
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from pack_uibg import ENTRY_IDS as UIBG_IDS, entry_clut as uibg_clut, image_rects as uibg_rects, image_palettes as uibg_pals
    for uid_name in UIBG_IDS:
        fbp = ui_root / "res" / uid_name / "frames.bin"
        if not fbp.exists():
            continue
        fbb = fbp.read_bytes()
        vfs_files[f"ui/res/{uid_name}/frames.bin"] = fbb
        first_img = total_imgs
        rects = uibg_rects(fbb)
        upals = uibg_pals(fbp.parent) or [0] * len(rects)
        for (_pg, ix, iy, w, h), pk in zip(rects, upals):
            img_entries += struct.pack("<BBBBBBH", 14, ix & 0xFF, iy & 0xFF, max(0, w - 1), max(0, h - 1), 0,
                                       uibg_clut(uid_name, pk))
            total_imgs += 1
        res_entries += struct.pack("<IHHHH", fnv1a(uid_name), first_img, len(rects), total_anim_cluts, 0)
        loaded_bacs.append((uid_name, [], [], []))

    gauge_cluts = []
    base_g = moji_white_clut if moji_white_clut is not None else ([0] + [0xFFFF] * 15)
    for k in range(7):
        col = bgr555_to_ps1(gauge_bgr[k])
        c16 = [col if c == 0xFFFF else c for c in base_g]
        gauge_cluts.append(intern_clut(c16))

    max_cluts_eff = min(max_cluts_eff, 116)  # CLUT slots 116..119 belong to the UI backgrounds (pack_uibg.py)
    if len(cluts) > max_cluts_eff:
        raise SystemExit(f"pack_zone_spr({tag_name}): overflowed {len(cluts)} > {max_cluts_eff} CLUTs!")

    stbl = (struct.pack("<III7H", len(loaded_bacs), total_imgs, total_anim_cluts, *gauge_cluts)
            + b"\0\0"
            + bytes(res_entries)
            + bytes(img_entries)
            + bytes(anim_cluts))

    vfs_keys = sorted(vfs_files.keys())
    vfs_hdr_sz = 4 + len(vfs_keys) * 12
    vfs_body = bytearray()
    vfs_dir = bytearray(struct.pack("<I", len(vfs_keys)))
    for k in vfs_keys:
        while len(vfs_body) & 3:
            vfs_body.append(0)
        blob = vfs_files[k]
        vfs_dir += struct.pack("<III", fnv1a(k), vfs_hdr_sz + len(vfs_body), len(blob))
        vfs_body += blob
    vfs0 = bytes(vfs_dir) + bytes(vfs_body)

    items = [
        ("VFS0", vfs0),
        ("STBL", stbl),
        ("SPPG", b"".join(bytes(p) for p in packer.pages)),
        ("SPCL", b"".join(cluts)),
    ]
    pak_bytes = write_pak(items)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak_bytes)
    resident = len(vfs0) + len(stbl)
    print(f"pack_zone_spr({tag_name}): {len(loaded_bacs)} BACs, {total_imgs} imgs, {len(packer.pages)}/{max_pages_eff} pages, "
          f"{len(cluts)}/{max_cluts_eff} CLUTs, VFS0={len(vfs0):,} B, STBL={len(stbl):,} B, resident={resident:,} B, total={len(pak_bytes):,} B")


if __name__ == "__main__":
    main()

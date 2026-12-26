"""Regression tests, level 2: the converters on synthetic data, and the converted files of the full release disc.

No game data is stored here: tests of real files read the git-ignored build and are skipped without it."""
import itertools
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from reglib import code, known_failure, re, reg, release, rpak, text  # first: it adds the tools to the path
from rushconv import bac, model, srb, stage
import pack_boss
import pack_menus
import pack_player
import pack_zone_spr as zs

FRAMEBUFFERS = [("frame buffer 0", 0, 0, 320, 240), ("frame buffer 1", 0, 256, 320, 240)]


def pack(name):
    return rpak(release(f"iso/{name}.PAK").read_bytes())


def numbers(src, name):
    m = re.search(rf"{name}\[\w*\]\s*=\s*\{{([^}}]*)\}}", src)
    assert m, f"{name} was not found: update this test"
    return [int(x, 0) for x in re.findall(r"\b(?:0x[0-9a-fA-F]+|\d+)\b", m.group(1))]


def number(src, name):
    m = re.search(rf"\b{name}\s*=\s*(\d+)", src)
    assert m, f"{name} was not found: update this test"
    return int(m.group(1))


def stbl(b):
    """sprite table: resources {id hash: (first image, count)}, images (page, u, v, w, h, clut)"""
    nr, ni, _na = struct.unpack_from("<3I", b)
    res = [struct.unpack_from("<I4H", b, 28 + 12 * i) for i in range(nr)]
    at = 28 + 12 * nr
    img = [struct.unpack_from("<6BH", b, at + 8 * i) for i in range(ni)]
    return {r[0]: (r[1], r[2]) for r in res}, [(p, u, v, w + 1, h + 1, c) for p, u, v, w, h, _f, c in img]


def spr_packs():
    return [f"Z{z}SPR" for z in range(1, 8)] + [f"V{z}SPR" for z in range(1, 8)] + ["BSPR"]


def model_packs():
    return ["M06", "BLZ", "SON7", "BLZ7", "SONF", "BLZF", "BATTLE", "MN3D"] + [f"Z{z}GMK" for z in range(1, 8)] + \
           [f"B{b}" for b in range(1, 8)] + ["BF", "BEX"]


class BossColours(unittest.TestCase):
    @reg(141, "Blaze's bosses have the colours of Sonic's")
    def test_REG_141_blaze_boss_colours(self):
        arc = Path(pack_boss.ROOT / "extract/eur/files/narc")
        if not arc.is_dir():
            self.skipTest("no extracted game files")
        sys.path.insert(0, str(pack_boss.ROOT / "tools/dreamcast/sprites"))
        from nds_archive import maybe_decompress, open_narc
        for key, name in (("z13", "B1"), ("z23", "B2"), ("z33", "B3"), ("z43", "B4"), ("z53", "B5"), ("z63", "B6"), ("zf3", "BF")):
            s = pack(name)
            files = [(n, maybe_decompress(d)) for n, d in open_narc(str(arc / f"{key}_act_lz7.narc")).files]
            number_of = {n: i for i, (n, _d) in enumerate(files)}
            clut = {}
            for at in range(0, len(s["MPLS"]), 12):
                pal, mi, mat, _z, no, c = struct.unpack_from("<IHBBHH", s["MPLS"], at)
                clut[pal, mi, mat, no] = s["MTPL"][c * 32:c * 32 + 32]
            other = pairs = 0
            for (pal, mi, mat, no), colours in clut.items():
                n = files[no][0]
                if "_1p" not in n:
                    continue
                for twin in (n.replace("_1p", "_2p"), re.sub(r"_1p\w*\.", "_2p.", n)):
                    if twin in number_of:
                        self.assertIn((pal, mi, mat, number_of[twin]), clut, f"{name}: {twin} is not in the pack")
                twin = n.replace("_1p", "_2p")
                if twin in number_of:
                    a, b = files[no][1], files[number_of[twin]][1]
                    same = all(x == y for x, y in zip(a, b))  # (some files have zeros after the colours)
                    if same:
                        self.assertEqual(clut[pal, mi, mat, number_of[twin]], colours, f"{name}: {twin}")
                    else:
                        pairs += 1
                        other += clut[pal, mi, mat, number_of[twin]] != colours
            self.assertEqual(other, pairs, f"{name}: Blaze's fight has Sonic's colours")


class BossRoom(unittest.TestCase):
    @reg(168, "the final boss's pack leaves no room for the rest of the fight (Blaze: a crash)")
    def test_REG_168_pack_room(self):
        b = release("iso/BF.PAK").read_bytes()
        stays = min(struct.unpack_from("<I", b, 36 + 16 * i)[0] for i in range(struct.unpack_from("<H", b, 6)[0])
                    if b[32 + 16 * i:36 + 16 * i] in (b"MTPG", b"MTPL"))  # what comes after goes to video memory
        self.assertLessEqual(stays, 324 * 1024, "bytes in memory during the fight; at 332 KiB there is no room for a sound bank")


class VideoMemory(unittest.TestCase):
    """REG-015: one table of every rectangle a scene keeps in video memory, from the constants in the sources"""

    def sprites(self, name):
        src = code("ps1/render/ps1_spr.cpp")
        xs, ys = numbers(src, "kPageX"), numbers(src, "kPageY")
        base, per = number(src, "kClutBaseY"), number(src, "kClutsPerRow")
        s = pack(name)
        out = [(f"{name} page {i}", xs[i], ys[i], 64, 256) for i in range(len(s["SPPG"]) // 32768)]
        n = len(s["SPCL"]) // 32
        return out + [(f"{name} colours", 0, base + r, 16 * min(per, n - r * per), 1) for r in range(-(-n // per))] + \
            [("card and results colours", 16 * (116 % per), base + 116 // per, 64, 1)]

    def player(self, name, x0, y0, clut_y, per_row):
        s = pack(name)
        n = len(s["MTPL"]) // 32
        out = [(f"{name} page {i}", x0 + 64 * i, y0, 64, 256) for i in range(len(s["MTPG"]) // 32768)]
        return out + [(f"{name} colours", 0, clut_y + r, 16 * min(per_row, n - r * per_row), 1)
                      for r in range(-(-n // per_row))]

    def check(self, scene, rects):
        rects = FRAMEBUFFERS + rects
        for n, x, y, w, h in rects:
            self.assertTrue(0 <= x and 0 <= y and x + w <= 1024 and y + h <= 512, f"{scene}: {n} leaves video memory")
        for a, b in itertools.combinations(rects, 2):
            self.assertFalse(a[1] < b[1] + b[3] and b[1] < a[1] + a[3] and a[2] < b[2] + b[4] and b[2] < a[2] + a[4],
                             f"{scene}: {a[0]} and {b[0]} overlap")

    def base(self):
        core = code("ps1/game/core.cpp")
        return [int(v) for v in re.search(r"pm1SetVramBase\((896), (\d+), (\d+), (\d+)\)", core).groups()]

    @reg(15, "sprites or colours written over another picture")
    def test_REG_015_acts(self):
        st = code("ps1/render/stage.cpp")
        x = number(st, "kVramPageX")
        rows = sorted({int(v) for v in re.findall(r"\((49\d|50\d) ?u << 6\)|\b(?:y = |\.y = )(\d+)", st) for v in v if v})
        self.assertEqual(rows, [496, 497, 498, 507], "the stage's colour rows changed: check this table")
        kinds = [("Z%dSPR", "M06", 16), ("Z%dSPR", "BLZ", 16), ("V%dSPR", "BATTLE", 20)]
        px, py, _cols, cy = self.base()
        pm = code("ps1/render/pm1.cpp")
        gx, gy, gc = (int(re.search(rf"s_gmk\.{k} = (\d+)", pm).group(1)) for k in ("pageX", "pageY", "clutY"))
        for z in range(1, 8):
            stg = [("block cache", x, 0, 128, 512), ("backdrop tiles", 448, 0, 64, 256), ("stage colours", 0, 496, 256, 1),
                   ("backdrop colours", 0, 497, 256, 1)]
            if z == 2:
                stg += [("water colours", 0, 498, 256, 1), ("water stage colours", 0, 507, 256, 1)]
            g = pack(f"Z{z}GMK")
            gmk = [("gimmick page", gx, gy, 64, 256), ("gimmick colours", 0, gc, len(g["MTPL"]) // 2, 1)]
            for spr, player, per in kinds:
                self.check(f"zone {z}, {player}", stg + gmk + self.sprites(spr % z) + self.player(player, px, py, cy, per))

    @reg(15, "sprites or colours written over another picture (boss stages)")
    def test_REG_015_bosses(self):
        src = code("ps1/render/boss_ps1.cpp")
        xs, ys = numbers(src, "kBossPageX"), numbers(src, "kBossPageY")
        px, py, _cols, cy = self.base()
        ui = re.search(r"s_uiPageX = g_ps1UiBgBoss \? (\d+) : (\d+);\s*s_uiPageY = g_ps1UiBgBoss \? (\d+)",
                       code("ps1/render/ps1_spr.cpp"))
        for b in "1234567F":
            s = pack(f"B{b}")
            n = len(s["MTPL"]) // 32
            pages = len(s["MTPG"]) // 32768
            self.assertLessEqual(pages, len(xs))
            boss = [(f"boss page {i}", xs[i], ys[i], 64, 256) for i in range(pages)]
            boss += [(f"boss colours {c}", *((c % 20 * 16, 506 + c // 20) if c < 118 else ((c - 118) % 20 * 16, 498)), 16, 1)
                     for c in range(n)] + [("flash colours", 288, 511, 32, 1)]
            boss += [("card and results picture", int(ui.group(1)), int(ui.group(3)), 64, 256)]
            for player in {"7": ("SON7", "BLZ7"), "F": ("SONF", "BLZF")}.get(b, ("M06", "BLZ")):
                self.check(f"boss {b}, {player}", boss + self.sprites("BSPR") + self.player(player, px, py, cy, 16))

    @reg(15, "a menu picture written over the 3D models")
    def test_REG_015_menus(self):
        src = code("ps1/render/mn_ps1.cpp")
        bands = [("picture area", int(a), int(c), int(b) - int(a), int(d) - int(c)) for a, b, c, d in
                 re.findall(r"\{(\d+), (\d+), (\d+), (\d+)\}", func_text(src, "kBands[2] = {", "};"))]
        self.assertEqual(len(bands), 2)
        x, y, cols, cy = (int(v) for v in re.search(r"pm1SetVramBase\((832), (\d+), (\d+), (\d+)\)",
                                                    code("ps1/game/core.cpp")).groups())
        self.assertLessEqual(len(pack("MN3D")["MTPG"]) // 32768, cols)
        self.check("menus", bands + self.player("MN3D", x, y, cy, 16) + [("colours, 256", 0, 241, 256, 15),
                                                                         ("colours, 16", 0, 496, 320, 16)])


def func_text(src, start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


class Pictures(unittest.TestCase):
    @reg(16, "wrong edge texels: a picture ends at the page's edge")
    def test_REG_016_sprite_rectangles(self):
        for name in spr_packs():
            s = pack(name)
            pages, cluts = len(s["SPPG"]) // 32768, len(s["SPCL"]) // 32
            for p, u, v, w, h, c in stbl(s["STBL"])[1]:
                if w == 1 and h == 1:
                    continue                                        # an image that is not drawn
                self.assertTrue(u + w <= 254 or (u == 0 and w <= 256), f"{name}: {w}x{h} at page {p} ({u},{v})")
                self.assertTrue(v + h <= 255 or v == 0, f"{name}: {w}x{h} at page {p} ({u},{v})")
                self.assertTrue(p < pages or p == 14, f"{name}: page {p} of {pages}")
                self.assertTrue(c < cluts or 116 <= c < 120, f"{name}: colours {c} of {cluts}")

    @reg(16, "the packer places a picture on the page's edge")
    def test_REG_016_packer(self):
        import random
        rnd = random.Random(16)
        p = zs.PagePacker()
        used = {}
        for i in range(400):
            w, h = rnd.randint(1, 90), rnd.randint(1, 90)
            pg, x, y = p.add(w, h, [1 + (i + k) % 15 for k in range(w * h)])
            self.assertTrue(x % 2 == 0 and x + w <= 254 and y + h <= 255, f"{w}x{h} at ({x},{y})")
            for a, b, c, d in used.setdefault(pg, []):
                self.assertFalse(x < a + c and a < x + w and y < b + d and b < y + h, "two pictures overlap")
            used[pg].append((x, y, w, h))

    @reg(17, "red and blue exchanged")
    def test_REG_017_red_green_blue(self):
        r15, g15, b15 = 0x8000 | 31 << 10, 0x8000 | 31 << 5, 0x8000 | 31      # ARGB1555
        want = [31, 31 << 5, 31 << 10]                                          # the console: red in the low bits
        for fmt, px in ((0, (r15, g15, b15)), (1, (31 << 11, 63 << 5, 31)), (2, (0xFF00, 0xF0F0, 0xF00F))):
            pal, idx = model.quantize(list(px), fmt)
            top = 31 if fmt < 2 else 30
            self.assertEqual([pal[i] & 0x7FFF for i in idx], [top, top << 5, top << 10], f"models, texture format {fmt}")
        self.assertEqual([c & 0x7FFF for c in struct.unpack("<16H", bac._ps1_palette([0, r15, g15, b15] + [0] * 12))[1:4]], want)
        self.assertEqual([zs.argb1555_to_ps1(c) & 0x7FFF for c in (r15, g15, b15)], want)
        pal, idx = zs.quantize_argb1555([r15, g15, b15, 0])
        self.assertEqual(([pal[i] & 0x7FFF for i in idx[:3]], idx[3]), (want, 0))
        out = pack_menus.argb1555_to_pt8(struct.pack("<4H", r15, g15, b15, 0), 2, 2)
        pal = struct.unpack_from("<256H", out)
        self.assertEqual([pal[i] & 0x7FFF for i in out[512:515]], want, "menus")
        self.assertEqual(struct.unpack("<256H", stage.ps1_palette(struct.pack("<256H", 0, *want, *[0] * 252)))[1:4],
                         tuple(c | 0x8000 for c in want), "stages")

    @reg(17, "red and blue exchanged in the memory card icon")
    def test_REG_017_card_icon(self):
        from PIL import Image
        with tempfile.TemporaryDirectory() as d:
            ban = Path(d) / "extract/eur/banner"
            ban.mkdir(parents=True)
            # the extracted banner holds red and blue exchanged: real red is (0, 0, 248) in the PNG
            pal = Image.new("RGBA", (16, 1), (0, 0, 0, 255))
            pal.putpixel((1, 0), (0, 0, 248, 255))
            pal.putpixel((2, 0), (0, 248, 0, 255))
            pal.save(ban / "palette.png")
            Image.new("RGBA", (32, 32), (0, 0, 248, 255)).save(ban / "bitmap.png")
            with mock.patch.object(pack_menus, "ROOT", Path(d)):
                icon = pack_menus.card_icon()
        clut = struct.unpack_from("<16H", icon)
        self.assertEqual({clut[b & 15] & 0x7FFF for b in icon[32:]}, {31}, "a red banner must give a red icon")

    @reg(18, "holes in models: opaque texels turned into the transparent colour")
    def test_REG_018_opaque_stays_opaque(self):
        for n in (1, 14, 15, 16, 17, 200):
            px = [0x8000 | (i * 7919 & 0x7FFF) for i in range(n)] + [0x8000]           # with opaque black
            pal, idx = model.quantize(px, 0)
            self.assertNotIn(0, idx, f"{n} colours")
            self.assertTrue(all(pal[i] for i in idx), f"{n} colours: an opaque texel has colour 0000h")
            pal, idx = zs.quantize_argb1555(px)
            self.assertTrue(0 not in idx and all(pal[i] for i in idx), f"sprites, {n} colours")
        self.assertEqual(model.quantize([0x0000, 0x7FFF], 0)[1], [0, 0], "a transparent texel must stay index 0")

    @reg(20, "diagonal stripes in the stage")
    def test_REG_020_tiles_keep_their_pixels(self):
        page = bytes((c * 31 + p * 5 + 1) % 255 + 1 for c in range(1024) for p in range(64))
        words = [((b * 13 + t * 3) % 900) | (0x400 if t % 5 == 0 else 0) | (0x800 if t % 7 == 0 else 0)
                 for b in range(6) for t in range(64)]
        for i in range(0, 64, 2):                                   # block 0 is all repeated plain 2x2 groups
            words[i] = (2, 3)[i % 2] if (i // 8) % 2 == 0 else 4
            words[i + 1] = 3 if (i // 8) % 2 == 0 else 5
        out, new, _spr, _e, _o, st = stage.supertiles(struct.pack("<384H", *words), page)
        self.assertGreater(st["quads"], 0)
        for i, (a, b) in enumerate(zip(words, struct.unpack("<384H", out))):
            self.assertEqual(a & 0xFC00, b & 0xFC00, "the flip bits changed")
            c, x, y = a & 1023, (b & 31) * 8, ((b & 1023) >> 5) * 8
            got = b"".join(new[(y + r) * 256 + x:(y + r) * 256 + x + 8] for r in range(8))
            self.assertEqual(got, page[c * 64:c * 64 + 64], f"tile {i}")

    @reg(23, "menu pictures scrambled")
    def test_REG_023_untwiddle(self):
        for w, h in ((8, 8), (32, 8), (8, 32), (64, 64)):
            px = [(x * 3 + y * 5 + x * y) & 15 for y in range(h) for x in range(w)]
            tw = bytearray(w * h // 2)
            for y in range(h):
                for x in range(w):
                    m = zs.twiddle_idx(x, y, w, h)                  # another, simpler implementation of the same order
                    tw[m >> 1] |= px[y * w + x] << (4 * (m & 1))
            want = bytes(px[i] | px[i + 1] << 4 for i in range(0, w * h, 2))
            self.assertEqual(pack_menus.untwiddle_pt4_to_linear(bytes(tw), w, h), want, f"{w}x{h}")

    @reg(26, "effects opaque or invisible: colours without the transparency bit")
    def test_REG_026_semi_transparent_colours(self):
        for name in spr_packs():
            c = pack(name)["SPCL"]
            c = struct.unpack(f"<{len(c) // 2}H", c)
            self.assertFalse(any(c[::16]), f"{name}: index 0 must be transparent")
            bad = sum(1 for v in c if v and not v & 0x8000)
            self.assertEqual(bad, 0, f"{name}: {bad} colours without 8000h")


class Contents(unittest.TestCase):
    @reg(12, "all bosses fail to start: a stage file without a part its loader needs")
    def test_REG_012_stage_sections(self):
        need = {"INFO", "BLKS", "SPR1", "LAYA", "LAYB", "COLH", "COLW", "COLA", "COLX", "OBJS", "OBJR", "RNGS", "RNGR",
                "DECO", "DECR", "VRAM", "CLUT", "CHR0", "CHRE", "CHRO"}
        for z in range(1, 8):
            for a in "123":
                self.assertEqual(need - set(pack(f"Z{z}{a}")), set(), f"Z{z}{a}")
                if a != "3":
                    self.assertEqual({"BGPL", "BGCH", "BGMP"} - set(pack(f"Z{z}{a}")), set(), f"Z{z}{a}")
        for b in "1234567F":
            self.assertEqual({"MDLH", "MDNM", "MLIM", "MVTX", "MFAC", "ANMT", "ANMB", "BDAT", "MTPG", "MTPL"} -
                             set(pack(f"B{b}")), set(), f"B{b}")

    @reg(43, "boost aura not drawn: an effect is not in the zone's sprites")
    def test_REG_043_player_effects_in_every_zone(self):
        want = ("act__ac_eff_boost", "act__ac_eff_kemuri_spin01", "act__ac_eff_kemuri_spin02", "act__ac_eff_trick", "act__ac_eff_kemuri_brake",
                "act__ac_itm_ring", "act__ac_fix_moji")
        for name in spr_packs()[:-1]:
            res = stbl(pack(name)["STBL"])[0]
            for w in want:
                self.assertGreater(res.get(zs.fnv1a(w), (0, 0))[1], 0, f"{name}: {w}")

    @reg(52, "boss health bar without its grey box")
    def test_REG_052_boss_panel(self):
        res, img = stbl(pack("BSPR")["STBL"])
        for w in ("navi_t_eng", "navi_c_eng"):
            self.assertIn(zs.fnv1a(w), res, w)
            self.assertGreater(img[res[zs.fnv1a(w)][0]][3], 50, f"{w}: its first picture is empty")

    @reg(55, "title card and demo label only in English")
    def test_REG_055_languages(self):
        # every picture the game asks for: the title card has two sets in the ROM (Japanese, and one for the five others:
        # ui_state.c, tc_lang), the demo label six (ui_tahud.c, k_demoplay_id); the navigator's six: REG_054_navigator_pictures
        labels = re.findall(r'"(act__dm_demoplay\w*)"', code("dreamcast/game/ui/ui_tahud.c"))
        self.assertEqual(len(labels), 6)
        for name in spr_packs():
            res, img = stbl(pack(name)["STBL"])
            want = ["act__dm_stdm_eng", "act__dm_stdm_jpn"] + (labels if name in ("Z1SPR", "Z2SPR") else [])
            for w in want:
                self.assertIn(zs.fnv1a(w), res, f"{name}: {w}")
                first, n = res[zs.fnv1a(w)]
                self.assertTrue(any(i[3] > 8 and i[4] > 8 for i in img[first:first + n]), f"{name}: {w} has no pictures")
            self.assertLessEqual(len(pack(name)["SPPG"]), 32768 * (8 if name == "BSPR" else 14), name)

    # animations each player file leaves out on purpose (the other character's, or of a mode it is not used in)
    LEFT_OUT = {"M06": {22, 24} | set(range(55, 74)) | {79}, "SON7": set(), "BLZ7": set(),
                "BLZ": {3, 4, 5, 6, 22, 24, 32, 33, 34, 35, 39, 40, 41, 42, 49, 50, 51, 52}, "BATTLE": {22, 24, 38, 39, 72, 73}}
    LEFT_OUT["SONF"], LEFT_OUT["BLZF"] = LEFT_OUT["M06"], LEFT_OUT["BLZ"]

    @reg(68, "a character stands in T-pose: an animation is missing in its file")
    def test_REG_068_animations(self):
        for name, out in self.LEFT_OUT.items():
            d = pack(name)["DANI"]
            n = struct.unpack_from("<H", d)[0]
            missing = {i for i in range(n) if not struct.unpack_from("<I", d, 4 + 4 * i)[0]}
            self.assertEqual(sorted(missing - out), [], f"{name}: animations left out")
        used = pack_boss.boss7_used_son_anims(pack("B7")["BDAT"])
        self.assertGreater(len(used), 5)
        for name in ("SON7", "BLZ7"):
            d = pack(name)["DANI"]
            self.assertEqual([i for i in sorted(used) if i < 81 and not struct.unpack_from("<I", d, 4 + 4 * i)[0]], [])

    @reg(67, "boss parts out of place: a position cut by the number format")
    def test_REG_067_large_positions(self):
        for big in (1.0, 15.9, 20.0, 100.0, 300.0):
            t = [(big, -big, 0.5), (big / 2, big, -big)]
            data = b"".join(struct.pack("<3f", *v) for v in t) + struct.pack("<4h", 16384, 0, 0, 0)
            chan = struct.pack("<BBBBIII", 3, 2, 1, 0, 0, 24, 0)
            dca = struct.pack("<4sHHIHHI", b"DCA1", 1, 1, 0, 1, 1, 20) + \
                struct.pack("<16sHHIII", b"a", 2, 1, 52, 68, 0) + chan + data
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "a.dca"
                p.write_bytes(dca)
                for compact in (False, True):
                    b = pack_player.pack_dani(p, {0}, 1, compact=compact)
                    at = struct.unpack_from("<I", b, 4)[0] + 8
                    if compact:
                        _m, sh, to, _r, _s = struct.unpack_from("<BBHHH", b, at)
                        pool = at + 8 + 2 * to
                    else:
                        _t, _r, _s, sh, to = struct.unpack_from("<BBBBI", b, at)
                        pool = at + 16 + to
                    for f in range(2):
                        got = [v << (sh & 15) + 1 for v in struct.unpack_from("<3h", b, pool + 6 * f)]
                        for g, w in zip(got, t[f]):
                            self.assertAlmostEqual(g / 4096, w, delta=big / 8000 + 0.001, msg=f"position {big}, frame {f}")

    def material_faces(self, pak, model, mat):
        """the corners (u, v) of a packed model's faces of one material, and its texture's size"""
        h = struct.unpack_from("<I16sBx7H7I", pak["MDLH"], model * 64)
        out = []
        for li in range(h[7]):
            _pi, fv, _nv, ff, nf, m = struct.unpack_from("<5HB", pak["MLIM"], (h[14] + li) * 16)
            for f in range(ff, ff + nf) if m == mat else ():
                n, *c = struct.unpack_from("<Bxxx4B", pak["MFAC"], (h[16] + f) * 8)
                out.append([struct.unpack_from("<BBH", pak["MVTX"], (h[15] + fv + i) * 12 + 8) for i in c[:n]])
        ti = struct.unpack_from("<H", pak["MMAT"], (h[12] + mat) * 28)[0]
        return out, struct.unpack_from("<4H", pak["MTEX"], (h[13] + ti) * 12 + 4)

    def models(self, pak):
        return [pak["MDLH"][i + 4:i + 20].split(b"\0")[0].decode() for i in range(0, len(pak["MDLH"]), 64)]

    @reg(148, "a repeated texture is shown once, stretched")
    def test_REG_148_repeated_textures(self):
        # the skies whose material repeats the picture: the packed faces cross it as often as the model says
        for name, sky, mat, times in (("B1", "bs1_sky", 1, 5.0), ("B6", "bs6_sky", 1, 5.0), ("B3", "bs3_sky", 0, 8.0), ("B7", "bs7_sky", 0, 4.0)):
            p = pack(name)
            names = self.models(p)
            at = [i for i, n in enumerate(names) if n == sky]
            if not at:
                self.fail(f"{sky} is not in {name}: {names}")
            faces, (x, _y, w, _h) = self.material_faces(p, at[0], mat)
            src = model._parse_dcm(pack_boss.ROOT / f"build/dreamcast/models/mod__{sky}__{sky}.dcm")
            self.assertEqual(src["materials"][mat][-4], times)
            wide = [max(c[0] for c in f) - min(c[0] for c in f) for f in faces]
            whole = sum(d >= w * .9 for d in wide)
            self.assertGreaterEqual(sum(wide), w * times * .8, f"{sky}: {len(faces)} faces, {whole} over the whole width of {w}")

    @reg(149, "the painted colours of the arenas are lost")
    def test_REG_149_painted_corners(self):
        for name, arena in (("B4", "bs4_base"), ("B6", "bs6_base")):
            p = pack(name)
            names = self.models(p)
            i = next(i for i, n in enumerate(names) if n == arena)
            h = struct.unpack_from("<I16sBx7H7I", p["MDLH"], i * 64)
            limbs = [struct.unpack_from("<5H4B", p["MLIM"], (h[14] + li) * 16) for li in range(h[7])]
            cols = {struct.unpack_from("<H", p["MVTX"], (h[15] + li[1] + v) * 12 + 10)[0] for li in limbs if li[8] & 2 for v in range(li[2])}
            self.assertGreater(len(cols), 1, f"{arena}: painted colours")

    @reg(147, "a boss file without its material animations")
    def test_REG_147_material_sets(self):
        for name in [f"B{b}" for b in range(1, 8)] + ["BF", "BEX"]:
            m = pack(name).get("MANM", b"")
            self.assertGreater(len(m), 16, name)
            sets, pool = struct.unpack_from("<II", m)
            for i in range(sets):
                _h, at = struct.unpack_from("<II", m, 8 + 8 * i)
                na = struct.unpack_from("<H", m, at)[0]
                self.assertGreater(na, 0, f"{name}, set {i}")
                for a in range(na):
                    o = struct.unpack_from("<I", m, at + ((4 + 2 * na + 3) & ~3) + 4 * a)[0]
                    for b in range(struct.unpack_from("<H", m, o)[0]):
                        _mi, mat, what, _z, *ch = struct.unpack_from("<4B4H", m, o + 4 + 12 * b)
                        self.assertLess(mat, 64, "the console's table")
                        for c in ch[:{1: 3, 2: 1, 4: 4}[what]]:
                            n, first = struct.unpack_from("<2H", m, pool + 2 * c)
                            self.assertTrue(n > 0 and first == 0, f"{name}, set {i}: a channel without a first key")

    @reg(147, "a scrolling texture is cut at each repeat: boss 2 at 7 frames a second")
    def test_REG_147_scroll_stored_twice(self):
        seen = 0
        for name in [f"B{b}" for b in range(1, 8)] + ["BF", "BEX"]:
            p = pack(name)
            for i in range(0, len(p["MDLH"]), 64):
                _nj, _np, nm, nt, *_ = struct.unpack_from("<7H", p["MDLH"], i + 22)
                fm, ft = struct.unpack_from("<2I", p["MDLH"], i + 44)
                for m in range(nm):
                    tex, flags = struct.unpack_from("<2H", p["MMAT"], 28 * (fm + m))
                    if not flags & 0x1000 or flags & 0xC or tex >= nt:       # MF_UVANIM; mirrored ones are cut
                        continue
                    page, how, _pal, x, y, w, h = struct.unpack_from("<BBHHHHH", p["MTEX"], 12 * (ft + tex))
                    self.assertEqual((how & 4 != 0, how & 8 != 0), (bool(flags & 1 and w <= 64), bool(flags & 2 and h <= 64)),
                                     f"{name}, texture {tex}")
                    at = lambda u, v: p["MTPG"][page * 32768 + v * 128 + u // 2]
                    for v in range(0, h, 7):
                        for u in range(0, w, 6):
                            if how & 4:
                                self.assertEqual(at(x + u, y + v), at(x + u + w, y + v), f"{name}, texture {tex}: the copy")
                            if how & 8:
                                self.assertEqual(at(x + u, y + v), at(x + u, y + v + h), f"{name}, texture {tex}: the copy")
                    seen += how & 12 != 0
        self.assertGreater(seen, 20)

    @reg(54, "the navigator has no pictures, or no room beside a boss")
    def test_REG_054_navigator_pictures(self):
        boss_pages = [len(pack(b)["MTPG"]) // 32768 for b in ("B1", "B2", "B3", "B4", "B5", "B6", "B7", "BF")]
        for who, faces in (("T", 38), ("C", 27)):
            b = release(f"iso/NAVI_{who}.PAK").read_bytes()
            self.assertEqual(b[:4], b"NVBF")
            need_pages = []
            for v in range(2):
                table, langs, common, pages = struct.unpack_from("<4H", b, 4 + 8 * v)
                need_pages.append(pages)
                t = b[2048 * table:2048 * table + 2048]
                self.assertTrue(7 + faces <= t[0] <= 7 + 50, "images: the console's table (kNaviImgs)")
                self.assertLessEqual(60 + t[1], 116, "palettes from 60 up to the title card's")
                self.assertLessEqual(4 + 8 * t[0] + 32 * t[1], 2048)
                self.assertGreaterEqual(len(b), 2048 * (langs + 16 * 6), "six languages")
                self.assertGreaterEqual(len(b), 2048 * (common + 16 * (pages - 1)))
                for i in range(t[0]):
                    page, _u, _v, w1, h1, ox, oy, clut = t[4 + 8 * i:12 + 8 * i]
                    self.assertTrue(page < pages and clut < t[1], f"image {i}")
                    if i >= 7:
                        self.assertTrue(ox + w1 < 104 and oy + h1 < 80, f"face {i - 7} is larger than its box")
            for n in boss_pages:        # 11 pages: the twelfth is the title card's
                self.assertGreaterEqual(11 - n, need_pages[1], "no room beside a boss")
            self.assertGreaterEqual(sum(11 - n >= need_pages[0] for n in boss_pages), 7, "the larger set beside bosses 1 to 7")

    @reg(87, "a limb with more points than the renderer's 64")
    def test_REG_087_limb_size(self):
        for name in model_packs():
            lim = pack(name)["MLIM"]
            most = max(struct.unpack_from("<5H", lim, i)[2] for i in range(0, len(lim), 16)) if lim else 0  # zone 7 has no 3D gimmicks
            self.assertLessEqual(most, 64, name)

    @reg(87, "the visible parts of a character are guessed: its file has no visibility animation")
    def test_REG_087_visibility_data(self):
        for name in ("M06", "BLZ", "SON7", "BLZ7", "SONF", "BLZF", "BATTLE"):
            d = pack(name).get("DVIS", b"")
            self.assertEqual(d[:4], b"DCA1", name)
            self.assertGreater(struct.unpack_from("<H", d, 12)[0], 0, name)

    @reg(150, "the final boss's sky is in bands of colour")
    def test_REG_150_sky_ramp(self):
        p = pack("BF")
        deep = [t for t in (struct.unpack_from("<BBH4H", p["MTEX"], at) for at in range(0, len(p["MTEX"]), 12)) if t[1] & 16]
        self.assertEqual(len(deep), 1, "textures with 8 bits a texel")
        page, _how, slot, x, y, w, h = deep[0]
        self.assertEqual((w, h), (8, 256))
        self.assertLessEqual(slot % 20 + 7, 20, "its colours go over the end of a row of slots")
        pal = struct.unpack_from("<112H", p["MTPL"], slot * 32)
        rows = [[pal[p["MTPG"][page * 32768 + (y + r) * 128 + x + c]] for c in range(w)] for r in range(h)]
        self.assertGreater(len({c for r in rows for c in r}), 100)
        for a, b in zip(rows, rows[1:]):
            step = max(abs((m >> k & 31) - (n >> k & 31)) for m, n in zip(a, b) for k in (0, 5, 10))
            self.assertLessEqual(step, 2, "from one row to the next")

    @reg(151, "thin dotted lines between the faces of a sky")
    def test_REG_151_sky_corners(self):
        # a corner of one face in the middle of another's edge: the two are rounded apart and the screen shows between them
        seen = 0
        for name in ("B1", "B3", "B6", "BF"):
            p = pack(name)
            for at in range(0, len(p["MDLH"]), 64):
                h = struct.unpack_from("<I16sBx7H7I", p["MDLH"], at)
                model_name = h[1].split(b"\0")[0].decode()
                if "_sky" not in model_name:
                    continue
                seen += 1
                edges, corners = set(), set()
                for li in range(h[7]):
                    _pi, fv, _nv, ff, nf = struct.unpack_from("<5H", p["MLIM"], (h[14] + li) * 16)
                    for k in range(nf):
                        n, *ids = struct.unpack_from("<B3x4B", p["MFAC"], (h[16] + ff + k) * 8)
                        v = [struct.unpack_from("<3h", p["MVTX"], (h[15] + fv + i) * 12) for i in ids[:n]]
                        ring = [v[0], v[1], v[3], v[2]] if n == 4 else v
                        corners |= set(v)
                        edges |= {(min(a, b), max(a, b)) for a, b in zip(ring, ring[1:] + ring[:1]) if a != b}
                self.assertGreater(len(edges), 20, model_name)
                for a, b in edges:
                    d = [y - x for x, y in zip(a, b)]
                    long2 = sum(x * x for x in d)
                    for c in corners - {a, b}:
                        t = sum((z - x) * y for x, y, z in zip(a, d, c)) / long2
                        if 0.01 < t < 0.99:
                            off = sum((z - x - t * y) ** 2 for x, y, z in zip(a, d, c))
                            self.assertGreater(off, 1.0, f"{model_name}: the corner {c} is inside the edge {a}-{b}")
        self.assertEqual(seen, 5)

    @reg(145, "the 3D objects of the zones have no texture")
    def test_REG_145_objects_have_texture_places(self):
        for z in range(1, 7):
            p = pack(f"Z{z}GMK")
            for at in range(0, len(p["MDLH"]), 64):
                h = struct.unpack_from("<I16sBx7H7I", p["MDLH"], at)
                name = h[1].split(b"\0")[0].decode()
                for li in range(h[7]):
                    _pi, fv, nv, _ff, _nf, mat = struct.unpack_from("<5HB", p["MLIM"], (h[14] + li) * 16)
                    ti = struct.unpack_from("<H", p["MMAT"], (h[12] + mat) * 28)[0]
                    x, y, w, hh = struct.unpack_from("<4H", p["MTEX"], (h[13] + ti) * 12 + 4)
                    uv = [struct.unpack_from("<BB", p["MVTX"], (h[15] + v) * 12 + 8) for v in range(fv, fv + nv)]
                    self.assertGreater(len(set(uv)), 1, f"{name}, limb {li}: one texel for every corner")
                    self.assertTrue(all(x <= u < x + w and y <= v < y + hh for u, v in uv), f"{name}, limb {li}: {uv} outside its texture")

    def shown_by_shape(self, zone, name, every):
        """the objects name the parts they show by DS shape (Obj.shapes): each limb must carry its own"""
        lim = pack(f"Z{zone}GMK")["MLIM"]
        shapes = {struct.unpack_from("<H", lim, i + 14)[0] for i in range(0, len(lim), 16)}
        self.assertEqual(sum(1 << s for s in shapes), every, name)

    @reg(60, "Night Carnival: the hook shows the wrong parts")
    def test_REG_060_hook_parts(self):
        self.shown_by_shape(4, "gmk_slide", 0x3FF)

    @reg(61, "Huge Crisis: the crane shows the wrong parts")
    def test_REG_061_crane_parts(self):
        self.shown_by_shape(5, "gmk_crane", 0x1FFF)

    @reg(77, "texture strips wrong on bosses: the far edge wraps to the near one")
    def test_REG_077_full_width_faces(self):
        for size in (8, 32, 64, 128, 256):
            for flip in (False, True):
                for base in (-2, 0, 1, 3):
                    u = pack_boss._uv_axis_texels([base + 0.0, base + 1.0, base + 1.0, base + 0.0], size, True, flip)
                    self.assertEqual(sorted(set(u)), [0, size - 1], f"{size} texels from {base}, mirrored {flip}")
                    self.assertEqual((u[0], u[1]), (u[3], u[2]))

    @reg(100, "boss music missing or wrong")
    def test_REG_100_music_table(self):
        b = release("iso/MUSIC.TBL").read_bytes()
        self.assertEqual(b[:9], b"MUSIC-TBL")
        n = (len(b) - 72) // 48
        rec = [struct.unpack_from("<I24sBBHIIII", b, 72 + 48 * i) for i in range(n)]
        self.assertEqual(n, 123)
        slugs = {r[1].split(b"\0")[0].decode() for r in rec}
        self.assertEqual(len(slugs), n, "a track is there twice")
        seen = {}
        for _h, slug, f, ch, _fl, start, rows, ls, le in rec:
            size = release("iso/SYSTEM.CNF").parent.parent.parent / f"audio/MUSIC{f:02d}.XA"
            self.assertTrue(size.exists(), f"{slug}: MUSIC{f:02d}.XA")
            self.assertLess(ch, 8)
            self.assertGreater(rows, 0)
            self.assertLessEqual((start + rows) * 8 * 2336, size.stat().st_size, f"{slug}: past its file")
            self.assertTrue(ls <= le, slug)
            for s2, r2, slug2 in seen.setdefault((f, ch), []):
                if (start, rows) == (s2, r2):
                    continue                                        # two names of one recording share it
                self.assertFalse(start < s2 + r2 and s2 < start + rows, f"{slug} and {slug2} overlap")
            seen[f, ch].append((start, rows, slug))

    @reg(103, "two sound banks overlap in sound memory")
    def test_REG_103_sound_memory(self):
        env = {}
        for m in re.finditer(r"#define (PS1_SPU_\w+)\s+([^\n]+)", code("ps1/audio/spu.hh")):
            env[m.group(1)] = eval(re.sub(r"(?<=[0-9a-fA-F])u\b", "", m.group(2)), {}, env)
        g = {k[8:]: v for k, v in env.items()}
        areas = [("shared bank", g["CORE_BASE"], g["CORE_CAP"]), ("jingles", g["JINGLE_BASE"], g["JINGLE_CAP"]),
                 ("zone bank", g["ZONE_BASE"], g["ZONE_CAP"]), ("loading picture", g["ICON_BASE"], g["ICON_BYTES"]),
                 ("tone loops", g["PSG_BASE"], 256), ("silent block", g["DUMMY_ADDR"], 16), ("reverb", g["REVERB_ADDR"], 16)]
        for (a, x, n), (b, y, _m) in zip(areas, areas[1:]):
            self.assertLessEqual(x + n, y, f"{a} runs into {b}")
        self.assertGreaterEqual(areas[0][1], 0x1000, "the first 4 KiB are the hardware's capture buffers")
        self.assertEqual(sum(areas[-1][1:]), 512 * 1024)
        iso = release("iso/SYSTEM.CNF").parent
        waves = {p.name: struct.unpack_from("<I", p.read_bytes()[:72], 64)[0] for p in iso.glob("*.SRB")}
        self.assertGreater(len(waves), 40)
        for name, n in waves.items():
            cap = g["CORE_CAP"] if name == "CORE.SRB" else g["JINGLE_CAP"] if name == "JINGLE.SRB" else g["ZONE_CAP"]
            if name != "JINGLE.SRB":
                self.assertLessEqual(n, cap, name)
        self.assertLessEqual((iso / "JINGLE.SRB").stat().st_size, g["JINGLE_CAP"])

    @reg(101, "boost and enemy sounds missing: noise converted to near silence")
    def test_REG_101_noise_samples_are_signed(self):
        # one 8-bit noise wave of +-127 steps through the converter; the encoder is replaced by a recorder
        samples = 512
        wave = bytes((127 if (i * 73 >> 3) & 1 else 0x81) for i in range(samples))
        waves = struct.pack("<IIIHBBI", 0, samples, 0, 760, 2, 1, 0)
        prefix = srb.HEADER
        head = struct.pack("<4sI8s14I", b"SRSB", 2, b"t", 0, prefix, 0, prefix, 0, prefix, 1, prefix, 0, 0, prefix + 24,
                           prefix + 24, len(wave), 24)
        got = []

        def record(pcm, *_a, **_k):
            got.append(pcm)
            return bytes(32)
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "t.srb"
            self.assertEqual(len(head), prefix)
            self.assertEqual(len(waves), 20)
            p.write_bytes(head + waves + bytes(4) + wave)
            with mock.patch.object(srb, "OUT", Path(d)), mock.patch.object(srb, "_encode", record), \
                    mock.patch.object(srb, "_parse", lambda raw: {
                        "header": raw[:prefix], "prefix": raw[:prefix], "tables": b"", "n": 1,
                        "waves": [(0, samples, 0, 760, 2, 1, 0)], "off_tables": prefix + 24, "off_wavedata": prefix + 24,
                        "off_waves": prefix}):
                srb.convert(p, 65536)
        rms = math.sqrt(sum(v * v for v in got[0]) / samples)
        self.assertGreater(rms, 30000, f"level {rms:.0f} of 32,512: the bytes were not read as signed")
        self.assertRegex(text("dreamcast/game/sound/snd_drv.c"), r"if \(h->type == 2\) v = v \* 5 / 2;",
                         "the +8 dB of the noise channel is gone")


class SceneFiles(unittest.TestCase):
    @reg(173, "the parts of one cutscene sprite lie all over the pack: the drive jumps before every one")
    def test_REG_173_parts_together(self):
        b = release("iso/CS.PAK").read_bytes()
        n = struct.unpack_from("<I", b, 4)[0]
        at = {h: (sec, size) for h, sec, size in (struct.unpack_from("<III", b, 12 + 12 * i) for i in range(n))}
        self.assertEqual(list(at), sorted(at), "the console looks a file up by halving: the table must be sorted")
        names = [x for x in text("build/dreamcast/cutscene/sprites.txt").split("\n") if x and x[0] != "#"]
        self.assertGreater(len(names), 10)
        for name in names:
            parts = [at[h] for h in (pack_menus.fnv1a_lower(f"cssp/{name}/{x}") for x in ("frames.bin", "palettes.bin", "atlas0.pt4", "atlas0.pt8")) if h in at]
            self.assertGreaterEqual(len(parts), 2, name)
            for (a, size), (c, _s) in zip(parts, parts[1:]):
                self.assertEqual(c, a + (size + 2047) // 2048, f"{name}: a jump inside the sprite")


class MenuFiles(unittest.TestCase):
    def joint_sizes(self, m, k):
        """{joint matrix: size of the box round its points that are drawn}, and the triangles, of model k of MN3D.PAK"""
        h = struct.unpack_from(pack_player.MODEL_FMT, m["MDLH"], k * 64)
        at, faces = {}, 0
        for i in range(h[14], h[14] + h[7]):
            pi, fv, _nv, ff, nf, _mat, _vis, _d, flags, _p = struct.unpack_from(pack_player.LIMB_FMT, m["MLIM"], i * 16)
            for f in range(h[16] + ff, h[16] + ff + nf):
                kind, *c = struct.unpack_from("<B3x4B", m["MFAC"], f * 8)
                faces += kind - 2
                for v in c[:kind]:
                    x, y, z, own = struct.unpack_from("<3hB", m["MVTX"], (h[15] + fv + v) * 12)
                    at.setdefault(own if flags & 1 else pi, []).append((x, y, z))
        return {j: math.dist(*[[f(p[a] for p in ps) for a in range(3)] for f in (min, max)]) for j, ps in at.items()}, faces

    @reg(164, "the light figures of Battle Play's character select lose an arm, a hand or a foot")
    def test_REG_164_light_figures(self):
        m = pack("MN3D")
        for k, who in enumerate(("Sonic", "Blaze")):
            (full, n), (light, few) = self.joint_sizes(m, k), self.joint_sizes(m, k + 2)
            seen = max(full.values()) / 7       # smaller: the strips at the shoulders, some pixels of a figure 50 pixels tall
            small = {j: round(light.get(j, 0) / s, 2) for j, s in full.items() if s > seen and light.get(j, 0) < .5 * s}
            self.assertFalse(small, f"{who}: the part of these joints is gone or much smaller (joint: share of its size)")
            self.assertLess(few, .6 * n, f"{who}: triangles of the light figure")

    def files(self):
        b = release("iso/MNDATA.PAK").read_bytes()
        n = struct.unpack_from("<4sHHII", b)[2]
        return b, {h: (sec, size) for h, sec, size in (struct.unpack_from("<III", b, 16 + 12 * i) for i in range(n))}

    @reg(162, "the files of a menu lie all over the pack: the drive jumps before every one")
    def test_REG_162_files_in_order(self):
        _b, at = self.files()
        for scene, jumps in (("mn_zonemap", 5), ("mn_psel", 4), ("mn_actsel", 3)):
            src, secs = text(f"dreamcast/game/menus/{scene}.c"), []
            for m in re.finditer(r'"/?([^"\s%]+)\.(bac|bbg)"', src):
                if re.search("_(jpn|fra|deu|ita|spa)", m[1]):
                    continue
                names = [f"spr/{m[1].replace('/', '__')}/{x}" for x in ("frames.bin", "palettes.bin", "atlas0.pt4")] if m[2] == "bac" \
                    else [f"bg/{m[1].rsplit('/', 1)[-1]}.mnbg"]
                secs += [at[h][0] for h in map(pack_menus.fnv1a_lower, names) if h in at]
            self.assertGreater(len(secs), 8, f"{scene}: its files were not found, update this test")
            self.assertLessEqual(sum(abs(b - a) > 64 for a, b in zip(secs, secs[1:])), jumps, f"{scene}: jumps of more than 64 sectors")

    @reg(157, "the navigator's messages kept in memory are not the pictures of the disc")
    def test_REG_157_messages(self):
        b, at = self.files()
        def file(name):
            sec, size = at[pack_menus.fnv1a_lower(name)]
            return b[sec * 2048:sec * 2048 + size]
        for who, lang in itertools.product("tc", ("jpn", "eng", "fra", "deu", "ita", "spa")):
            msg = file(f"navi/msg_{who}_{lang}.bin")
            for i in range(struct.unpack_from("<H", msg, 4)[0]):
                off, size, raw = struct.unpack_from("<III", msg, 8 + 12 * i)
                if not raw:
                    continue
                out, p, end = bytearray(), off, off + size
                while p < end:
                    c = msg[p]
                    if c < 0x80:
                        out += msg[p + 1:p + 2 + c]
                        p += c + 2
                    else:
                        out += msg[p + 1:p + 2] * (c - 0x7D)
                        p += 2
                self.assertEqual(bytes(out), file(f"bg/navi_{who}_{lang}_{i:02d}.mnbg"), f"{who} {lang} message {i}")

    @reg(159, "the figures of the menus have no light: their file has no directions of the faces")
    def test_REG_159_normals(self):
        v = pack("MN3D")["MVTX"]
        lengths = []
        for o in range(0, len(v) - 11, 12 * 7):
            n = struct.unpack_from("<b", v, o + 7)[0], *struct.unpack_from("<bb", v, o + 10)
            lengths.append(math.dist((0, 0, 0), n))
        good = sum(110 < x < 140 for x in lengths) / len(lengths)
        self.assertGreater(good, .98, "share of the points with a direction of length 1")


if __name__ == "__main__":
    unittest.main()

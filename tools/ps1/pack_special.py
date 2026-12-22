#!/usr/bin/env python3
"""P13: the seven Special Stages' data for the PS1 (the disc file SP.PAK, an SRVF archive read by ps1/platform/vfs.cpp).

    pack_special.py OUTDIR            writes OUTDIR/SP.PAK (converted game data: never commit it)

Members (ps1/render/sp_ps1.cpp reads them):
    special/3d/ss<N>.pak       the 3D pack of stage N (boss-format RPAK, pack_boss.build_boss_pak): the pipe pieces,
                               the sky, the objects, the emerald, the effects and Sonic, plus two sections:
                               SPMA  the material animations, evaluated per frame by the Dreamcast port's own runtime
                                     (sp_matbake.c): char model[32], u16 frames, u16 materials, u32 offset; then per
                                     frame and material {s8 texture, u8 alpha, s8 du, s8 dv}
                               SPNM  the face normals of the lit models (the emeralds): char model[32], u16 faces,
                                     u16 0, u32 offset; then s8 x, y, z, 0 per face, in the pack's face order
    special/2d/<lang>.sps      every 2D and billboard sprite, BG picture and the intro logo, placed in VRAM offline:
                               sector 0 = "SPS2", u32 resident bytes, u32 pages, u32 CLUT rows, u32 first page sector,
                               u32 first CLUT sector, then u16 x, y per page; sector 1.. = the resident part (six DSPR
                               tables, see place()); then the 64 x 256 VRAM pages and the CLUT rows
    special/spdata.bin, special/ss/*    as the Dreamcast port has them
"""
import math
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_boss  # noqa: E402
import pack_vfs  # noqa: E402
import sp_padart  # noqa: E402
from rushconv import model as rcm  # noqa: E402

SP = ROOT / "build/dreamcast/special"
LANGS = ("jpn", "eng", "fra", "deu", "ita", "spa")

PIPE = ["mod__ss_map_all_00__ss_map_%s_00.dcm" % k for k in ("st", "left", "right", "up", "down")] + [
    "mod__ss_map_st_mid__ss_map_st_mid.dcm", "mod__ss_map_st_gl__ss_map_st_gl.dcm"]
COMMON = ["mod__ss_dash_p__ss_dash_p.dcm", "mod__ss_switch01__ss_switch01.dcm", "mod__ss_switch02__ss_switch02.dcm",
          "mod__ss_eme_light__ss_eme_light.dcm", "narc__ss_act_lz7__eff_clash__eff_clash.dcm",
          "narc__ss_act_lz7__eff_shoot_bomb__eff_shoot_bomb.dcm", "narc__ss_player_lz7__son__son.dcm",
          "narc__ss_player_lz7__son__son_ball.dcm"]


# ------------------------------------------------------------------ 3D
def matbake() -> Path:
    exe = ROOT / "build/ps1/host/sp_matbake"
    src = ROOT / "tools/ps1/sp_matbake.c"
    mdl = ROOT / "dreamcast/game/model/model.c"
    if not exe.exists() or exe.stat().st_mtime < max(src.stat().st_mtime, mdl.stat().st_mtime):
        exe.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["cc", "-O1", "-I", str(ROOT / "dreamcast/game"), "-o", str(exe), str(src), str(mdl), "-lm"],
                       check=True)
    return exe


def spma(sky: str) -> bytes:
    """The section SPMA. du, dv are texels: the tracks only move the uv (no scale), whole texels at this size."""
    d = SP / "models"
    jobs = [(sky, ["mod__ss.dct"]), ("mod__ss_eme_light__ss_eme_light.dcm", ["mod__ss.dcp"]),
            ("narc__ss_act_lz7__eff_clash__eff_clash.dcm", ["narc__ss_act_lz7__eff_clash.dcc"]),
            ("narc__ss_act_lz7__eff_shoot_bomb__eff_shoot_bomb.dcm",
             ["narc__ss_act_lz7__eff_shoot_bomb.dcc", "narc__ss_act_lz7__eff_shoot_bomb.dcp"])]
    head, body = bytearray(), bytearray()
    base = 4 + 40 * len(jobs)
    for name, sets in jobs:
        out = subprocess.run([str(matbake()), str(d / name)] + [str(d / s) for s in sets], check=True,
                             capture_output=True, text=True).stdout
        tex = [(t["w"], t["h"]) for t in rcm._parse_dcm(d / name)["textures"]]
        rows = [list(map(int, ln.split())) for ln in out.splitlines()]
        nf, nm = rows[-1][0] + 1, rows[-1][1] + 1
        head += name.encode()[:31].ljust(32, b"\0") + struct.pack("<HHI", nf, nm, base + len(body))
        for (_f, _m, t, alpha, _dif, a, dd, e, f) in rows:
            if a != 4096 or dd != 4096:
                raise SystemExit(f"pack_special: {name}: a scaled texture animation")
            w, h = tex[max(t, 0)]
            body += struct.pack("<bBbb", t, alpha, round(e * w / 4096), round(f * h / 4096))
    return struct.pack("<I", len(jobs)) + bytes(head) + bytes(body)


def spnm(files: list[str]) -> bytes:
    """The section SPNM: one normal per packed face, from the converter's own face walk (quads of a strip, a triangle
    list's triangles): the mean of the vertex normals."""
    head, body = bytearray(), bytearray()
    base = 4 + 40 * len(files)
    for name in files:
        m = rcm._parse_dcm(SP / "models" / name)
        n = 0
        start = len(body)
        for first, count, prim in m["strips"]:
            v = m["vertices"]
            if prim == 0:
                groups = [range(first + i, first + i + 3) for i in range(0, count - 2, 3)]
            elif prim == 1:
                groups = [range(first + i, first + i + 4) for i in range(0, count - 3, 4)]
            elif prim == 3 and count % 2 == 0:
                groups = [range(first + 2 * i, first + 2 * i + 4) for i in range(count // 2 - 1)]
            else:
                groups = [range(first + k, first + k + 3) for k in range(count - 2)]
            for g in groups:
                s = [sum(v[i][5 + k] for i in g) for k in range(3)]
                ln = sum(c * c for c in s) ** 0.5 or 1
                body += struct.pack("<bbbb", *[max(-127, min(127, round(127 * c / ln))) for c in s], 0)
                n += 1
        head += name.encode()[:31].ljust(32, b"\0") + struct.pack("<HHI", n, 0, base + start)
    return struct.pack("<I", len(files)) + bytes(head) + bytes(body)


def pipe_order(name: str):
    """(how far along the half-pipe a point is, in units; the point d units further) of a pipe piece, or None: the
    curves turn about the model's origin, 191 units away."""
    if name not in PIPE:
        return None
    if any(k in name for k in ("_left_", "_right_", "_up_", "_down_")):
        k = 0 if "_left_" in name or "_right_" in name else 1
        side = 1 if "_left_" in name or "_down_" in name else -1   # the sign of its x or y

        def further(p, d):
            r, a = math.hypot(p[k], p[2]), math.atan2(-p[2], abs(p[k])) + d / 191
            q = list(p)
            q[k], q[2] = side * r * math.cos(a), -r * math.sin(a)
            return q
        return lambda p: 191 * math.atan2(-p[2], abs(p[k])), further
    return lambda p: -p[2], lambda p, d: [p[0], p[1], p[2] - d]


def stage_pack(n: int, out: Path) -> None:
    sky = f"mod__ss_map_sky{n:02d}__ss_map_sky{n:02d}.dcm"
    eme = f"mod__ss_eme{n:02d}__ss_eme{n:02d}.dcm"
    files = PIPE + [sky] + COMMON + [eme]
    files += [p.name for p in sorted((SP / "models").glob("narc__ss_*.dc[av]"))]
    pack_boss.build_boss_pak("cs", out, stride=2, files=files, models_dir=SP / "models",
                             anim_opts={"compact": True}, extra=[("SPMA", spma(sky)), ("SPNM", spnm([eme]))],
                             subdivide=False, face_order=pipe_order)


# ------------------------------------------------------------------ 2D
# The boss runtime's first five pages hold the 3D textures; every other 64 x 256 column is this plan's.
P3D = {(448, 0), (768, 0), (832, 0), (448, 256), (512, 256)}
BG8 = [(320, 0), (384, 0), (320, 256), (384, 256)]          # the two 256 x 192 pictures and their captions below them
PAGES4 = [(x, y) for y in (0, 256) for x in range(320, 1024, 64) if (x, y) not in P3D and (x, y) not in BG8]
CLUT_ROWS = list(range(240, 256)) + [496, 497] + list(range(499, 506))   # x 0..319, clear of the boss runtime's rows
STP = 0x8000


def ps1col(c: int) -> int:
    """ARGB1555 -> the PS1's BGR555, opaque (bit 15 set: black stays drawn, semi-transparent commands blend it)"""
    return STP | (c & 31) << 10 | (c & 0x3E0) | (c >> 10) & 31


def reduce_colours(px: list[int], limit: int) -> list[int]:
    """An image with more than `limit` colours: its rarest colours go to the nearest kept one."""
    count: dict[int, int] = {}
    for c in px:
        if c:
            count[c] = count.get(c, 0) + 1
    if len(count) <= limit:
        return px
    keep = sorted(count, key=lambda c: -count[c])[:limit]

    def near(c):
        return min(keep, key=lambda k: sum(((c >> s & 31) - (k >> s & 31)) ** 2 for s in (0, 5, 10)))
    m = {c: (c if c in keep else near(c)) for c in count}
    return [m[c] if c else 0 for c in px]


class Vram:
    """4 bpp images (a list of PS1 colours, 0 = transparent) placed in the free pages, with shared 16-entry CLUTs."""

    def __init__(self):
        self.items = []            # (w, h, pixels)
        self.index = {}

    def add(self, w: int, h: int, px: list[int]) -> int:
        key = (w, h, tuple(px))
        if key not in self.index:
            self.index[key] = len(self.items)
            self.items.append((w, h, reduce_colours(px, 15)))
        return self.index[key]

    def place(self):
        order = sorted(range(len(self.items)), key=lambda i: (-self.items[i][1], -self.items[i][0]))
        pos = {}
        shelves = []               # [page, y, height, x]
        tops = {}                  # page -> next free row
        for i in order:
            w, h, _ = self.items[i]
            aw = (w + 3) & ~3
            if aw > 256 or h > 255:
                raise SystemExit(f"pack_special: a {w} x {h} image does not fit a page")
            for s in shelves:
                if h <= s[2] and s[3] + aw <= 252 and aw <= 252:
                    pos[i] = (s[0], s[3], s[1])
                    s[3] += aw
                    break
            else:
                for pg in range(len(PAGES4)):
                    if tops.get(pg, 0) + h <= 255:
                        break
                else:
                    raise SystemExit("pack_special: the sprites do not fit the free VRAM pages")
                y = tops.get(pg, 0)
                tops[pg] = y + h
                shelves.append([pg, y, h, aw])
                pos[i] = (pg, 0, y)
        self.npages = len(tops)
        # CLUTs: first fit, the images with the most colours first
        groups: list[set] = []
        gof = {}
        for i in sorted(range(len(self.items)), key=lambda i: -len(set(self.items[i][2]))):
            cs = set(self.items[i][2]) - {0}
            best = None
            for g, have in enumerate(groups):
                if len(have | cs) <= 15 and (best is None or len(have & cs) > len(groups[best] & cs)):
                    best = g
            if best is None:
                best = len(groups)
                groups.append(set())
            groups[best] |= cs
            gof[i] = best
        self.cluts = [[0] + sorted(g) + [0] * (15 - len(g)) for g in groups]
        self.pages = [bytearray(32768) for _ in range(self.npages)]
        self.where = {}
        for i, (w, h, px) in enumerate(self.items):
            pg, x0, y0 = pos[i]
            lut = {c: k for k, c in enumerate(self.cluts[gof[i]]) if c}
            page = self.pages[pg]
            for y in range(h):
                for x in range(w):
                    c = px[y * w + x]
                    if c:
                        xx = x0 + x
                        page[(y0 + y) * 128 + (xx >> 1)] |= lut[c] << ((xx & 1) * 4)
            self.where[i] = (pg, x0, y0, gof[i])


def dspr(d: Path):
    fb = (d / "frames.bin").read_bytes()
    _, npages, nimg, _na, _nf, _ = struct.unpack_from("<HHHHHH", fb, 4)
    pages = []
    for p in range(npages):
        w, h = struct.unpack_from("<HH", fb, 16 + 4 * p)
        raw = (d / f"atlas{p}.argb1555").read_bytes()
        pages.append((w, h, struct.unpack(f"<{w * h}H", raw)))
    imgs = [struct.unpack_from("<BBHHHHhhH", fb, 16 + 4 * npages + 16 * i) for i in range(nimg)]
    return fb, npages, pages, imgs


def mnbg(name: str, art: Path):
    p = art / "bg" / (name + ".mnbg")
    b = (p if p.exists() else SP / "bg" / (name + ".mnbg")).read_bytes()
    w, h = struct.unpack_from("<HH", b, 4)
    return w, h, struct.unpack_from("<256H", b, 16), b[528:528 + w * h]


def language_pack(lang: str, art: Path) -> bytes:
    v = Vram()
    sets = []
    for sid in ("act__ac_spst", f"act__ac_spst_{lang}", "act__ac_spst_ann", "act__ac_spst_efct", "act__ac_spst_pad",
                "act__ac_spst_gmk"):
        d = art / "sprites" / sid if sid.endswith("_pad") else SP / "sprites" / sid
        fb, npages, pages, imgs = dspr(d)
        ids = []
        for (pg, _row, x, y, w, h, _ox, _oy, _p) in imgs:
            if not w or not h:
                ids.append(None)
                continue
            pw, _ph, px = pages[pg]
            ids.append(v.add(w, h, [ps1col(c) if c & 0x8000 else 0 for yy in range(h)
                                    for c in px[(y + yy) * pw + x:(y + yy) * pw + x + w]]))
        sets.append((fb, npages, imgs, ids))
    # the intro's logo: sp_stdm_base_a, x 13 y 46, 233 x 108, its two most frequent colours (the stripes) and index 0
    # keyed out (sp_draw.c bg_tex(7))
    w, h, pal, px = mnbg("sp_stdm_base_a", art)
    crop = [px[(46 + y) * w + 13 + x] for y in range(108) for x in range(233)]
    by = sorted(range(256), key=lambda i: (-px.count(i), i))[:2]     # counted over the whole picture, by index
    logo_px = [0 if not c or c in by else STP | (pal[c] & 0x7FFF) for c in crop]
    ncol = len(set(logo_px) - {0})
    logo = v.add(233, 108, logo_px)
    v.place()

    clut16 = []                                  # (x, y) of every shared CLUT
    rows = {}
    bg_rows = CLUT_ROWS[:4]
    for i, c in enumerate(v.cluts):
        r, k = divmod(i, 20)
        y = CLUT_ROWS[4 + r]
        rows.setdefault(y, bytearray(640))[k * 32:k * 32 + 32] = struct.pack("<16H", *c)
        clut16.append((k * 16, y))

    # 8 bpp pictures: base_b with the stage caption under it, cldm_base with its caption
    bgpages = {p: bytearray(32768) for p in BG8}
    pics = []
    for k, (name, col, y0) in enumerate((("sp_stdm_base_b", 0, 0), (f"sp_stdm_caption_{lang}", 0, 192),
                                         ("sp_cldm_base", 2, 0), ("sp_cldm_caption", 2, 192))):
        w, h, pal, px = mnbg(name, art)
        for y in range(h):
            for half in (0, 1):
                bgpages[BG8[col + half]][(y0 + y) * 128:(y0 + y) * 128 + 128] = px[y * w + 128 * half:y * w + 128 * half + 128]
        rows.setdefault(bg_rows[k], bytearray(640))[:512] = struct.pack(
            "<256H", 0, *[STP | (c & 0x7FFF) for c in pal[1:]])
        pics.append(struct.pack("<HHHHHH", BG8[col][0], BG8[col][1] + y0, w, h, 0, bg_rows[k]))
        if k == 0:
            backdrop = STP | (pal[0] & 0x7FFF)   # an opaque layer: index 0 is the backdrop colour, not a hole
            struct.pack_into("<H", rows[bg_rows[0]], 0, backdrop)

    def attrs(i):
        pg, x, y, g = v.where[i]
        px_, py_ = PAGES4[pg]
        cx, cy = clut16[g]
        return (px_ >> 6) | (py_ >> 8) << 4, x, y, cy << 6 | cx >> 4

    # the resident part: u32 offset per DSPR table (6), the logo {tpage, u, v, w, h, clut}, the four pictures
    tables = []
    for fb, npages, imgs, ids in sets:
        t = bytearray(fb)
        for i, im in enumerate(imgs):
            at = 16 + 4 * npages + 16 * i
            tp, x, y, cl = attrs(ids[i]) if ids[i] is not None else (0, 0, 0, 0)
            struct.pack_into("<HHHHHhhH", t, at, tp, x, y, im[4], im[5], im[6], im[7], cl)
        while len(t) & 3:
            t.append(0)
        tables.append(bytes(t))
    tp, x, y, cl = attrs(logo)
    fixed = struct.pack("<HHHHHH", tp, x, y, 233, 108, cl) + b"".join(pics)
    base = 24 + len(fixed)
    res = bytearray(struct.pack("<6I", *[base + sum(len(t) for t in tables[:k]) for k in range(6)]) + fixed)
    for t in tables:
        res += t

    pages = [(p, bytes(bgpages[p])) for p in BG8] + [(PAGES4[i], bytes(b)) for i, b in enumerate(v.pages)]
    rowl = sorted(rows.items())
    if len(v.cluts) > 20 * (len(CLUT_ROWS) - 4):
        raise SystemExit(f"pack_special: {len(v.cluts)} CLUTs")
    ressec = (len(res) + 2047) // 2048
    first = 1 + ressec
    csec = first + 16 * len(pages)
    head = struct.pack("<4s5I", b"SPS2", len(res), len(pages), len(rowl), first, csec)
    head += b"".join(struct.pack("<HH", *p) for p, _ in pages) + b"".join(struct.pack("<H", y) for y, _ in rowl)
    out = head.ljust(2048, b"\0") + bytes(res).ljust(ressec * 2048, b"\0") + b"".join(b for _, b in pages)
    out += b"".join(bytes(b) for _, b in rowl)
    print(f"pack_special: {lang}: {len(v.items)} images, {v.npages}/{len(PAGES4)} 4 bpp pages, {len(v.cluts)} CLUTs, "
          f"logo {ncol} colours, resident {len(res):,} B")
    return out


# ------------------------------------------------------------------ the archive
def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    out = Path(sys.argv[1])
    tree = out / "sp"
    (tree / "3d").mkdir(parents=True, exist_ok=True)
    (tree / "2d").mkdir(exist_ok=True)
    (tree / "ss").mkdir(exist_ok=True)
    art = out / "sp_art"
    sp_padart.build(art)
    for lang in LANGS:
        (tree / "2d" / f"{lang}.sps").write_bytes(language_pack(lang, art))
    for n in range(7):
        stage_pack(n, tree / "3d" / f"ss{n}.pak")
    (tree / "spdata.bin").write_bytes((SP / "spdata.bin").read_bytes())
    for p in sorted((SP / "ss").iterdir()):
        if p.suffix in (".sst", ".ssd"):
            (tree / "ss" / p.name).write_bytes(p.read_bytes())
    sys.argv = ["pack_vfs.py", str(out / "SP.PAK"), "--dir", str(tree), "special"]
    pack_vfs.main()


if __name__ == "__main__":
    main()

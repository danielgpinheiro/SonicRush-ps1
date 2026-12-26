#!/usr/bin/env python3
"""P14: Pack PS1 front-end menu assets:
  1. build/ps1/packs/MNDATA.PAK — indexed 2048-byte-aligned archive of all 6-language
     menu BGs (.mnbg), menu BAC sprites (frames/palettes/pt4, plus .pt8 for the 4
     ARGB1555 TitleDemo pages), .ama animations, menudata.bin, font8.bin,
     sound_test.sld, and navi/faces_{t,c}.bin.
  2. build/ps1/packs/MN3D.PAK — RPAK with Sonic + Blaze .pm1 models, all 3 menu
     animation sets (set 0: son.dca {0,2,55,57}; set 1: all menu.dca; set 2: all
     menu_ex.dca) + visibility sets + streamed MTPG/MTPL VRAM tail.
  3. build/ps1/audio/srb/SYS.SRB (+ SYS_A06.SRB, SYS_A07.SRB) — PS1 SPU ADPCM
     system/menu SFX & voice banks (via rushconv.srb.convert).

Usage:
    python3 -I tools/ps1/pack_menus.py [--no-srb]
"""
from __future__ import annotations

import glob
import os
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ps1"))
import pack_player as pp  # noqa: E402
from rushconv.light import lighten


def fnv1a_lower(s: str) -> int:
    h = 2166136261
    for ch in s.lower().encode("ascii"):
        h = ((h ^ ch) * 16777619) & 0xFFFFFFFF
    return h


def untwiddle_pt4_to_linear(pt4: bytes, w: int, h: int) -> bytes:
    """Convert Dreamcast PVR Morton-twiddled 4bpp .pt4 to PS1 native linear 4bpp
    (row-major, low nibble = even x, high nibble = odd x)."""
    s = min(w, h)
    # Precompute bit-spread tables for 0..s-1
    ex = [0] * s
    ey = [0] * s
    for v in range(s):
        mx = my = 0
        b = 0
        while (1 << b) < s:
            if (v >> b) & 1:
                my |= 1 << (2 * b)
                mx |= 1 << (2 * b + 1)
            b += 1
        ex[v] = mx
        ey[v] = my
    out = bytearray((w * h) // 2)
    ss = s * s
    half_w = w >> 1
    if w >= h:
        # Horizontal row of s x s twiddled blocks
        for y in range(h):
            my = ey[y]
            row_off = y * half_w
            for bx in range(w // s):
                blk_base = bx * ss
                x0 = bx * s
                for lx in range(0, s, 2):
                    m0 = blk_base + my + ex[lx]
                    m1 = blk_base + my + ex[lx + 1]
                    p0 = (pt4[m0 >> 1] >> ((m0 & 1) * 4)) & 15
                    p1 = (pt4[m1 >> 1] >> ((m1 & 1) * 4)) & 15
                    out[row_off + ((x0 + lx) >> 1)] = p0 | (p1 << 4)
    else:
        # Vertical column of s x s twiddled blocks
        for by in range(h // s):
            blk_base = by * ss
            y0 = by * s
            for ly in range(s):
                my = ey[ly]
                row_off = (y0 + ly) * half_w
                for x in range(0, w, 2):
                    m0 = blk_base + my + ex[x]
                    m1 = blk_base + my + ex[x + 1]
                    p0 = (pt4[m0 >> 1] >> ((m0 & 1) * 4)) & 15
                    p1 = (pt4[m1 >> 1] >> ((m1 & 1) * 4)) & 15
                    out[row_off + (x >> 1)] = p0 | (p1 << 4)
    return bytes(out)


def argb1555_to_pt8(raw: bytes, w: int, h: int) -> bytes:
    """Convert DC ARGB1555 (A1R5G5B5) page to PS1 .pt8:
    512-byte PS1 BGR555 CLUT (entry 0 = 0x0000 transparent) + w*h uint8 indices.
    Uses exact palette if <= 255 opaque colors, else 5-bit popularity + nearest BGR555."""
    pixels = struct.unpack(f"<{w * h}H", raw)
    # Count unique opaque colors converted to PS1 BGR555 (bits 0..4=R, 5..9=G, 10..14=B)
    counts: dict[int, int] = {}
    ps1_px = [0] * (w * h)
    for i, c in enumerate(pixels):
        if (c & 0x8000) == 0:
            ps1_px[i] = 0
            continue
        r = (c >> 10) & 31
        g = (c >> 5) & 31
        b = c & 31
        p = r | (g << 5) | (b << 10)
        if p == 0:
            p = 0x0421  # near-black opaque (0x0000 is transparent on PS1)
        ps1_px[i] = p
        counts[p] = counts.get(p, 0) + 1

    # Build 256-entry CLUT (0 = transparent)
    clut = [0] * 256
    if len(counts) <= 255:
        pal_cols = sorted(counts.keys())
        cmap = {c: idx + 1 for idx, c in enumerate(pal_cols)}
        for idx, c in enumerate(pal_cols):
            clut[idx + 1] = c
        indices = bytearray(cmap[p] if p != 0 else 0 for p in ps1_px)
    else:
        # Take top 255 colors by frequency, map remaining by squared RGB distance
        top = [c for c, _ in sorted(counts.items(), key=lambda kv: -kv[1])[:255]]
        for idx, c in enumerate(top):
            clut[idx + 1] = c
        rgb = [(c & 31, (c >> 5) & 31, (c >> 10) & 31) for c in top]
        cmap: dict[int, int] = {c: idx + 1 for idx, c in enumerate(top)}
        for c in counts:
            if c in cmap:
                continue
            r0, g0, b0 = c & 31, (c >> 5) & 31, (c >> 10) & 31
            best_i = 1
            best_d = 1 << 30
            for idx, (r1, g1, b1) in enumerate(rgb):
                d = (r0 - r1) ** 2 + (g0 - g1) ** 2 + (b0 - b1) ** 2
                if d < best_d:
                    best_d = d
                    best_i = idx + 1
            cmap[c] = best_i
        indices = bytearray(cmap[p] if p != 0 else 0 for p in ps1_px)

    return struct.pack("<256H", *clut) + bytes(indices)


def detail_area(px: bytes, w: int, h: int, pal: tuple[int, ...], threshold: int = 20, share: float = .006) -> int:
    """The part of a picture with fine detail (a texel unlike both its neighbours), in sixteenths of its size: x0, x1 - 1,
    y0, y1 - 1, four bits each; 0 = none. A scaled picture is drawn a second time there (REG-165, ps1/render/ovl2d.hh): the
    flat backgrounds show no doubled or missing rows, and the GPU has no time to spare for them."""
    rgb = [((c & 31) * 8, (c >> 5 & 31) * 8, (c >> 10 & 31) * 8) for c in pal]
    rgb[0] = (-1000, -1000, -1000)
    far = [bytes(max(abs(p - q) for p, q in zip(a, b)) > threshold for b in rgb) for a in rgb]
    cells = [0] * 256
    for y in range(h):
        row, up, down = px[y * w:y * w + w], px[y * w - w:y * w] if y else None, px[y * w + w:y * w + 2 * w] if y + 1 < h else None
        for x in range(w):
            f = far[row[x]]
            if (0 < x < w - 1 and f[row[x - 1]] and f[row[x + 1]]) or (up and down and f[up[x]] and f[down[x]]):
                cells[(y * 16 // h) * 16 + x * 16 // w] += 1
    on = [(i & 15, i >> 4) for i, n in enumerate(cells) if n * 256 > share * w * h]
    if not on:
        return 0
    xs, ys = [x for x, _ in on], [y for _, y in on]
    return min(xs) | max(xs) << 4 | min(ys) << 8 | max(ys) << 12 or 0x1010


def with_detail(b: bytes) -> bytes:
    w, h = struct.unpack_from("<HH", b, 4)
    if w * h < 2048 or len(b) < 528 + w * h:
        return b
    return b[:14] + struct.pack("<H", detail_area(b[528:528 + w * h], w, h, struct.unpack_from("<256H", b, 16))) + b[16:]


def navi_faces(name: str, b: bytes) -> list[tuple[str, bytes]]:
    """The navigator's faces on the zone map (NVFM, dreamcast/game/menus/mn_navi.c), 0.4 MB, too much to hold at once:
    the file keeps the pictures of the idle and the blink sequence, and the ones of each other sequence (2..8) go to
    navi/face_<c><n>.bin: "NVFS", u16 count, u16 0, count x {u16 frame, u16 0, u32 offset, u32 size}, the RLE pictures."""
    n, npal = struct.unpack_from("<H", b, 6)[0], struct.unpack_from("<H", b, 16)[0]
    seqs = [(struct.unpack_from("<H", b, 20 + 100 * k)[0], b[24 + 100 * k:120 + 100 * k]) for k in range(14)]
    used = [sorted({fr[2 * i + 1] for i in range(cnt)}) for cnt, fr in seqs]
    index = 20 + 14 * 100 + 512 * npal
    data = index + 12 * n
    pal, off, size = zip(*(struct.unpack_from("<H2xII", b, index + 12 * i) for i in range(n)))

    def pack(frames):
        table, blob = {}, b""
        for i in frames:
            table[i] = (len(blob), size[i])
            blob += b[data + off[i]:data + off[i] + size[i]]
        return table, blob

    base = sorted({*used[0], *used[1]})
    table, blob = pack(base)
    out = [(f"navi/{name}", b[:index] + b"".join(struct.pack("<H2xII", pal[i], *table.get(i, (0, 0))) for i in range(n)) + blob)]
    for k in range(2, 9):
        table, blob = pack([i for i in used[k] if i not in base])
        out.append((f"navi/face_{name[6]}{k}.bin", b"NVFS" + struct.pack("<2H", len(table), 0)
                    + b"".join(struct.pack("<H2xII", i, *t) for i, t in table.items()) + blob))
    return out


def rle(b: bytes) -> bytes:
    """the packing of the navigator's faces (mn_navi.c navi_unpack)"""
    out, lit, i = bytearray(), bytearray(), 0

    def flush():
        while lit:
            out.append(min(len(lit), 128) - 1)
            out.extend(lit[:128])
            del lit[:128]

    while i < len(b):
        n = 1
        while n < 130 and i + n < len(b) and b[i + n] == b[i]:
            n += 1
        if n >= 3:
            flush()
            out += bytes((n + 0x7D, b[i]))
            i += n
        else:
            lit.append(b[i])
            i += 1
    flush()
    return bytes(out)


def navi_messages(bg_dir: Path) -> list[tuple[str, bytes]]:
    """REG-157: the navigator's messages of a language in one file (26 to 39 KB), so that the zone map and the act select
    read none while the music plays: "NVMS", u16 count, u16 0, count x {u32 offset, u32 size, u32 unpacked size}, RLE."""
    out = []
    for c in "tc":
        for lang in ("jpn", "eng", "fra", "deu", "ita", "spa"):
            files = {int(p.stem[-2:]): p.read_bytes() for p in bg_dir.glob(f"navi_{c}_{lang}_[0-9][0-9].mnbg")}
            if not files:
                raise SystemExit(f"no messages navi_{c}_{lang}_NN.mnbg in {bg_dir}")
            n = max(files) + 1
            table, blob = b"", b""
            for i in range(n):
                raw = files.get(i, b"")
                packed = rle(raw)
                table += struct.pack("<3I", 8 + 12 * n + len(blob), len(packed), len(raw))
                blob += packed
            out.append((f"navi/msg_{c}_{lang}.bin", b"NVMS" + struct.pack("<2H", n, 0) + table + blob))
    return out


def collect_menu_bacs() -> list[str]:
    bac_root = ROOT / "build/dreamcast/sprites/bac"
    bac_dirs: set[str] = set()
    # Scan all menu C sources and filetables.txt
    import re
    bacs: set[str] = set()
    for p in sorted((ROOT / "dreamcast/game/menus").glob("*.c")):
        if p.name == "mn_extraact.c":
            continue
        txt = p.read_text()
        for m in re.finditer(r'"([^"]+\.bac)"', txt):
            bacs.add(m.group(1))
    ft = ROOT / "build/dreamcast/menus/filetables.txt"
    if ft.exists():
        for line in ft.read_text().splitlines():
            for tok in line.split():
                if tok.endswith(".bac"):
                    bacs.add(tok)
    for s in bacs:
        s2 = s.lstrip("/").rsplit(".", 1)[0].replace("/", "__")
        if "%" in s2:
            prefix = s2.split("%")[0]
            for d in glob.glob(str(bac_root / f"{prefix}*")):
                if os.path.isdir(d):
                    bac_dirs.add(os.path.basename(d))
        else:
            if (bac_root / s2).is_dir():
                bac_dirs.add(s2)
    for pat in (
        "act__mnu_*", "act__title*", "act2__zmap*", "act__font_*",
        "act__caution*", "act__zmap*", "act__nv_*",
    ):
        for d in glob.glob(str(bac_root / pat)):
            if os.path.isdir(d):
                bac_dirs.add(os.path.basename(d))
    return sorted(bac_dirs)


def card_icon() -> bytes:
    """P16: the ROM banner's 32x32 picture as a memory card icon: 16 x BGR555 (entry 0 transparent) + 16x16 4 bpp
    (low nibble left). Each pixel is the mean of a 2x2 block, matched to the banner's own palette."""
    from PIL import Image
    ban = ROOT / "extract/eur/banner"
    bm = Image.open(ban / "bitmap.png").convert("RGBA")
    pal_im = Image.open(ban / "palette.png").convert("RGBA")
    # the extracted PNGs hold the DS colours with red and blue exchanged (checked against the ROM banner's palette)
    pal = [pal_im.getpixel((i, 0))[:3] for i in range(16)]
    clut = [0] + [((r >> 3) << 10 | (g >> 3) << 5 | (b >> 3)) or 0x8000 for r, g, b in pal[1:]]
    idx = []
    for y in range(0, 32, 2):
        for x in range(0, 32, 2):
            px = [bm.getpixel((x + i, y + j)) for j in range(2) for i in range(2)]
            px = [p[:3] for p in px if p[3]]
            if len(px) < 2:
                idx.append(0)
                continue
            mean = [sum(p[k] for p in px) / len(px) for k in range(3)]
            idx.append(min(range(1, 16), key=lambda i: sum((mean[k] - pal[i][k]) ** 2 for k in range(3))))
    return struct.pack("<16H", *clut) + bytes(idx[i] | idx[i + 1] << 4 for i in range(0, 256, 2))


SCENES = ("mn_main", "mn_core", "mn_title", "mn_titledemo", "mn_titlemenu", "mn_psel", "mn_zonemap", "mn_navi", "mn_actsel",
          "mn_timeattack", "mn_timeselect", "mn_records", "mn_results", "mn_options", "mn_msgbox", "mn_vs", "mn_story")
LANGS = ("jpn", "eng", "fra", "deu", "ita", "spa")


def load_order(keys: list[str]) -> list[str]:
    """The files as the screens read them: by screen, what all languages share, then each language; in a screen as its source
    names them. In the order of the hashes the drive jumped before every file (REG-162)."""
    import re
    rank: dict[str, tuple[int, int]] = {}
    for si, scene in enumerate(SCENES):
        txt = (ROOT / f"dreamcast/game/menus/{scene}.c").read_text()
        for m in re.finditer(r'"/?([^"\s]+)\.(bac|bbg|ama)"', txt):
            name = {"bac": "spr/" + m[1].replace("/", "__"), "bbg": "bg/" + m[1].rsplit("/", 1)[-1], "ama": m[1]}[m[2]]
            rank.setdefault(name, (si, m.start()))

    def place(key: str) -> tuple:
        name = key.rsplit("/", 1)[0] if key.startswith("spr/") else key.rsplit(".", 1)[0]
        if key.startswith("navi/") or key.startswith("bg/navi_"):
            r = (SCENES.index("mn_navi"), 0)
        else:
            r = rank.get(name, (len(SCENES), 0))
        lang = next((i + 1 for i, l in enumerate(LANGS) if f"_{l}" in name), 0)
        return (r[0], lang, r[1], name)

    return sorted(keys, key=place)      # (stable: the files of a sprite stay together, as read)


def build_mndata(out_path: Path) -> None:
    mn_dir = ROOT / "build/dreamcast/menus"
    bac_root = ROOT / "build/dreamcast/sprites/bac"

    entries: list[tuple[str, bytes]] = []

    # Core data files
    for fn in ("menudata.bin", "font8.bin", "sound_test.sld"):
        p = mn_dir / fn
        if not p.exists():
            raise SystemExit(f"missing {p}")
        entries.append((fn, p.read_bytes()))

    entries.append(("mcicon.bin", card_icon()))

    # Keyframe animations (.ama)
    for p in sorted((mn_dir / "ama").glob("*.ama")):
        entries.append((f"ama/{p.name}", p.read_bytes()))

    # All menu BGs (.mnbg)
    for p in sorted((mn_dir / "bg").glob("*.mnbg")):
        b = p.read_bytes()  # the navigator's messages are drawn from navi_messages, once
        entries.append((f"bg/{p.name}", b if p.name.startswith("navi_") else with_detail(b)))

    # Navi faces
    for fn in ("faces_t.bin", "faces_c.bin"):
        p = mn_dir / "navi" / fn
        if p.exists():
            entries += navi_faces(fn, p.read_bytes())
    entries += navi_messages(mn_dir / "bg")

    # All menu BACs across all 6 languages
    bac_dirs = collect_menu_bacs()
    pt8_count = 0
    for dname in bac_dirs:
        d = bac_root / dname
        fb = (d / "frames.bin").read_bytes()
        entries.append((f"spr/{dname}/frames.bin", fb))
        palp = d / "palettes.bin"
        if palp.exists():
            entries.append((f"spr/{dname}/palettes.bin", palp.read_bytes()))
        npages = struct.unpack_from("<H", fb, 6)[0]
        for pi in range(npages):
            w, h = struct.unpack_from("<HH", fb, 16 + pi * 4)
            pt4 = d / f"atlas{pi}.pt4"
            if pt4.exists():
                entries.append((f"spr/{dname}/atlas{pi}.pt4", untwiddle_pt4_to_linear(pt4.read_bytes(), w, h)))
            else:
                argb = d / f"atlas{pi}.argb1555"
                if argb.exists():
                    entries.append((f"spr/{dname}/atlas{pi}.pt8", argb1555_to_pt8(argb.read_bytes(), w, h)))
                    pt8_count += 1

    # Verify zero FNV-1a collisions
    seen: dict[int, str] = {}
    hashed: list[tuple[int, str, bytes]] = []
    for key, data in entries:
        h = fnv1a_lower(key)
        if h in seen:
            raise SystemExit(f"MNDATA hash collision: {key} vs {seen[h]} ({h:#x})")
        seen[h] = key
        hashed.append((h, key, data))
    hashed.sort(key=lambda x: x[0])

    # Layout: TOC header (16 + 12*N bytes, sector-padded), then sector-aligned payloads
    toc_bytes = 16 + 12 * len(hashed)
    toc_sectors = (toc_bytes + 2047) // 2048
    cur_sec = toc_sectors
    toc = bytearray(toc_sectors * 2048)
    struct.pack_into("<4sHHII", toc, 0, b"MNPK", 1, len(hashed), toc_sectors, 0)

    chunks = [bytes(toc)]
    body_toc = bytearray(toc)
    slot = {key: idx for idx, (_h, key, _d) in enumerate(hashed)}
    files = {key: (h, data) for h, key, data in hashed}
    for key in load_order([k for k, _d in entries]):
        h, data = files[key]
        struct.pack_into("<III", body_toc, 16 + slot[key] * 12, h, cur_sec, len(data))
        pad = (-len(data)) & 2047
        chunks.append(data)
        if pad:
            chunks.append(b"\0" * pad)
        cur_sec += (len(data) + 2047) // 2048

    chunks[0] = bytes(body_toc)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    blob = b"".join(chunks)
    out_path.write_bytes(blob)
    print(f"MNDATA.PAK: {len(blob):,} B ({cur_sec} sectors), {len(hashed)} files "
          f"(TOC {toc_sectors} sec = {toc_sectors*2048} B, {len(bac_dirs)} BACs, {pt8_count} pt8)")


def normal8(n: bytes) -> bytes:
    """a Q12 normal as three signed bytes, 127 = 1"""
    return struct.pack("<3b", *(max(-127, min(127, round(c * 127 / 4096))) for c in struct.unpack("<3h", bytes(n))))


def vtx12n(data: bytes) -> bytes:
    """vtx12 with the normal: x, y, z, u8 palette index, i8 nx, page u, v, i8 ny, nz (pm1MenuDrawOrtho)"""
    out = bytearray()
    for i in range(0, len(data), 20):
        assert data[i + 7] == 0, "more than 256 palette matrices"
        out += data[i:i + 7] + data[i + 8:i + 9] + data[i + 14:i + 16] + data[i + 9:i + 11]
    return bytes(out)


def place(pool: list[bytes], block: list[bytes]) -> int:
    """where `block` is in `pool`; it is added when it is not there yet (the heads with other eyes are the same points)"""
    n = len(block)
    for i in range(len(pool) - n + 1):
        if pool[i] == block[0] and pool[i:i + n] == block:
            return i
    pool.extend(block)
    return len(pool) - n


LIGHT = {"son": .48, "blz": .44}     # how many of the triangles drawn the light figures keep


def build_mn3d(out_path: Path) -> None:
    mp = ROOT / "build/ps1/packs/MODELS.PAK"
    M = pp.read_pak(mp)
    mh = M["MDLH"]
    n = len(mh) // 64
    by_name = {mh[k * 64 + 4:k * 64 + 20].split(b"\0")[0].decode("latin-1"): k for k in range(n)}

    atlas = pp.Atlas()
    cluts: list[bytes] = []
    cmap: dict[bytes, int] = {}
    headers, joints, palettes, materials, texes, limbs, vertices, faces = ([] for _ in range(8))

    # Model 0 = Sonic, 1 = Blaze, 2 and 3 = the light ones for two figures at a time (REG-164)
    light = []
    for name in ("son", "blz"):
        k = by_name[name]
        h = list(struct.unpack_from(pp.MODEL_FMT, mh, k * 64))
        nj, npal, nmat, ntex, nlimb, nvtx, nface = h[3:10]
        jf, pf, mf, tf, lf, vf, ff = h[10:17]
        new_tex = bytearray()
        for t in range(ntex):
            page, flags, pal, tx, ty, tw, th = struct.unpack_from(pp.TEX_FMT, M["MTEX"], (tf + t) * 12)
            srcpage = M["MTPG"][page * pp.PAGE_BYTES:(page + 1) * pp.PAGE_BYTES]
            p, x, y = atlas.add(pp.rect(srcpage, tx, ty, tw, th), tw, th)
            palbytes = M["MTPL"][pal * pp.CLUT:(pal + 1) * pp.CLUT]
            if palbytes not in cmap:
                cmap[palbytes] = len(cluts)
                cluts.append(palbytes)
            new_tex += struct.pack(pp.TEX_FMT, p, flags, cmap[palbytes], x, y, tw, th)
        firsts = [len(joints), len(palettes), len(materials), len(texes), len(limbs), len(vertices), len(faces)]
        joints += [M["MJNT"][(jf + j) * 64:(jf + j + 1) * 64] for j in range(nj)]
        palettes += [M["MPAL"][(pf + p) * 8:(pf + p + 1) * 8] for p in range(npal)]
        m_mats = [M["MMAT"][(mf + m) * 28:(mf + m + 1) * 28] for m in range(nmat)]
        m_texs = [bytes(new_tex[t * 12:(t + 1) * 12]) for t in range(ntex)]
        raw_limbs = [M["MLIM"][(lf + l) * 16:(lf + l + 1) * 16] for l in range(nlimb)]
        raw_verts = [bytearray(M["MVTX"][(vf + v) * 20:(vf + v + 1) * 20]) for v in range(nvtx)]
        raw_faces = [M["MFAC"][(ff + f) * 8:(ff + f + 1) * 8] for f in range(nface)]
        m_limbs: list[bytes] = []
        m_verts: list[bytes] = []
        m_faces: list[bytes] = []

        # Recompute packed UVs for the new atlas placement and coalesce limbs like pack_player.py
        groups: dict[tuple, list[tuple[int, list[bytes], list[bytes]]]] = {}
        group_order: list[tuple] = []
        whole = []
        for lb in raw_limbs:
            l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(pp.LIMB_FMT, lb, 0)
            if l_nv == 0 or l_nf == 0:
                continue
            if l_mat < nmat:
                ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
                if ti < ntex:
                    _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(pp.TEX_FMT, m_texs[ti], 0)
                    rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
                    flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)
                    for vi in range(l_fv, min(l_fv + l_nv, nvtx)):
                        u_q11, v_q11 = struct.unpack_from("<hh", raw_verts[vi], 16)
                        u0 = (pp._wrap_coord((u_q11 * tw) >> 11, tw, rep_s, flp_s) + tx) & 0xFF
                        v0 = (pp._wrap_coord((v_q11 * th) >> 11, th, rep_t, flp_t) + ty) & 0xFF
                        struct.pack_into("<H", raw_verts[vi], 14, (v0 << 8) | u0)
            # the normal in 8 bits an axis: the menus light their models (REG-159)
            vs = [bytes(raw_verts[vi][:8]) + normal8(raw_verts[vi][8:14]) + bytes(3) + bytes(raw_verts[vi][14:16]) + bytes(4)
                  for vi in range(l_fv, min(l_fv + l_nv, nvtx))]
            fs = [raw_faces[fi] for fi in range(l_ff, min(l_ff + l_nf, nface))]
            mixed = (l_fl & 1) != 0
            whole.append(((l_mat, l_vis, l_visdef, l_pad), l_pi, mixed, [bytes(v) for v in raw_verts[l_fv:l_fv + l_nv]],
                          [tuple(f[4:4 + f[0]]) for f in fs]))
            key = (l_mat, l_vis, l_visdef, l_fl, -1 if mixed else l_pi, l_pad)
            if key not in groups:
                groups[key] = []
                group_order.append(key)
            groups[key].append((l_pi, vs, fs))

        def flush_batch(b_pi, b_mat, b_vis, b_visdef, b_fl, b_pad, b_verts, b_faces):
            if not b_verts or not b_faces:
                return
            if b_fl & 1:
                order = sorted(range(len(b_verts)), key=lambda idx: struct.unpack_from("<H", b_verts[idx], 6)[0])
                remap = [0] * len(b_verts)
                for new_i, old_i in enumerate(order):
                    remap[old_i] = new_i
                b_verts = [b_verts[old_i] for old_i in order]
                remapped_f = []
                for fbytes in b_faces:
                    kind, p1, p2, a, b, c, d = struct.unpack_from("<BBHBBBB", fbytes, 0)
                    remapped_f.append(struct.pack("<BBHBBBB", kind, p1, p2,
                                                  remap[a], remap[b], remap[c],
                                                  remap[d] if kind == 4 else 0))
                b_faces = remapped_f
            new_fv = place(m_verts, b_verts)
            new_ff = place(m_faces, b_faces)
            m_limbs.append(struct.pack(pp.LIMB_FMT, b_pi, new_fv, len(b_verts), new_ff, len(b_faces),
                                       b_mat, b_vis, b_visdef, b_fl, b_pad))

        for key in group_order:
            l_mat, l_vis, l_visdef, l_fl, pi_key, l_pad = key
            b_pi = 0 if pi_key < 0 else pi_key
            b_verts, b_vmap, b_faces = [], {}, []
            for item_pi, vs, fs in groups[key]:
                new_needed = sum(1 for v in set(vs) if v not in b_vmap)
                if b_verts and len(b_verts) + new_needed > 64:
                    flush_batch(b_pi, l_mat, l_vis, l_visdef, l_fl, l_pad, b_verts, b_faces)
                    b_verts, b_vmap, b_faces = [], {}, []
                if len(vs) > 64:
                    flush_batch(item_pi, l_mat, l_vis, l_visdef, l_fl, l_pad, vs, fs)
                    continue
                local_remap = []
                for v in vs:
                    idx = b_vmap.get(v)
                    if idx is None:
                        idx = len(b_verts)
                        b_vmap[v] = idx
                        b_verts.append(v)
                    local_remap.append(idx)
                for fbytes in fs:
                    kind, p1, p2, a, b, c, d = struct.unpack_from("<BBHBBBB", fbytes, 0)
                    b_faces.append(struct.pack("<BBHBBBB", kind, p1, p2,
                                               local_remap[a], local_remap[b], local_remap[c],
                                               local_remap[d] if kind == 4 else 0))
            flush_batch(b_pi, l_mat, l_vis, l_visdef, l_fl, l_pad, b_verts, b_faces)

        materials += m_mats
        texes += m_texs
        limbs += m_limbs
        vertices += m_verts
        faces += m_faces
        h[7], h[8], h[9] = len(m_limbs), len(m_verts), len(m_faces)
        h[10:17] = firsts
        headers.append(struct.pack(pp.MODEL_FMT, *h))

        m_limbs, m_verts, m_faces = [], [], []
        for (l_mat, l_vis, l_visdef, l_pad), pi, mixed, vs, fs in lighten(joints[firsts[0]:], palettes[firsts[1]:], h[2], whole, LIGHT[name]):
            flush_batch(pi, l_mat, l_vis, l_visdef, int(mixed), l_pad, [v[:8] + normal8(v[8:14]) + bytes(3) + v[14:16] + bytes(4) for v in vs],
                        [struct.pack("<BBH4B", len(f), 0, 0, *f, *(0,) * (4 - len(f))) for f in fs])
        light.append((h, m_limbs, m_verts, m_faces))

    for h, m_limbs, m_verts, m_faces in light:
        h = h[:7] + [len(m_limbs), len(m_verts), len(m_faces)] + h[10:14] + [len(limbs), len(vertices), len(faces)]
        headers.append(struct.pack(pp.MODEL_FMT, *h))
        limbs += m_limbs
        vertices += m_verts
        faces += m_faces

    mdir = ROOT / "build/dreamcast/models"
    # Set 0: son.dca (only menu indices 0, 2, 55, 57)
    dan0 = pp.pack_dani(mdir / "narc__player_lz7__son.dca", {0, 2, 55, 57}, stride=2)
    dvs0 = (mdir / "narc__player_lz7__son.dcv").read_bytes()
    # Set 1: all of menu.dca
    dca1 = mdir / "narc__menu__menu.dca"
    na1 = struct.unpack_from("<H", dca1.read_bytes(), 12)[0]
    dan1 = pp.pack_dani(dca1, set(range(na1)), stride=2)
    dvs1 = (mdir / "narc__menu__menu.dcv").read_bytes()
    # Set 2: all of menu_ex.dca
    dca2 = mdir / "narc__menu_ex__menu_ex.dca"
    na2 = struct.unpack_from("<H", dca2.read_bytes(), 12)[0]
    dan2 = pp.pack_dani(dca2, set(range(na2)), stride=2)
    dvs2 = (mdir / "narc__menu_ex__menu_ex.dcv").read_bytes()

    items = [
        ("MDLH", b"".join(headers)),
        ("MJNT", b"".join(joints)),
        ("MPAL", b"".join(palettes)),
        ("MMAT", b"".join(materials)),
        ("MTEX", b"".join(texes)),
        ("MLIM", b"".join(limbs)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("DVS0", dvs0),
        ("DAN0", dan0),
        ("DVS1", dvs1),
        ("DAN1", dan1),
        ("DVS2", dvs2),
        ("DAN2", dan2),
        ("MTPG", b"".join(bytes(p) for p in atlas.pages)),
        ("MTPL", b"".join(cluts)),
    ]
    pak_bytes = pp.write_pak(items, vtx=vtx12n)
    res_bytes = sum((len(d) + 2047) & ~2047 for tag, d in items if tag not in ("MTPG", "MTPL")) + 2048
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak_bytes)
    print(f"MN3D.PAK: {len(pak_bytes):,} B total (resident ~{res_bytes:,} B; "
          f"DAN0={len(dan0):,} DAN1={len(dan1):,} ({na1}) DAN2={len(dan2):,} ({na2}); "
          f"pages={len(atlas.pages)}, cluts={len(cluts)})")


def build_sys_srbs() -> None:
    from rushconv import srb  # noqa: E402
    srb.OUT.mkdir(parents=True, exist_ok=True)
    # SYS.SRB fits inside the Zone+spare SPU region (0x39000..0x78FFF = 256 KiB; 282 KiB below PSG)!
    jobs = [
        (srb.SRC / "sys.srb", srb.OUT / "SYS.SRB", 256 * 1024),
        (srb.SRC / "sys_a06.srb", srb.OUT / "SYS_A06.SRB", 146 * 1024),
        (srb.SRC / "sys_a07.srb", srb.OUT / "SYS_A07.SRB", 146 * 1024),
    ]
    # P15 story cutscenes: the banks cs_snd_bank loads (csbank.py's sys_aNN, one SSAR each) take the same
    # Zone+spare SPU region as SYS.SRB (the cutscene replaces the menus' bank)
    cs_src = ROOT / "build/dreamcast/cutscene/sound"
    for p in sorted(cs_src.glob("sys_a*.srb")):
        jobs.append((p, srb.OUT / (p.stem.upper() + ".SRB"), 256 * 1024))
    for src, dst, cap in jobs:
        if not src.exists():
            print(f"  skip {dst.name}: missing {src}")
            continue
        if dst.exists() and dst.stat().st_size <= cap:
            print(f"  {dst.name}: cached ({dst.stat().st_size:,} B <= {cap:,} B)")
            continue
        img = srb.convert(src, cap)
        dst.write_bytes(img)
        print(f"  {dst.name}: {len(img):,} B (cap {cap:,} B)")


def main() -> None:
    no_srb = "--no-srb" in sys.argv
    build_mndata(ROOT / "build/ps1/packs/MNDATA.PAK")
    build_mn3d(ROOT / "build/ps1/packs/MN3D.PAK")
    if not no_srb:
        build_sys_srbs()


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""The navigator of the boss fights (REG-054): NAVI_T.PAK (Tails, Sonic's story) and NAVI_C.PAK (Cream, Blaze's).

    pack_navi.py OUT.PAK --chara t|c

The DS and the Dreamcast stream the face frames; here the music has the drive, so they wait in the video memory pages the
boss leaves free. 4 bpp, one CLUT a frame. Two variants: all the frames (4 pages), and as many as go into the final boss's
2 pages (the frames closest to their neighbour go first, the neighbour stands in for them).

File, little endian, sections on 2 KiB sectors:
  0      "NVBF", then per variant (big, small): u16 table sector, u16 language page sector (6 x 32 KiB: jpn eng fra deu ita
         spa), u16 common pages' sector, u16 pages (the language page is the first)
  table  u8 records, u8 cluts, 2 x 0, records x {page, u, v, w-1, h-1, x offset, y offset, clut}, cluts x 32 bytes.
         Records 0..6: the balloon, the messages 0xf..0x13, the box behind the face; from 7 on: face frame - 7
"""
import argparse
import struct
import sys
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_zone_spr as zs  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
RES = ROOT / "build/dreamcast/ui/res"
LANGS = ("jpn", "eng", "fra", "deu", "ita", "spa")
SEQS = (9, 10, 11, 12, 13)      # the sequences of the fights; 0 and 1 are the zone map's
PAGE_W, PAGE_H = 254, 255
FIRST = 7


def sequences(c):
    nv = (ROOT / "build/dreamcast/ui/navidata.bin").read_bytes()
    n = struct.unpack_from("<H", nv, 6)[0]
    for i in range(n):
        if nv[8 + 20 * i:20 + 20 * i].rstrip(b"\0") == b"seq_" + c.encode():
            at = struct.unpack_from("<I", nv, 20 + 20 * i)[0]
            break
    out = []
    for s in SEQS:
        cnt = struct.unpack_from("<H", nv, at + 84 * s)[0]
        fr = []
        for k in range(min(cnt, 40)):
            f = nv[at + 84 * s + 5 + 2 * k]
            if f not in fr:
                fr.append(f)
        out.append(fr)
    return out


def frames(c):
    b = (RES / f"navifaces_{c}.bin").read_bytes()
    n, w, h = struct.unpack_from("<3H", b, 4)
    out = []
    for i in range(n):
        p = 12 + i * (512 + w * h)
        out.append((struct.unpack_from("<256H", b, p), b[p + 512:p + 512 + w * h]))
    return out, w, h


def quantise(pal, px):
    """15 colours by k-means over the frame's colours, a colour's weight the square root of its pixels: small bright parts
    (eyes, mouth) keep their colour."""
    cnt = {}
    for p in px:
        if p:
            cnt[pal[p] & 0x7fff] = cnt.get(pal[p] & 0x7fff, 0) + 1
    pts = [((c & 31), c >> 5 & 31, c >> 10 & 31, n ** 0.5) for c, n in sorted(cnt.items())]
    dist = lambda a, b: (a[0] - b[0]) ** 2 * 3 + (a[1] - b[1]) ** 2 * 4 + (a[2] - b[2]) ** 2 * 2
    cen = [max(pts, key=lambda p: p[3])[:3]]
    while len(cen) < 15 and len(cen) < len(pts):
        cen.append(max(pts, key=lambda p: min(dist(p, c) for c in cen) * p[3])[:3])
    for _ in range(12):
        acc = [[0, 0, 0, 0] for _ in cen]
        for p in pts:
            a = acc[min(range(len(cen)), key=lambda i: dist(p, cen[i]))]
            for k in range(3):
                a[k] += p[k] * p[3]
            a[3] += p[3]
        cen = [tuple(a[k] / a[3] for k in range(3)) if a[3] else c for a, c in zip(acc, cen)]
    cl = [tuple(int(x + 0.5) for x in c) for c in cen]
    lut = {c: 1 + min(range(len(cl)), key=lambda i: dist((c & 31, c >> 5 & 31, c >> 10 & 31), cl[i])) for c in cnt}
    clut = [0] + [0x8000 | r | g << 5 | b << 10 for r, g, b in cl]
    return bytes(lut[pal[p] & 0x7fff] if p else 0 for p in px), clut + [0] * (16 - len(clut))


def crop(idx, w, h):
    xs = [k % w for k, v in enumerate(idx) if v]
    ys = [k // w for k, v in enumerate(idx) if v]
    x0, y0, x1, y1 = min(xs) & ~1, min(ys), max(xs) + 1, max(ys) + 1
    return x0, y0, x1 - x0, y1 - y0, b"".join(idx[y * w + x0:y * w + x1] for y in range(y0, y1))


def place(sizes, pages):
    """Best-short-side maximal rectangles, the first seven (the language images) on page 0. None: they do not fit."""
    free = [[(0, 0, PAGE_W, PAGE_H)] for _ in range(pages)]
    out = [None] * len(sizes)
    order = sorted(range(len(sizes)), key=lambda i: (i >= FIRST, -sizes[i][0] * sizes[i][1]))
    for i in order:
        w, h = (sizes[i][0] + 1) & ~1, sizes[i][1]
        best = None
        for p in range(1 if i < FIRST else pages):
            for x, y, fw, fh in free[p]:
                if w <= fw and h <= fh:
                    s = (min(fw - w, fh - h), max(fw - w, fh - h), p, y, x)
                    best = min(best, s) if best else s
        if best is None:
            return None
        _a, _b, p, y, x = best
        out[i] = (p, x, y)
        new = []
        for fx, fy, fw, fh in free[p]:
            if x >= fx + fw or x + w <= fx or y >= fy + fh or y + h <= fy:
                new.append((fx, fy, fw, fh))
                continue
            for r in ((fx, fy, x - fx, fh), (x + w, fy, fx + fw - x - w, fh), (fx, fy, fw, y - fy),
                      (fx, y + h, fw, fy + fh - y - h)):
                if r[2] > 0 and r[3] > 0:
                    new.append(r)
        free[p] = [a for k, a in enumerate(new) if not any(
            k != j and b[0] <= a[0] and b[1] <= a[1] and b[0] + b[2] >= a[0] + a[2] and b[1] + b[3] >= a[1] + a[3]
            and (a != b or j < k) for j, b in enumerate(new))]
    return out


def variant(c, pages):
    seqs = sequences(c)
    raw, w, h = frames(c)
    small = {l: zs.load_bac_images(RES / f"navi_{c}_{l}")[1][1:8] for l in LANGS}
    cluts = [small["eng"][0]["clut"], small["eng"][6]["clut"]]
    assert all(im["clut"] == cluts[i == 6] for l in LANGS for i, im in enumerate(small[l])), "two palettes: balloon, box"
    ui_sizes = [(im["w"], im["h"]) for im in small["eng"]]
    q = {f: quantise(*raw[f]) for s in seqs for f in s}
    cut = {f: crop(q[f][0], w, h) for f in q}
    rgb = {f: [((raw[f][0][p] & 31), raw[f][0][p] >> 5 & 31, raw[f][0][p] >> 10 & 31) if p else (0, 0, 0) for p in raw[f][1]]
           for f in q}
    diff = lambda a, b: sum(abs(x - y) for s, t in zip(rgb[a], rgb[b]) for x, y in zip(s, t))
    instead = {f: f for f in q}
    left = {i: list(s) for i, s in enumerate(seqs)}
    near = {(a, b): diff(a, b) for s in seqs for a in s for b in s if a != b}
    while True:
        keep = sorted({instead[f] for f in q})
        at = place(ui_sizes + [cut[f][2:4] for f in keep], pages)
        if at:
            break
        # the longest sequence first, so that every one keeps moving
        s = max(left, key=lambda i: (len(left[i]), -i))
        a = min((min(near[a, b] for b in left[s] if b != a), a) for a in left[s])[1]
        for k in left:
            if a in left[k]:
                left[k].remove(a)
        for f in q:
            if instead[f] == a:
                mine = next(k for k in left if f in seqs[k])
                instead[f] = min(left[mine], key=lambda b: near[f, b] if f != b else 0)
    recs = [(*at[i], ui_sizes[i][0] - 1, ui_sizes[i][1] - 1, 0, 0, i == 6) for i in range(FIRST)]
    slot = {f: i for i, f in enumerate(keep)}
    for f in range(len(raw)):
        if f not in q:
            recs.append((0, 0, 0, 0, 0, 0, 0, 0))    # a zone map frame: 1 x 1, never asked for
            continue
        k = instead[f]
        x, y, cw, ch, _px = cut[k]
        recs.append((*at[FIRST + slot[k]], cw - 1, ch - 1, x, y, 2 + slot[k]))
    table = struct.pack("<BBH", len(recs), 2 + len(keep), 0) + b"".join(struct.pack("<8B", *r) for r in recs)
    table += b"".join(struct.pack("<16H", *c) for c in cluts) + b"".join(struct.pack("<16H", *q[f][1]) for f in keep)
    assert len(table) <= 2048, len(table)

    def page(n, lang=None):
        buf = bytearray(32768)
        todo = [(at[FIRST + i], *cut[f][2:5]) for i, f in enumerate(keep)]
        if lang:
            todo += [(at[i], im["w"], im["h"], bytes(im["indices"])) for i, im in enumerate(small[lang])]
        for (p, u, v), iw, ih, px in todo:
            if p != n:
                continue
            for y in range(ih):
                for x in range(iw):
                    k = px[y * iw + x]
                    if k:
                        o = (v + y) * 128 + ((u + x) >> 1)
                        buf[o] |= k << (4 * ((u + x) & 1))
        return bytes(buf)

    print(f"  {c}: {len(keep)} of {len(q)} faces in {pages} pages")
    return table.ljust(2048, b"\0"), b"".join(page(0, l) for l in LANGS), b"".join(page(p) for p in range(1, pages))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--chara", choices="tc", required=True)
    a = ap.parse_args()
    head, body, sector = b"NVBF", b"", 1
    for pages in (4, 2):
        t, lang, common = variant(a.chara, pages)
        head += struct.pack("<4H", sector, sector + 1, sector + 1 + 96, pages)
        body += t + lang + common
        sector += 1 + 96 + 16 * (pages - 1)
    Path(a.out).write_bytes(head.ljust(2048, b"\0") + body)


if __name__ == "__main__":
    main()

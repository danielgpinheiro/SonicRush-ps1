#!/usr/bin/env python3
"""P11: Pack a zone's 3D stage gimmick models (StageObj_LoadModelSimple) from MODELS.PAK into a tiny RPAK.

Usage:
    pack_zone_gmk.py MODELS.PAK OUT.PAK --zone 1..7

Sections emitted:
    MDLH, MJNT, MPAL, MMAT, MTEX, MLIM, MVTX, MFAC  (resident geometry, 0..34 KiB)
    MTPG, MTPL                                      (TAIL: 1 VRAM page + CLUTs, streamed & reclaimed)
"""
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_player import vtx12  # noqa: E402

MODEL_FMT = "<I16sBx7H7I"
TEX_FMT = "<BBHHHHH"
PAGE = 256
PAGE_BYTES = 32768
CLUT = 32

ZONE_GMK_MODELS: dict[int, list[str]] = {
    1: ["gmk_rope_c01", "gmk_rope_c02"],
    2: ["gmk_wheel"],
    3: ["gmk_hand", "gmk_table"],
    4: ["gmk_slide"],
    5: ["gmk_crane"],
    6: ["gmk_glider"],
    7: [],
}


def read_pak(path: Path) -> dict[str, bytes]:
    b = path.read_bytes()
    if b[:4] != b"RPAK":
        raise SystemExit(f"not RPAK: {path}")
    n = struct.unpack_from("<H", b, 6)[0]
    out = {}
    for i in range(n):
        e = b[32 + i * 16:48 + i * 16]
        tag = e[:4].decode()
        off, ln = struct.unpack_from("<II", e, 4)
        out[tag] = b[off:off + ln]
    return out


def write_pak(items: list[tuple[str, bytes]]) -> bytes:
    items = [(t, vtx12(d) if t == "MVTX" else d) for t, d in items]
    hdr = 32 + len(items) * 16
    off = (hdr + 2047) & ~2047
    ents = []
    for tag, data in items:
        ents.append((tag, off, len(data)))
        off += (len(data) + 2047) & ~2047
    out = bytearray(off)
    struct.pack_into("<4sHHII", out, 0, b"RPAK", 1, len(items), off, 0)
    data_map = dict(items)
    for i, (tag, o, ln) in enumerate(ents):
        struct.pack_into("<4sII", out, 32 + i * 16, tag.encode(), o, ln)
        out[o:o + ln] = data_map[tag]
    return bytes(out)


def rect(page: bytes, x: int, y: int, w: int, h: int) -> bytes:
    out = bytearray(((w + 1) // 2) * h)
    src_stride = PAGE // 2
    dst_stride = (w + 1) // 2
    for row in range(h):
        s = (y + row) * src_stride + (x >> 1)
        out[row * dst_stride:(row + 1) * dst_stride] = page[s:s + dst_stride]
    return bytes(out)


class Atlas:
    def __init__(self):
        self.pages: list[bytearray] = []
        self.used_y: list[int] = []
        self.shelves: list[list[int]] = []
        self.items: dict[bytes, tuple[int, int, int]] = {}

    def add(self, data: bytes, w: int, h: int) -> tuple[int, int, int]:
        key = hashlib.sha1(struct.pack("<HH", w, h) + data).digest()
        if key in self.items:
            return self.items[key]
        placed = None
        for sh in self.shelves:
            if sh[3] + w <= PAGE and h <= sh[2]:
                placed = (sh[0], sh[3], sh[1])
                sh[3] += w
                break
        if placed is None:
            for pi in range(len(self.pages)):
                y = self.used_y[pi]
                if y + h <= PAGE:
                    placed = (pi, 0, y)
                    self.used_y[pi] = y + h
                    self.shelves.append([pi, y, h, w])
                    break
        if placed is None:
            pi = len(self.pages)
            self.pages.append(bytearray(PAGE_BYTES))
            self.used_y.append(h)
            self.shelves.append([pi, 0, h, w])
            placed = (pi, 0, 0)
        p, x, y = placed
        stride = (w + 1) // 2
        for row in range(h):
            self.pages[p][(y + row) * (PAGE // 2) + (x >> 1):
                          (y + row) * (PAGE // 2) + (x >> 1) + stride] = data[row * stride:(row + 1) * stride]
        self.items[key] = placed
        return placed


def main():
    args = sys.argv[1:]
    if len(args) < 4 or args[2] != "--zone":
        raise SystemExit(__doc__)
    mp = Path(args[0])
    out_path = Path(args[1])
    zone1 = int(args[3])
    models = ZONE_GMK_MODELS.get(zone1)
    if models is None:
        raise SystemExit(f"bad --zone {zone1}")

    M = read_pak(mp)
    mh = M["MDLH"]
    n = len(mh) // 64
    by_name = {mh[k * 64 + 4:k * 64 + 20].split(b"\0")[0].decode("latin-1"): k for k in range(n)}

    atlas = Atlas()
    cluts: list[bytes] = []
    cmap: dict[bytes, int] = {}
    headers, joints, palettes, materials, texes, limbs, vertices, faces = ([] for _ in range(8))

    for name in models:
        k = by_name[name]
        h = list(struct.unpack_from(MODEL_FMT, mh, k * 64))
        nj, npal, nmat, ntex, nlimb, nvtx, nface = h[3:10]
        jf, pf, mf, tf, lf, vf, ff = h[10:17]
        new_tex = bytearray()
        for t in range(ntex):
            page, flags, pal, tx, ty, tw, th = struct.unpack_from(TEX_FMT, M["MTEX"], (tf + t) * 12)
            srcpage = M["MTPG"][page * PAGE_BYTES:(page + 1) * PAGE_BYTES]
            p, x, y = atlas.add(rect(srcpage, tx, ty, tw, th), tw, th)
            palbytes = M["MTPL"][pal * CLUT:(pal + 1) * CLUT]
            cols = list(struct.unpack("<16H", palbytes))
            cols = [(c | 0x8000) if c != 0 else 0 for c in cols]
            palbytes = struct.pack("<16H", *cols)
            if palbytes not in cmap:
                cmap[palbytes] = len(cluts)
                cluts.append(palbytes)
            new_tex += struct.pack(TEX_FMT, p, flags, cmap[palbytes], x, y, tw, th)
        firsts = [len(joints), len(palettes), len(materials), len(texes), len(limbs), len(vertices), len(faces)]
        joints += [M["MJNT"][(jf + j) * 64:(jf + j + 1) * 64] for j in range(nj)]
        palettes += [M["MPAL"][(pf + j) * 8:(pf + j + 1) * 8] for j in range(npal)]
        materials += [M["MMAT"][(mf + j) * 28:(mf + j + 1) * 28] for j in range(nmat)]
        texes += [bytes(new_tex[j * 12:(j + 1) * 12]) for j in range(ntex)]
        limbs += [M["MLIM"][(lf + j) * 16:(lf + j + 1) * 16] for j in range(nlimb)]
        vertices += [M["MVTX"][(vf + j) * 20:(vf + j + 1) * 20] for j in range(nvtx)]
        faces += [M["MFAC"][(ff + j) * 8:(ff + j + 1) * 8] for j in range(nface)]
        h[10:17] = firsts
        headers.append(struct.pack(MODEL_FMT, *h))

    if len(atlas.pages) > 1:
        raise SystemExit(f"pack_zone_gmk(z{zone1}): overflowed {len(atlas.pages)} > 1 VRAM page!")

    sections = [
        ("MDLH", b"".join(headers)),
        ("MJNT", b"".join(joints)),
        ("MPAL", b"".join(palettes)),
        ("MMAT", b"".join(materials)),
        ("MTEX", b"".join(texes)),
        ("MLIM", b"".join(limbs)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("MTPG", b"".join(bytes(p) for p in atlas.pages)),
        ("MTPL", b"".join(cluts)),
    ]
    pak = write_pak(sections)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak)
    res_sz = sum(len(d) for t, d in sections if t not in ("MTPG", "MTPL"))
    print(f"pack_zone_gmk(z{zone1}): models={models}, {len(atlas.pages)} page, {len(cluts)} CLUTs, "
          f"resident={res_sz:,} B, total={len(pak):,} B")


if __name__ == "__main__":
    main()

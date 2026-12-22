#!/usr/bin/env python3
"""P06 model pack (MODELS.PAK + optional DCA) -> one multi-model RPAK with a shared texture atlas.

    p06_pack.py MODELS.PAK OUT.pak [--model NAME ...] [--anim DCA:NAME:MODEL]

Geometry is copied from P04's converted tables (no runtime decode); the texture rectangles are
repacked into shared 4bpp pages so a boss scene (several models) fits the 1 MiB VRAM.  Rotations
for the named animation are decoded from the DCA quaternion at build time into Q12 row matrices.
"""
import hashlib, struct, sys
from pathlib import Path
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_player import vtx12  # noqa: E402

MODEL_FMT = "<I16sBx7H7I"
PAL_FMT = "<BBHI"
MAT_FMT = "<HHI4iI"
TEX_FMT = "<BBHHHHH"
LIMB_FMT = "<HHHHHBBBBH"
FACE_FMT = "<BBH4B"
PAGE = 256
PAGE_BYTES = 32768
CLUT = 32


def read_pak(path):
    b = Path(path).read_bytes()
    if b[:4] != b"RPAK": raise SystemExit("not RPAK: %s" % path)
    n = struct.unpack_from("<H", b, 6)[0]
    out = {}
    for i in range(n):
        e = b[32 + i * 16:48 + i * 16]
        tag = e[:4].decode(); off, ln = struct.unpack_from("<II", e, 4)
        out[tag] = b[off:off + ln]
    return out


def write_pak(items):
    items = [(t, vtx12(d) if t == "MVTX" else d) for t, d in items]
    hdr = 32 + len(items) * 16
    off = (hdr + 2047) & ~2047
    ents = []
    for tag, data in items:
        ents.append((tag, off, len(data)))
        off += (len(data) + 2047) & ~2047
    out = bytearray(off)
    struct.pack_into("<4sHHII", out, 0, b"RPAK", 1, len(items), off, 0)
    for i, (tag, o, ln) in enumerate(ents):
        struct.pack_into("<4sII", out, 32 + i * 16, tag.encode(), o, ln)
        out[o:o + ln] = dict(items)[tag]
    return bytes(out)


def rect(page, x, y, w, h):
    out = bytearray(((w + 1) // 2) * h)
    src_stride = PAGE // 2
    dst_stride = (w + 1) // 2
    for row in range(h):
        s = (y + row) * src_stride + (x >> 1)
        out[row * dst_stride:(row + 1) * dst_stride] = page[s:s + dst_stride]
    return bytes(out)


class Atlas:
    def __init__(self):
        self.pages = []
        self.used_y = []
        self.shelves = []    # [page, y, h, x]
        self.items = {}

    def add(self, data, w, h):
        key = hashlib.sha1(struct.pack("<HH", w, h) + data).digest()
        if key in self.items: return self.items[key]
        placed = None
        for sh in self.shelves:
            if sh[3] + w <= PAGE and h <= sh[2]:
                placed = (sh[0], sh[3], sh[1]); sh[3] += w; break
        if placed is None:
            for pi in range(len(self.pages)):
                y = self.used_y[pi]
                if y + h <= PAGE:
                    placed = (pi, 0, y); self.used_y[pi] = y + h
                    self.shelves.append([pi, y, h, w]); break
        if placed is None:
            pi = len(self.pages); self.pages.append(bytearray(PAGE_BYTES)); self.used_y.append(h)
            self.shelves.append([pi, 0, h, w]); placed = (pi, 0, 0)
        p, x, y = placed
        stride = (w + 1) // 2
        for row in range(h):
            self.pages[p][(y + row) * (PAGE // 2) + (x >> 1):
                          (y + row) * (PAGE // 2) + (x >> 1) + stride] = data[row * stride:(row + 1) * stride]
        self.items[key] = placed
        return placed

def _wrap_coord(v, dim, repeat, flip):
    if dim <= 1:
        return 0
    if not repeat:
        return 0 if v < 0 else (dim - 1 if v >= dim else v)
    if (dim & (dim - 1)) == 0:
        if flip:
            period = dim << 1
            m = v & (period - 1)
            return (period - 1 - m) if m >= dim else m
        return v & (dim - 1)
    m = v % dim
    return m + dim if m < 0 else m


def main():
    args = sys.argv[1:]
    if len(args) < 2: raise SystemExit(__doc__)
    mp, out_path = args[0], args[1]
    models = []
    anim = None
    i = 2
    while i < len(args):
        if args[i] == "--model": models.append(args[i + 1]); i += 2
        elif args[i] == "--anim": anim = args[i + 1]; i += 2
        else: raise SystemExit("bad option " + args[i])
    M = read_pak(mp)
    mh = M["MDLH"]; n = len(mh) // 64
    by_name = {}
    for k in range(n):
        e = mh[k * 64:(k + 1) * 64]
        by_name[e[4:20].split(b"\0")[0].decode("latin-1")] = k
    if not models: models = ["son"]
    for name in models:
        if name not in by_name: raise SystemExit("model %s missing" % name)

    atlas = Atlas(); cluts = []; cmap = {}
    headers = []; joints = []; palettes = []; materials = []; texes = []; limbs = []; vertices = []; faces = []
    model_index = {}
    for name in models:
        k = by_name[name]
        h = list(struct.unpack_from(MODEL_FMT, mh, k * 64))
        nj, npal, nmat, ntex, nlimb, nvtx, nface = h[3:10]
        jf, pf, mf, tf, lf, vf, ff = h[10:17]
        # new texture records, atlas page + shared palette
        new_tex = bytearray()
        for t in range(ntex):
            page, flags, pal, tx, ty, tw, th = struct.unpack_from(TEX_FMT, M["MTEX"], (tf + t) * 12)
            srcpage = M["MTPG"][page * PAGE_BYTES:(page + 1) * PAGE_BYTES]
            p, x, y = atlas.add(rect(srcpage, tx, ty, tw, th), tw, th)
            palbytes = M["MTPL"][pal * CLUT:(pal + 1) * CLUT]
            if palbytes not in cmap:
                cmap[palbytes] = len(cluts); cluts.append(palbytes)
            new_tex += struct.pack(TEX_FMT, p, flags, cmap[palbytes], x, y, tw, th)
        firsts = [len(joints), len(palettes), len(materials), len(texes), len(limbs), len(vertices), len(faces)]
        joints += [M["MJNT"][(jf + j) * 64:(jf + j + 1) * 64] for j in range(nj)]
        palettes += [M["MPAL"][(pf + p) * 8:(pf + p + 1) * 8] for p in range(npal)]
        m_mats = [M["MMAT"][(mf + m) * 28:(mf + m + 1) * 28] for m in range(nmat)]
        m_texs = [bytes(new_tex[t * 12:(t + 1) * 12]) for t in range(ntex)]
        m_limbs = [M["MLIM"][(lf + l) * 16:(lf + l + 1) * 16] for l in range(nlimb)]
        m_verts = [bytearray(M["MVTX"][(vf + v) * 20:(vf + v + 1) * 20]) for v in range(nvtx)]
        # Pre-bake final wrapped/clamped atlas (u, v) byte pair into MVTX+14 (unused pad) at build time.
        for lb in m_limbs:
            _pi, l_fv, l_nv, _ff, _nf, l_mat = struct.unpack_from("<HHHHHB", lb, 0)
            if l_mat >= nmat:
                continue
            ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
            if ti >= ntex:
                continue
            _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(TEX_FMT, m_texs[ti], 0)
            rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
            flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)
            for vi in range(l_fv, min(l_fv + l_nv, nvtx)):
                u_q11, v_q11 = struct.unpack_from("<hh", m_verts[vi], 16)
                u0 = (_wrap_coord((u_q11 * tw) >> 11, tw, rep_s, flp_s) + tx) & 0xFF
                v0 = (_wrap_coord((v_q11 * th) >> 11, th, rep_t, flp_t) + ty) & 0xFF
                struct.pack_into("<H", m_verts[vi], 14, (v0 << 8) | u0)
        materials += m_mats
        texes += m_texs
        limbs += m_limbs
        vertices += [bytes(v) for v in m_verts]
        faces += [M["MFAC"][(ff + f) * 8:(ff + f + 1) * 8] for f in range(nface)]
        h[10:17] = firsts
        headers.append(struct.pack(MODEL_FMT, *h))
        model_index[name] = len(headers) - 1
        print(name, "poly", nface, "verts", nvtx, "pages", len(atlas.pages), "cluts", len(cluts))

    items = [("MDLH", b"".join(headers)), ("MJNT", b"".join(joints)), ("MPAL", b"".join(palettes)),
             ("MMAT", b"".join(materials)), ("MTEX", b"".join(texes)), ("MLIM", b"".join(limbs)),
             ("MVTX", b"".join(vertices)), ("MFAC", b"".join(faces)),
             ("MTPG", b"".join(atlas.pages)), ("MTPL", b"".join(cluts))]

    if anim:
        dca_path, name, model = anim.split(":")
        sys.path.insert(0, str(Path("/Users/danielpinheiro/Files/Projetos_Infaliveis/Dreamcast/Sonic-Rush-Decomp") / "tools" / "dreamcast" / "models"))
        import dcm
        anims = dcm.AnimSet(Path(dca_path).read_bytes()); ai = anims.find(name); a = anims.anims[ai]
        nf, nodes = a["frames"], a["joints"]
        chans = bytearray(nodes * 16); pool = bytearray()
        for j in range(nodes):
            tm, rm, sm, fl, to, ro, so = struct.unpack_from("<BBBBIII", anims.data, a["ofs_ch"] + j * 16)
            out = []
            for mode, kind in ((tm, "t"), (sm, "s")):
                if mode in (0, 1): out.append(0); continue
                out.append(len(pool)); count = nf if mode == 3 else 1
                for f in range(count):
                    sample = anims._sample(a, j, f)
                    v = sample[kind]
                    vals = ((0, 0, 0) if kind == "t" else (1, 1, 1)) if v is None else tuple(v)
                    pool += struct.pack("<3i", *[int(round(float(x) * 4096.0)) for x in vals])
            if rm in (0, 1): out.append(0)
            else:
                out.append(len(pool)); count = nf if rm == 3 else 1
                for f in range(count):
                    r = anims._sample(a, j, f)["r"]
                    if isinstance(r, str) or r is None: r = np.eye(3)
                    elif np.shape(r) == (4,): r = dcm.quat_rowmat(np.asarray(r, float) / np.linalg.norm(r))
                    mat = [int(round(float(v) * 4096.0)) for v in np.asarray(r).reshape(9)]
                    pool += struct.pack("<9h", *mat)
            struct.pack_into("<BBBBIII", chans, j * 16, tm, rm, sm, fl, out[0], out[2], out[1])
        body = struct.pack("<HHHHI", nf, nodes, model_index[model], 0, len(pool)) + bytes(chans) + bytes(pool)
        items.append(("ANIM", body))
        print("anim", name, nf, "frames", nodes, "nodes", len(body), "bytes")

    img = write_pak(items)
    Path(out_path).write_bytes(img)
    print("P06.PAK", out_path, len(img), "bytes", len(atlas.pages), "pages", len(cluts), "cluts")


if __name__ == "__main__":
    main()

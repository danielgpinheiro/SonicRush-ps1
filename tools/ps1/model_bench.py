#!/usr/bin/env python3
"""P06 model bench pack: one PS1 model + baked walk palette matrices.

Inputs are the P04 model/animation packs and the Dreamcast converter's source `.dcm`/`.dca` (used only to bake
the joint animation samples; the runtime does no animation evaluation).  Output M06.PAK:

    MDLH one 64 B header (ranges rebased to the one model)
    MJNT/MPAL/MMAT/MTEX/MLIM/MVTX/MFAC   the son model
    MTPG the texture pages it uses (page ids remapped)
    MTPL the CLUTs it uses (palette ids remapped)
    MPOS u16 frames, u16 joints; frames x joints x 12 i32 Q12 row-major R + TR
"""
import struct, sys
from pathlib import Path
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_player import vtx12  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]

MODEL_FMT = "<I16sBx7H7I"
JOINT_FMT = "<hBB15i"
PAL_FMT = "<BBHI"
MAT_FMT = "<HHI4iI"
TEX_FMT = "<BBHHHHH"
LIMB_FMT = "<HHHHHBBBBH"
VTX_FMT = "<4h4h2h"
FACE_FMT = "<BBH4B"
PAGE = 32768
CLUT = 32


def _q12(v):
    return max(-0x80000000, min(0x7FFFFFFF, int(round(v * 4096.0))))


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


def main():
    mp, ap, dcm_path, dca_path, out_path = sys.argv[1:6]
    M = read_pak(mp); A = read_pak(ap)
    mh = M["MDLH"]; n = len(mh) // 64
    index = None
    for i in range(n):
        e = mh[i * 64:(i + 1) * 64]
        if e[4:20].split(b"\0")[0] == b"son": index = i; break
    if index is None: raise SystemExit("son model missing")
    h = struct.unpack_from(MODEL_FMT, mh, index * 64)
    shift, counts, firsts = h[2], h[3:10], h[10:17]
    nj, npal, nmat, ntex, nlimb, nvtx, nface = counts
    jf, pf, mf, tf, lf, vf, ff = firsts
    print("son model shift", shift, "counts", counts)

    # source DC model: bake the walk palette matrices
    sys.path.insert(0, str(Path("/Users/danielpinheiro/Files/Projetos_Infaliveis/Dreamcast/Sonic-Rush-Decomp") / "tools" / "dreamcast" / "models"))
    import dcm
    src = dcm.Model(Path(dcm_path).read_bytes())
    anims = dcm.AnimSet(Path(dca_path).read_bytes())
    ai = anims.find("com_walk1")
    a = anims.anims[ai]
    print("anim", a["name"], "frames", a["frames"], "nodes", a["joints"])
    frames = [round(i * (a["frames"] - 1) / 15.0) for i in range(16)]
    pal = [struct.unpack_from(PAL_FMT, M["MPAL"], (pf + i) * 8) for i in range(npal)]
    assert all(p[0] == 0 for p in pal), "only kind-0 palettes are baked"
    # A palette stores a real joint id (0..nj-1), not its palette index.  Bake one matrix per
    # joint so the runtime can index MPOS by the palette's joint directly.
    pos = bytearray(struct.pack("<HH", len(frames), nj))
    for f in frames:
        loc = anims.joint_locals(ai, f, src)
        world = dcm.world_matrices(src, loc)
        for joint in range(nj):
            m = world[joint]
            rot = np.array(m[:3, :3], dtype=float).T
            tr = np.array(m[3, :3], dtype=float)
            vals = [int(round(v * 4096.0)) for v in rot.reshape(9)] + [int(round(v * 4096.0)) for v in tr]
            pos += struct.pack("<12i", *vals)
    print("MPOS", len(pos), "bytes; frames", frames, "joints", nj)

    # P06 WP1: the same animation as converted integer channels.  Rotations are decoded to a
    # Q12 row-vector 3x3 at build time (the DS quaternion is asset decoding, not a runtime job),
    # translations and scales are Q12.  The console evaluates the hierarchy and samples it.
    nf = a["frames"]
    chans = bytearray(nj * 16)
    pool = bytearray()
    for j in range(nj):
        tm, rm, sm, fl, to, ro, so = struct.unpack_from("<BBBBIII", anims.data, a["ofs_ch"] + j * 16)
        out = []
        for mode, kind in ((tm, "t"), (sm, "s")):
            if mode in (0, 1):
                out.append(0); continue
            out.append(len(pool))
            count = nf if mode == 3 else 1
            for f in range(count):
                sample = anims._sample(a, j, f)
                if kind == "t":
                    v = sample["t"]
                    vals = (0, 0, 0) if v is None else tuple(v)
                else:
                    v = sample["s"]
                    vals = (1, 1, 1) if v is None else tuple(v)
                pool += struct.pack("<3i", *[_q12(float(x)) for x in vals])
        if rm in (0, 1):
            out.append(0)
        else:
            out.append(len(pool))
            count = nf if rm == 3 else 1
            for f in range(count):
                sample = anims._sample(a, j, f)
                r = sample["r"]
                if isinstance(r, str):
                    r = np.eye(3)
                elif r is None:
                    r = np.eye(3)
                elif np.shape(r) == (4,):
                    r = dcm.quat_rowmat(np.asarray(r, dtype=float) / np.linalg.norm(r))
                mat = [int(round(float(v) * 4096.0)) for v in np.asarray(r).reshape(9)]
                pool += struct.pack("<9h", *mat)
        struct.pack_into("<BBBBIII", chans, j * 16, tm, rm, sm, fl, out[0], out[2], out[1])
    anim = struct.pack("<HHHHIII", nf, nj, 0, 0, 0, 0, len(pool)) + bytes(chans) + bytes(pool)
    print("ANIM", len(anim), "bytes;", nf, "frames", nj, "joints")

    # texture page/palette remap
    tex_recs = [struct.unpack_from(TEX_FMT, M["MTEX"], (tf + i) * 12) for i in range(ntex)]
    pages = sorted({r[0] for r in tex_recs})
    pals = sorted({r[2] for r in tex_recs})
    pmap = {p: i for i, p in enumerate(pages)}
    cmap = {p: i for i, p in enumerate(pals)}
    new_tex = bytearray()
    for page, flags, pal_idx, tx, ty, tw, th in tex_recs:
        new_tex += struct.pack(TEX_FMT, pmap[page], flags, cmap[pal_idx], tx, ty, tw, th)
    print("textures", len(tex_recs), "pages", pages, "cluts", pals)

    items = []
    # one MDLH record; ranges rebased to zero
    hdr = struct.pack(MODEL_FMT, h[0], h[1], shift, nj, npal, nmat, ntex, nlimb, nvtx, nface,
                      0, 0, 0, 0, 0, 0, 0)
    items += [("MDLH", hdr),
              ("MJNT", M["MJNT"][jf * 64:(jf + nj) * 64]),
              ("MPAL", M["MPAL"][pf * 8:(pf + npal) * 8]),
              ("MMAT", M["MMAT"][mf * 28:(mf + nmat) * 28]),
              ("MTEX", bytes(new_tex)),
              ("MLIM", M["MLIM"][lf * 16:(lf + nlimb) * 16]),
              ("MVTX", M["MVTX"][vf * 20:(vf + nvtx) * 20]),
              ("MFAC", M["MFAC"][ff * 8:(ff + nface) * 8]),
              ("MTPG", b"".join(M["MTPG"][p * PAGE:(p + 1) * PAGE] for p in pages)),
              ("MTPL", b"".join(M["MTPL"][p * CLUT:(p + 1) * CLUT] for p in pals)),
              ("MPOS", bytes(pos)),
              ("ANIM", anim)]
    Path(out_path).write_bytes(write_pak(items))
    print("M06.PAK", out_path, len(write_pak(items)), "bytes")


if __name__ == "__main__":
    main()

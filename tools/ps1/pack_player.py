#!/usr/bin/env python3
"""P04/P06: Pack a complete 1:1 PS1 player RPAK (body + spin-ball + animtab + .dcv + all character .dca anims).

Usage:
    pack_player.py MODELS.PAK OUT.PAK --chara son|blz|vs [--stride 2]
    (vs: Battle Play, both characters: 0 son_easy, 1 son_ball, 2 eff_barrier, 3 eff_magnet, 4 blz_easy, 5 blz_spin, one DANI in
    the compact form, DANI flags bit 0: 8-byte channels, equal channel data stored once an animation)

Sections emitted:
    MDLH, MJNT, MPAL, MMAT, MTEX, MLIM, MVTX, MFAC, MTPG, MTPL  (2 models: 0=body, 1=ball)
    ATAB  416-byte Player_SetAnimation table (tab_jnt[138], tab_res[138], tab_vis[138])
    DVIS  raw Dreamcast/DS visibility set (son.dcv, 3,596 bytes)
    DANI  compact Q11/Q14/Q12 character joint animation set (all character anims from son.dca)
"""
import hashlib
import math
import struct
import sys
from pathlib import Path

MODEL_FMT = "<I16sBx7H7I"
PAL_FMT = "<BBHI"
MAT_FMT = "<HHI4iI"
TEX_FMT = "<BBHHHHH"
LIMB_FMT = "<HHHHHBBBBH"
FACE_FMT = "<BBH4B"
# Battle Play: the long idle / walk loops take fewer key frames (the players run through most of a race)
VS_STRIDE = {57: 6, 58: 6, 59: 6, 60: 6, 61: 6, 70: 6, 71: 6}
PAGE = 256
PAGE_BYTES = 32768
CLUT = 32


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


def vtx12(data: bytes) -> bytes:
    """MVTX as the console reads it (P17): x, y, z, palette index, page u, v, 2 bytes 0 = 12 B of the converter's 20
    (the normal and the normalised uv only serve the packers)."""
    return b"".join(data[i:i + 8] + data[i + 14:i + 16] + b"\0\0" for i in range(0, len(data), 20))


def write_pak(items: list[tuple[str, bytes]], vtx=vtx12) -> bytes:
    items = [(t, vtx(d) if t == "MVTX" else d) for t, d in items]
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


def _wrap_coord(v: int, dim: int, repeat: bool, flip: bool) -> int:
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


def _clamp16(v: int) -> int:
    return -32768 if v < -32768 else (32767 if v > 32767 else v)


def _mat_to_quat_q14(m_q14: tuple[int, ...]) -> tuple[int, int, int, int] | None:
    """Convert a Q14 row-vector rotation matrix to a Q14 unit quaternion (w,x,y,z) if nearly orthonormal (det>0.80)."""
    r = [v / 16384.0 for v in m_q14]
    det = (r[0] * (r[4] * r[8] - r[5] * r[7])
           - r[1] * (r[3] * r[8] - r[5] * r[6])
           + r[2] * (r[3] * r[7] - r[4] * r[6]))
    if det < 0.80:
        return None
    for a in range(3):
        for b in range(3):
            d = r[a * 3] * r[b * 3] + r[a * 3 + 1] * r[b * 3 + 1] + r[a * 3 + 2] * r[b * 3 + 2]
            if abs(d - (1.0 if a == b else 0.0)) > 0.25:
                return None
    # Gram-Schmidt orthonormalize rows to remove minor DS NNS pivot-interp drift before extracting quaternion
    l0 = math.sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2])
    if l0 < 1e-6:
        return None
    r0 = (r[0] / l0, r[1] / l0, r[2] / l0)
    d01 = r[3] * r0[0] + r[4] * r0[1] + r[5] * r0[2]
    t1 = (r[3] - d01 * r0[0], r[4] - d01 * r0[1], r[5] - d01 * r0[2])
    l1 = math.sqrt(t1[0] * t1[0] + t1[1] * t1[1] + t1[2] * t1[2])
    if l1 < 1e-6:
        return None
    r1 = (t1[0] / l1, t1[1] / l1, t1[2] / l1)
    r2 = (r0[1] * r1[2] - r0[2] * r1[1],
          r0[2] * r1[0] - r0[0] * r1[2],
          r0[0] * r1[1] - r0[1] * r1[0])
    # Column-vector matrix M = R^T (matches nsbmd2dc.py mat_to_quat + pm1.cpp quatToRowsQ12)
    m00, m01, m02 = r0[0], r1[0], r2[0]
    m10, m11, m12 = r0[1], r1[1], r2[1]
    m20, m21, m22 = r0[2], r1[2], r2[2]
    tr = m00 + m11 + m22
    if tr > 0.0:
        s = math.sqrt(tr + 1.0) * 2.0
        w, x, y, z = 0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2.0
        w, x, y, z = (m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2.0
        w, x, y, z = (m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2.0
        w, x, y, z = (m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s
    nrm = math.sqrt(w * w + x * x + y * y + z * z)
    if nrm < 1e-6:
        return None
    inv = 16384.0 / nrm
    return (_clamp16(int(round(w * inv))), _clamp16(int(round(x * inv))),
            _clamp16(int(round(y * inv))), _clamp16(int(round(z * inv))))


def share(pool: bytearray, seen: dict[bytes, int], off: int) -> int:
    """The channel data just appended at `off`: keep it, or drop it for an equal earlier block."""
    key = bytes(pool[off:])
    if key in seen:
        del pool[off:]
        return seen[key]
    seen[key] = off
    return off


def pack_dani(dca_path: Path, keep_indices: set[int], stride: int, long_stride: int = 0, compact: bool = False,
              per_anim: dict[int, int] | None = None) -> bytes:
    """Pack selected animations from son.dca into compact Q11/Q14/Q12 DANI blob."""
    dca = dca_path.read_bytes()
    magic, ver, kind, fsz, na, maxj, ofs_a = struct.unpack_from("<4sHHIHHI", dca, 0)
    if magic != b"DCA1" or kind != 1:
        raise SystemExit(f"bad DCA: {dca_path}")

    # Header: u16 numAnims, u16 flags, u32 animOff[numAnims]
    hdr_size = 4 + na * 4
    offsets = [0] * na
    body = bytearray()

    for idx in range(na):
        if idx not in keep_indices:
            continue
        _name, nf, nj, och, oda, _pad = struct.unpack_from("<16sHHIII", dca, ofs_a + idx * 32)
        eff_st = max(stride, long_stride) if (long_stride > 0 and nf >= 100) else stride
        if per_anim and idx in per_anim:
            eff_st = per_anim[idx]
        st = eff_st if nf > 2 else 1
        # Sample indices: 0, st, 2*st, ... plus (nf-1) if not already last so end frame is exact
        sidx = list(range(0, nf, st))
        if not sidx:
            sidx = [0]
        if sidx[-1] != nf - 1:
            sidx.append(nf - 1)
        ns = len(sidx)

        # Align animation entry to 4 bytes
        while len(body) & 3:
            body.append(0)
        offsets[idx] = hdr_size + len(body)

        chan_hdr = bytearray()
        pool = bytearray()
        seen: dict[bytes, int] = {}
        for j in range(nj):
            tm, rm, sm, fl, to, ro, so = struct.unpack_from("<BBBBIII", dca, och + j * 16)
            new_to = new_ro = new_so = 0
            out_rm = rm
            t_shift = 1  # default Q11 (left-shift 1 to reach Q12); ch[3] low nibble = t_shift - 1
            s_shift = 0  # default Q12 (left-shift 0 to reach Q12); ch[3] high nibble = s_shift

            if tm in (2, 3):
                while len(pool) & 1:
                    pool.append(0)
                new_to = len(pool)
                frames = [0] if tm == 2 else sidx
                t_vals = [struct.unpack_from("<3f", dca, oda + to + f * 12) for f in frames]
                max_t = max((max(abs(tx), abs(ty), abs(tz)) for tx, ty, tz in t_vals), default=0.0)
                while t_shift < 12 and max_t * (4096 >> t_shift) > 32700.0:
                    t_shift += 1
                t_mul = float(4096 >> t_shift)
                for tx, ty, tz in t_vals:
                    pool += struct.pack("<3h",
                                        _clamp16(int(round(tx * t_mul))),
                                        _clamp16(int(round(ty * t_mul))),
                                        _clamp16(int(round(tz * t_mul))))

            if compact and tm in (2, 3):
                new_to = share(pool, seen, new_to)
            if rm in (2, 3):
                while len(pool) & 1:
                    pool.append(0)
                new_ro = len(pool)
                frames = [0] if rm == 2 else sidx
                if fl & 1:
                    # DCA_CF_ROT_MATRIX: source is int16[9] in Q14 (1.14).
                    # Convert orthonormal rotation channels to compact 8-byte Q14 quaternions;
                    # keep non-orthonormal channels as 18-byte Q12 matrices (out_rm = 4/5).
                    raw_mats = [struct.unpack_from("<9h", dca, oda + ro + f * 18) for f in frames]
                    quats = [_mat_to_quat_q14(m) for m in raw_mats]
                    if all(q is not None for q in quats):
                        prev = None
                        for q in quats:
                            if prev is not None and (prev[0] * q[0] + prev[1] * q[1] + prev[2] * q[2] + prev[3] * q[3]) < 0:
                                q = (-q[0], -q[1], -q[2], -q[3])
                            prev = q
                            pool += struct.pack("<4h", *q)
                    else:
                        out_rm = 4 if rm == 2 else 5
                        for m in raw_mats:
                            pool += struct.pack("<9h", *[_clamp16(int(round(v / 4.0))) for v in m])
                else:
                    for f in frames:
                        q = struct.unpack_from("<4h", dca, oda + ro + f * 8)
                        pool += struct.pack("<4h", *q)

            if compact and rm in (2, 3):
                new_ro = share(pool, seen, new_ro)
            if sm in (2, 3):
                while len(pool) & 1:
                    pool.append(0)
                new_so = len(pool)
                frames = [0] if sm == 2 else sidx
                s_vals = [struct.unpack_from("<3f", dca, oda + so + f * 12) for f in frames]
                max_s = max((max(abs(sx), abs(sy), abs(sz)) for sx, sy, sz in s_vals), default=0.0)
                while s_shift < 12 and max_s * (4096 >> s_shift) > 32700.0:
                    s_shift += 1
                s_mul = float(4096 >> s_shift)
                for sx, sy, sz in s_vals:
                    pool += struct.pack("<3h",
                                        _clamp16(int(round(sx * s_mul))),
                                        _clamp16(int(round(sy * s_mul))),
                                        _clamp16(int(round(sz * s_mul))))

            if compact and sm in (2, 3):
                new_so = share(pool, seen, new_so)
            shift_byte = ((s_shift & 0xF) << 4) | ((t_shift - 1) & 0xF)
            if compact:
                if max(new_to, new_ro, new_so) > 0x1FFFE:
                    raise SystemExit(f"animation {idx}: channel data past 128 KiB")
                chan_hdr += struct.pack("<BBHHH", tm | (sm << 2) | (out_rm << 4), shift_byte,
                                        new_to >> 1, new_ro >> 1, new_so >> 1)
            else:
                chan_hdr += struct.pack("<BBBBIII", tm, out_rm, sm, shift_byte, new_to, new_ro, new_so)

        body += struct.pack("<HHHH", nf, nj, st, ns)
        body += chan_hdr
        body += pool

    out = bytearray(hdr_size)
    struct.pack_into("<HH", out, 0, na, 1 if compact else 0)
    for i, off in enumerate(offsets):
        struct.pack_into("<I", out, 4 + i * 4, off)
    out += body
    return bytes(out)


def main():
    args = sys.argv[1:]
    if len(args) < 4:
        raise SystemExit(__doc__)
    mp = Path(args[0])
    out_path = Path(args[1])
    chara = "son"
    stride = 2
    all_anims = False
    i = 2
    while i < len(args):
        if args[i] == "--chara":
            chara = args[i + 1]; i += 2
        elif args[i] == "--stride":
            stride = int(args[i + 1]); i += 2
        elif args[i] == "--all-anims":
            all_anims = True; i += 1
        else:
            raise SystemExit(f"unknown option: {args[i]}")

    root = Path(__file__).resolve().parents[2]
    animtab = (root / "build/dreamcast/player/animtab.bin").read_bytes()
    dcv = (root / "build/dreamcast/models/narc__player_lz7__son.dcv").read_bytes()
    dca_path = root / "build/dreamcast/models/narc__player_lz7__son.dca"

    # animtab.bin layout: 4 tables of DCP_ANIMTAB_N = 0x68 (104) bytes each = 416 bytes:
    #   tab_jnt[104], tab_res[104], tab_vis[104], tab_unk[104] (see dreamcast/game/player/dcp_model.h)
    N = 0x68
    tab_jnt = list(animtab[0:N])
    if chara == "son":
        models = ["son", "son_ball", "eff_barrier", "eff_magnet"]
        keep = set(range(81)) if all_anims else (set(tab_jnt[:0x4B]) | {0x26, 0x27})
    elif chara == "blz":
        models = ["blz", "blz_spin", "eff_barrier", "eff_magnet"]
        keep = set(range(81)) if all_anims else (set(tab_jnt[:0x30] + tab_jnt[0x4B:0x66]) | {0x48, 0x49})
    elif chara == "vs":
        models = ["son_easy", "son_ball", "eff_barrier", "eff_magnet", "blz_easy", "blz_spin"]
        # no goal poses in a race (Player_Action_ReachGoal keeps the running / standing ones): animations 0x43 / 0x44
        goal = {tab_jnt[0x43], tab_jnt[0x44], tab_jnt[0x43 + 0x1b], tab_jnt[0x44 + 0x1b]}
        keep = set(tab_jnt[:0x66]) - goal
    else:
        raise SystemExit(f"bad --chara {chara}")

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
        is_effect = name.startswith("eff_")
        new_tex = bytearray()
        for t in range(ntex):
            page, flags, pal, tx, ty, tw, th = struct.unpack_from(TEX_FMT, M["MTEX"], (tf + t) * 12)
            srcpage = M["MTPG"][page * PAGE_BYTES:(page + 1) * PAGE_BYTES]
            p, x, y = atlas.add(rect(srcpage, tx, ty, tw, th), tw, th)
            palbytes = M["MTPL"][pal * CLUT:(pal + 1) * CLUT]
            if is_effect:
                # Set PS1 STP (bit 15) on all non-transparent texels so semi-transparent polygons blend cleanly.
                cols = list(struct.unpack("<16H", palbytes))
                cols = [(c | 0x8000) if c != 0 else 0 for c in cols]
                palbytes = struct.pack("<16H", *cols)
            if palbytes not in cmap:
                cmap[palbytes] = len(cluts)
                cluts.append(palbytes)
            new_tex += struct.pack(TEX_FMT, p, flags, cmap[palbytes], x, y, tw, th)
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

        # Losslessly coalesce limbs with identical (mat, vis, visdef, flags, pi_key) into <=64-vertex
        # batches, deduplicating identical 20-byte vertices and sorting mixed-bone vertices by palette
        # index so the PS1 GTE can RTPT-batch consecutive same-bone vertices with minimal matrix loads.
        groups: dict[tuple, list[tuple[int, list[bytes], list[bytes]]]] = {}
        group_order: list[tuple] = []
        for lb in raw_limbs:
            l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(LIMB_FMT, lb, 0)
            if l_nv == 0 or l_nf == 0:
                continue
            if is_effect and l_mat < nmat:
                _ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
                if mflags & 0x80:  # MF_WIREFRAME (alpha=0 invisible shell in eff_barrier)
                    continue
            if l_mat < nmat:
                ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
                if ti < ntex:
                    _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(TEX_FMT, m_texs[ti], 0)
                    rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
                    flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)
                    for vi in range(l_fv, min(l_fv + l_nv, nvtx)):
                        u_q11, v_q11 = struct.unpack_from("<hh", raw_verts[vi], 16)
                        u0 = (_wrap_coord((u_q11 * tw) >> 11, tw, rep_s, flp_s) + tx) & 0xFF
                        v0 = (_wrap_coord((v_q11 * th) >> 11, th, rep_t, flp_t) + ty) & 0xFF
                        struct.pack_into("<H", raw_verts[vi], 14, (v0 << 8) | u0)
            vs = [bytes(raw_verts[vi][:8]) + bytes(6) + bytes(raw_verts[vi][14:16]) + bytes(4)
                  for vi in range(l_fv, min(l_fv + l_nv, nvtx))]
            fs = [raw_faces[fi] for fi in range(l_ff, min(l_ff + l_nf, nface))]
            mixed = (l_fl & 1) != 0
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
            new_fv = len(m_verts)
            new_ff = len(m_faces)
            m_verts.extend(b_verts)
            m_faces.extend(b_faces)
            m_limbs.append(struct.pack(LIMB_FMT, b_pi, new_fv, len(b_verts), new_ff, len(b_faces),
                                       b_mat, b_vis, b_visdef, b_fl, b_pad))

        for key in group_order:
            l_mat, l_vis, l_visdef, l_fl, pi_key, l_pad = key
            b_pi = 0 if pi_key < 0 else pi_key
            b_verts: list[bytes] = []
            b_vmap: dict[bytes, int] = {}
            b_faces: list[bytes] = []
            for item_pi, vs, fs in groups[key]:
                # Deduplicate within this chunk first to check combined vertex count
                new_needed = sum(1 for v in set(vs) if v not in b_vmap)
                if b_verts and len(b_verts) + new_needed > 64:
                    flush_batch(b_pi, l_mat, l_vis, l_visdef, l_fl, l_pad, b_verts, b_faces)
                    b_verts, b_vmap, b_faces = [], {}, []
                if len(vs) > 64:
                    # Preserve oversized source limbs as-is (runtime clamps at 64)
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
        headers.append(struct.pack(MODEL_FMT, *h))

    dani = pack_dani(dca_path, keep, stride, long_stride=6 if all_anims else 0, compact=chara == "vs",
                     per_anim=VS_STRIDE if chara == "vs" else None)
    # Put MTPG/MTPL at tail so runtime can upload to VRAM and reclaim tail RAM if desired!
    items = [
        ("MDLH", b"".join(headers)),
        ("MJNT", b"".join(joints)),
        ("MPAL", b"".join(palettes)),
        ("MMAT", b"".join(materials)),
        ("MTEX", b"".join(texes)),
        ("MLIM", b"".join(limbs)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("ATAB", animtab),
        ("DVIS", dcv),
        ("DANI", dani),
        ("MTPG", b"".join(bytes(p) for p in atlas.pages)),
        ("MTPL", b"".join(cluts)),
    ]
    pak_bytes = write_pak(items)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak_bytes)
    print(f"pack_player({chara}): {len(pak_bytes):,} B total (DANI {len(dani):,} B for {len(keep)} anims, "
          f"pages {len(atlas.pages)}, cluts {len(cluts)})")


if __name__ == "__main__":
    main()

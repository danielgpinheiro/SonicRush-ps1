#!/usr/bin/env python3
"""P12: Pack per-boss 3D models, animations, visibility tracks, and data tables into B<N>.PAK.

Usage:
    pack_boss.py --boss z13|z23|z33|z43|z53|z63|z73|zf3|bex --out OUT.PAK [--stride 2]
    pack_boss.py --all OUT_DIR [--stride 2]

Sections emitted (all resident geometry/anim/data FIRST; VRAM MTPG/MTPL at TAIL for CD streaming):
    MDLH  64 B per model (standard pm1 Header)
    MDNM  64 B per model: exact filename passed to boss_res_load_model() (e.g. "mod__bs1_base__bs1_base.dcm")
    MJNT  64 B per joint
    MPAL   8 B per palette entry
    MMAT  28 B per material
    MTEX  12 B per texture (page, flags, pal, x, y, w, h)
    MLIM  16 B per limb (losslessly coalesced <=64 verts, vpi-sorted mixed limbs)
    MVTX  20 B per vertex (pre-baked 8-bit atlas u,v at +14)
    MFAC   8 B per face (PS1 POLY_FT4 Z-order / POLY_FT3)
    ANMT  72 B per .dca animation file: char name[64], u32 off, u32 size (in ANMB)
    ANMB  concatenated compact DANI blobs (Q11 T, Q14 quat R, Q12 S)
    VIST  72 B per .dcv visibility file: char name[64], u32 off, u32 size (in VISB)
    VISB  raw DCA1 kind-2 visibility blobs
    BDAT  bossdata.bin (or bossex.bin for bex)
    B7BC  boss7bac.bin (z73 only)
    ZEXD  zex.bin (bex only)
    VSSN  vs_son.bin (bex only)
    VSBZ  vs_blz.bin (bex only)
    MTPG  [TAIL] 32 KiB per 4bpp 256x256 texture page (streamed to VRAM, reclaimed)
    MTPL  [TAIL] 32 B per 16-color BGR555 CLUT (streamed to VRAM, reclaimed)
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ps1"))

from rushconv import model as rcm  # noqa: E402
from pack_player import pack_dani, _wrap_coord, write_pak  # noqa: E402

BOSS_OUT_NAMES = {
    "z13": "B1.PAK",
    "z23": "B2.PAK",
    "z33": "B3.PAK",
    "z43": "B4.PAK",
    "z53": "B5.PAK",
    "z63": "B6.PAK",
    "z73": "B7.PAK",
    "zf3": "BF.PAK",
    "bex": "BEX.PAK",
}

MAX_BOSS_PAGES = 16
MAX_BOSS_CLUTS = 140


def parse_assets(boss_key: str) -> tuple[list[str], list[str], list[str]]:
    dcms: list[str] = []
    dcas: list[str] = []
    dcvs: list[str] = []
    seen: set[str] = set()
    if boss_key == "bex":
        apath = ROOT / "build/dreamcast/boss/extra/assets.txt"
        lines = [ln.strip() for ln in apath.read_text().splitlines() if ln.strip()]
    else:
        apath = ROOT / "build/dreamcast/boss/assets.txt"
        lines = []
        for ln in apath.read_text().splitlines():
            parts = ln.strip().split(None, 1)
            if len(parts) == 2 and parts[0] == boss_key:
                lines.append(parts[1])
    for rel in lines:
        if not rel.startswith("models/"):
            continue
        fname = rel.split("/", 1)[1]
        if fname in seen:
            continue
        seen.add(fname)
        if fname.endswith(".dcm"):
            dcms.append(fname)
        elif fname.endswith(".dca"):
            dcas.append(fname)
        elif fname.endswith(".dcv"):
            dcvs.append(fname)
    return dcms, dcas, dcvs


def _pack_textures_boss(textures: list[dict]) -> tuple[list[bytearray], list[dict], list[bytes]]:
    """Pack textures using rushconv's 4bpp quantiser + shelf packer with x+w<=254 / y+h<=255 guard."""
    return rcm._pack_textures(textures)


def _coalesce_limbs(raw_limbs, raw_verts, raw_faces, m_mats, m_texs, nmat, ntex):
    groups: dict[tuple, list[tuple[int, list[bytes], list[bytes]]]] = {}
    group_order: list[tuple] = []
    nvtx = len(raw_verts)
    nface = len(raw_faces)

    for lb in raw_limbs:
        l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(rcm.LIMB_FMT, lb, 0)
        if l_nv == 0 or l_nf == 0:
            continue
        if l_mat < nmat:
            ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
            if ti < ntex:
                _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(rcm.TEX_FMT, m_texs[ti], 0)
                rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
                flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)
                for vi in range(l_fv, min(l_fv + l_nv, nvtx)):
                    u_q11, v_q11 = struct.unpack_from("<hh", raw_verts[vi], 16)
                    u0 = (_wrap_coord((u_q11 * tw) >> 11, tw, rep_s, flp_s) + tx) & 0xFF
                    v0 = (_wrap_coord((v_q11 * th) >> 11, th, rep_t, flp_t) + ty) & 0xFF
                    struct.pack_into("<H", raw_verts[vi], 14, (v0 << 8) | u0)
        vs = [bytes(raw_verts[vi]) for vi in range(l_fv, min(l_fv + l_nv, nvtx))]
        fs = [raw_faces[fi] for fi in range(l_ff, min(l_ff + l_nf, nface))]
        mixed = (l_fl & 1) != 0
        key = (l_mat, l_vis, l_visdef, l_fl, -1 if mixed else l_pi, l_pad)
        if key not in groups:
            groups[key] = []
            group_order.append(key)
        groups[key].append((l_pi, vs, fs))

    m_limbs: list[bytes] = []
    m_verts: list[bytes] = []
    m_faces: list[bytes] = []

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
        m_limbs.append(struct.pack(rcm.LIMB_FMT, b_pi, new_fv, len(b_verts), new_ff, len(b_faces),
                                   b_mat, b_vis, b_visdef, b_fl, b_pad))

    for key in group_order:
        l_mat, l_vis, l_visdef, l_fl, pi_key, l_pad = key
        b_pi = 0 if pi_key < 0 else pi_key
        b_verts: list[bytes] = []
        b_vmap: dict[bytes, int] = {}
        b_faces: list[bytes] = []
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

    return m_limbs, m_verts, m_faces


BOSS_STAGE_IDS = {
    "z13": 2, "z23": 5, "z33": 8, "z43": 11,
    "z53": 14, "z63": 17, "z73": 20, "zf3": 23,
}


def trim_bossdata(raw: bytes, stage_id: int) -> bytes:
    """Trim bossdata.bin to active stage effs and omit PS1-unused matfiles/effmats (~34 KiB saved)."""
    nchunks = struct.unpack_from("<H", raw, 6)[0]
    end = max(struct.unpack_from("<III", raw, 8 + i * 12)[1] + struct.unpack_from("<III", raw, 8 + i * 12)[2]
              for i in range(nchunks))
    end = (end + 3) & ~3
    out = bytearray(raw[:end])
    # joints
    nj = struct.unpack_from("<I", raw, end)[0]
    j_sz = 4 + nj * 36
    out += raw[end:end + j_sz]
    end += j_sz
    # effs: keep only entries matching this boss's stage_id
    ne = struct.unpack_from("<I", raw, end)[0]
    end += 4
    kept_effs = bytearray()
    kept_n = 0
    for i in range(ne):
        rec = raw[end + i * 220:end + (i + 1) * 220]
        if rec[0] == stage_id:
            kept_effs += rec
            kept_n += 1
    out += struct.pack("<I", kept_n) + kept_effs
    end += ne * 220
    # alens: keep intact
    na = struct.unpack_from("<I", raw, end)[0]
    al_start = end
    end += 4
    for _ in range(na):
        cnt = struct.unpack_from("<I", raw, end + 24)[0]
        end += 28 + ((cnt * 2 + 3) & ~3)
    out += raw[al_start:end]
    # 0 matfiles, 0 effmats
    out += struct.pack("<II", 0, 0)
    return bytes(out)


def boss7_used_son_anims(raw: bytes) -> set[int]:
    nchunks = struct.unpack_from("<H", raw, 6)[0]
    for i in range(nchunks):
        a, o, sz = struct.unpack_from("<III", raw, 8 + i * 12)
        if a <= 0x02368bdc < a + sz:
            off = o + (0x02368bdc - a)
            vals = struct.unpack_from("<104H", raw, off)
            return set(v for v in vals if v < 104) | {0, 1, 2, 3, 4}
    return set(range(104))


def build_boss_pak(boss_key: str, out_path: Path, stride: int = 2) -> None:
    dcms, dcas, dcvs = parse_assets(boss_key)
    models_dir = ROOT / "build/dreamcast/models"
    parsed = []
    dcm_names: list[str] = []
    for fname in dcms:
        p = models_dir / fname
        if not p.exists():
            raise SystemExit(f"missing boss model: {p}")
        parsed.append(rcm._parse_dcm(p))
        dcm_names.append(fname)

    pages_obj, texture_records, raw_cluts = _pack_textures_boss([t for m in parsed for t in m["textures"]])
    pages = pages_obj.pages if hasattr(pages_obj, "pages") else list(pages_obj)

    # Convert raw_cluts (flat bytes or list) to mutable 32-byte CLUTs so we can set STP=0x8000 on translucent CLUTs
    if isinstance(raw_cluts, (bytes, bytearray)):
        cluts = [bytearray(raw_cluts[i:i + 32]) for i in range(0, len(raw_cluts), 32)]
    else:
        cluts = [bytearray(c) for c in raw_cluts]

    headers: list[bytes] = []
    names_blob = bytearray()
    joints: list[bytes] = []
    palettes: list[bytes] = []
    materials: list[bytes] = []
    texes: list[bytes] = []
    limbs: list[bytes] = []
    vertices: list[bytes] = []
    faces: list[bytes] = []

    tex_cursor = 0
    for model, fname in zip(parsed, dcm_names):
        peak = max((max(abs(v[0]), abs(v[1]), abs(v[2])) for v in model["vertices"]), default=0.0)
        shift = 0
        while peak > 0 and peak * (1 << (shift + 1)) <= 32000 and shift < 14:
            shift += 1
        scale = float(1 << shift)

        first_joint = len(joints)
        first_pal = len(palettes)
        first_mat = len(materials)
        first_tex = len(texes)
        first_limb = len(limbs)
        first_vert = len(vertices)
        first_face = len(faces)

        m_joints = [struct.pack(rcm.JOINT_FMT, j[0], j[1], j[2],
                                *[rcm._q12(j[3 + i]) for i in range(3)],
                                *[rcm._q12(j[6 + i]) for i in range(9)],
                                *[rcm._q12(j[15 + i]) for i in range(3)]) for j in model["joints"]]
        m_pals = [struct.pack(rcm.PAL_FMT, kind, num, joint, first)
                  for (kind, num, joint, first) in model["palette"]]
        m_mats = []
        trans_tex_idxs: set[int] = set()
        for (texture, flags, alpha, light, poly, _pad, diffuse, ambient, specular,
             emission, uva, uvd, uve, uvf) in model["materials"]:
            m_mats.append(struct.pack(rcm.MAT_FMT, texture, flags, diffuse,
                                      rcm._q12(uva), rcm._q12(uvd), rcm._q12(uve), rcm._q12(uvf), 0))
            if (flags & 0x10) and texture < len(model["textures"]):
                trans_tex_idxs.add(texture)
        m_texs = []
        for ti, _tex in enumerate(model["textures"]):
            rec = texture_records[tex_cursor]
            tex_cursor += 1
            if ti in trans_tex_idxs:
                # Set STP bit 15 on non-zero colors for clean PS1 semi-transparency
                cols = list(struct.unpack("<16H", cluts[rec["pal"]]))
                cols = [(c | 0x8000) if c != 0 else 0 for c in cols]
                cluts[rec["pal"]] = bytearray(struct.pack("<16H", *cols))
            m_texs.append(struct.pack(rcm.TEX_FMT, rec["page"], rec["flags"] & 0x3, rec["pal"],
                                      rec["x"], rec["y"], rec["w"], rec["h"]))

        # Build limbs using exact rushconv single-swap quad-first logic
        by_strip = {}
        for draw in model["draws"]:
            vis_node, vis_default, material = draw[0], draw[1], draw[2]
            for s in range(draw[5], draw[5] + draw[6]):
                by_strip[s] = (material, vis_node, vis_default)

        raw_limbs: list[bytes] = []
        raw_verts: list[bytearray] = []
        raw_faces: list[bytes] = []
        active: dict | None = None

        def flush() -> None:
            nonlocal active
            if active and active["faces"]:
                raw_limbs.append(struct.pack(rcm.LIMB_FMT, active["palette"], active["first_vertex"],
                                             len(active["verts"]), active["first_face"],
                                             len(active["faces"]), active["material"],
                                             active["vis"], active["default"], active["flags"], 0))
            active = None

        def start(key, palette, material, vis, default) -> dict:
            return {"key": key, "palette": palette, "material": material, "vis": vis,
                    "default": default, "flags": 0, "first_vertex": len(raw_verts),
                    "verts": [], "first_face": len(raw_faces), "faces": [], "map": {}}

        for strip_index, (first, count, _prim) in enumerate(model["strips"]):
            material, vis_node, vis_default = by_strip.get(strip_index, (0, 0xFFFF, 1))
            poly = []
            if _prim == 0 and count >= 3:
                for i in range(0, count - 2, 3):
                    poly.append((first + i, first + i + 1, first + i + 2, 3))
            elif _prim == 1 and count >= 4:
                for i in range(0, count - 3, 4):
                    poly.append((first + i, first + i + 1, first + i + 2, first + i + 3, 4))
            elif _prim == 3 and count >= 4 and count % 2 == 0:
                for i in range(count // 2 - 1):
                    poly.append((first + 2 * i, first + 2 * i + 1, first + 2 * i + 2, first + 2 * i + 3, 4))
            else:
                for k in range(count - 2):
                    tri = (first + k, first + k + 1, first + k + 2) if k % 2 == 0 else \
                          (first + k + 1, first + k, first + k + 2)
                    poly.append((*tri, 3))
            for face in poly:
                tri, kind = face[:-1], face[-1]
                palette = model["vertices"][tri[0]][8]
                key = (palette, material, vis_node, vis_default)
                if active is None or active["key"] != key:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)
                new_count = sum(1 for v in set(tri) if v not in active["map"])
                if len(active["verts"]) + new_count > rcm.LIMB_VERTS:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)
                idx = []
                for vi in tri:
                    if vi not in active["map"]:
                        vx, vy, vz, u, v, nx, ny, nz, vp, _vflags, _colour = model["vertices"][vi]
                        if vp != active["palette"]:
                            active["flags"] |= 1
                        active["map"][vi] = len(active["verts"])
                        active["verts"].append(vi)
                        raw_verts.append(bytearray(struct.pack(
                            rcm.VTX_FMT,
                            max(-32768, min(32767, int(round(vx * scale)))),
                            max(-32768, min(32767, int(round(vy * scale)))),
                            max(-32768, min(32767, int(round(vz * scale)))),
                            vp,
                            nx >> 2, ny >> 2, nz >> 2, 0,
                            max(-32768, min(32767, int(round(u * rcm.UV_ONE)))),
                            max(-32768, min(32767, int(round(v * rcm.UV_ONE)))),
                        )))
                    idx.append(active["map"][vi])
                d = idx[3] if kind == 4 else 0
                raw_faces.append(struct.pack(rcm.FACE_FMT, kind, 0, 0, idx[0], idx[1], idx[2], d))
                active["faces"].append(1)
        flush()

        m_limbs, m_verts, m_faces = _coalesce_limbs(
            raw_limbs, raw_verts, raw_faces, m_mats, m_texs, len(m_mats), len(m_texs))

        # Pre-bake wrapped/clamped atlas (u, v) byte pair into MVTX+14 (used by limb_hot.S & boss_ps1.cpp)
        def _wrap_coord(c: int, size: int, repeat: bool, flip: bool) -> int:
            if size <= 1:
                return 0
            if not repeat:
                return 0 if c < 0 else (size - 1 if c >= size else c)
            if flip:
                p = 2 * size
                c %= p
                return (p - 1 - c) if c >= size else c
            return c % size

        m_verts_mut = [bytearray(v) for v in m_verts]
        for lb in m_limbs:
            _pi, l_fv, l_nv, _ff, _nf, l_mat = struct.unpack_from("<HHHHHB", lb, 0)
            if l_mat >= len(m_mats):
                continue
            ti, mflags = struct.unpack_from("<HH", m_mats[l_mat], 0)
            if ti >= len(m_texs):
                continue
            _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(rcm.TEX_FMT, m_texs[ti], 0)
            rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
            flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)
            for vi in range(l_fv, min(l_fv + l_nv, len(m_verts_mut))):
                u_q11, v_q11 = struct.unpack_from("<hh", m_verts_mut[vi], 16)
                u0 = (_wrap_coord((u_q11 * tw) >> 11, tw, rep_s, flp_s) + tx) & 0xFF
                v0 = (_wrap_coord((v_q11 * th) >> 11, th, rep_t, flp_t) + ty) & 0xFF
                struct.pack_into("<H", m_verts_mut[vi], 14, (v0 << 8) | u0)
        m_verts = [bytes(v) for v in m_verts_mut]

        joints += m_joints
        palettes += m_pals
        materials += m_mats
        texes += m_texs
        limbs += m_limbs
        vertices += m_verts
        faces += m_faces

        headers.append(struct.pack(
            rcm.MODEL_FMT, rcm._hash(fname), model["name"].encode("latin-1")[:16].ljust(16, b"\0"),
            shift, len(m_joints), len(m_pals), len(m_mats), len(m_texs),
            len(m_limbs), len(m_verts), len(m_faces),
            first_joint, first_pal, first_mat, first_tex, first_limb, first_vert, first_face))
        names_blob += fname.encode("latin-1")[:63].ljust(64, b"\0")

    # Pack all .dca animations via pack_dani
    anmt = bytearray()
    anmb = bytearray()
    bdat_raw = (ROOT / "build/dreamcast/boss/bossdata.bin").read_bytes() if boss_key != "bex" else b""
    b7_son_used = boss7_used_son_anims(bdat_raw) if boss_key == "z73" else set()
    eff_stride = 5 if boss_key in ("z73", "zf3", "bex") else stride
    for fname in dcas:
        p = models_dir / fname
        if not p.exists():
            raise SystemExit(f"missing boss anim: {p}")
        raw = p.read_bytes()
        magic, _ver, kind, _fsz, na, _maxj, _ofsa = struct.unpack_from("<4sHHIHHI", raw, 0)
        if magic != b"DCA1" or kind != 1:
            continue
        if boss_key == "z73" and (fname.endswith("son.dca") or fname.endswith("blz.dca")):
            keep = {idx for idx in b7_son_used if idx < na}
            dani = pack_dani(p, keep, stride=5)
        else:
            dani = pack_dani(p, set(range(na)), stride=eff_stride)
        while len(anmb) & 3:
            anmb.append(0)
        off = len(anmb)
        anmb += dani
        anmt += struct.pack("<64sII", fname.encode("latin-1")[:63].ljust(64, b"\0"), off, len(dani))

    # Pack all .dcv visibility animations
    vist = bytearray()
    visb = bytearray()
    for fname in dcvs:
        p = models_dir / fname
        if not p.exists():
            continue
        raw = p.read_bytes()
        while len(visb) & 3:
            visb.append(0)
        off = len(visb)
        visb += raw
        vist += struct.pack("<64sII", fname.encode("latin-1")[:63].ljust(64, b"\0"), off, len(raw))

    if len(pages) > MAX_BOSS_PAGES:
        raise SystemExit(f"pack_boss({boss_key}): {len(pages)} > {MAX_BOSS_PAGES} VRAM pages!")
    if len(cluts) > MAX_BOSS_CLUTS:
        raise SystemExit(f"pack_boss({boss_key}): {len(cluts)} > {MAX_BOSS_CLUTS} CLUTs!")

    sections: list[tuple[str, bytes]] = [
        ("MDLH", b"".join(headers)),
        ("MDNM", bytes(names_blob)),
        ("MJNT", b"".join(joints)),
        ("MPAL", b"".join(palettes)),
        ("MMAT", b"".join(materials)),
        ("MTEX", b"".join(texes)),
        ("MLIM", b"".join(limbs)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("ANMT", bytes(anmt)),
        ("ANMB", bytes(anmb)),
        ("VIST", bytes(vist)),
        ("VISB", bytes(visb)),
    ]

    if boss_key == "bex":
        exdir = ROOT / "build/dreamcast/boss/extra"
        sections.append(("BDAT", (exdir / "bossex.bin").read_bytes()))
    else:
        sections.append(("BDAT", trim_bossdata(bdat_raw, BOSS_STAGE_IDS[boss_key])))
        if boss_key == "z73":
            sections.append(("B7BC", (ROOT / "build/dreamcast/boss/boss7bac.bin").read_bytes()))

    # Streamed tail sections (uploaded to VRAM / loaded transiently, never held permanently in RAM)
    if boss_key == "bex":
        exdir = ROOT / "build/dreamcast/boss/extra"
        sections.append(("ZEXD", (exdir / "zex.bin").read_bytes()))
        sections.append(("VSSN", (exdir / "vs_son.bin").read_bytes()))
        sections.append(("VSBZ", (exdir / "vs_blz.bin").read_bytes()))
    sections.append(("MTPG", b"".join(bytes(p) for p in pages)))
    sections.append(("MTPL", b"".join(bytes(c) for c in cluts)))

    pak = write_pak(sections)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak)

    res_bytes = sum(len(d) for tag, d in sections if tag not in ("MTPG", "MTPL", "ZEXD", "VSSN", "VSBZ"))
    print(f"pack_boss({boss_key:3s} -> {out_path.name:7s}): {len(headers):2d} mdls, {len(dcas):2d} dca, {len(dcvs)} dcv | "
          f"res={res_bytes/1024:6.1f} KiB (ANMB={len(anmb)/1024:5.1f}K) | "
          f"VRAM={len(pages):2d}/{MAX_BOSS_PAGES} pages, {len(cluts):2d}/{MAX_BOSS_CLUTS} CLUTs | "
          f"total={len(pak)/1024:6.1f} KiB")


def main() -> None:
    args = sys.argv[1:]
    stride = 3
    if "--stride" in args:
        i = args.index("--stride")
        stride = int(args[i + 1])
        del args[i:i + 2]
    if len(args) >= 2 and args[0] == "--all":
        out_dir = Path(args[1])
        for bk, fn in BOSS_OUT_NAMES.items():
            build_boss_pak(bk, out_dir / fn, stride=stride)
    elif len(args) >= 4 and args[0] == "--boss" and args[2] == "--out":
        build_boss_pak(args[1], Path(args[3]), stride=stride)
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main()

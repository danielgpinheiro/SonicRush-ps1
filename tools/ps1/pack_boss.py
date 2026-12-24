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
    MVTX  12 B per vertex (x, y, z, palette index, page u, v; pack_player.vtx12)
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

import re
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

MAX_BOSS_PAGES = 12
MAX_BOSS_CLUTS = 138


def _lit_word(light: int, ambient: int) -> int:
    """MMAT's last word: light mask << 16 | ambient colour (DS 15-bit); 0 for a material without lights."""
    return 0 if not light & 7 else (light & 7) << 16 | (ambient >> 19 & 31) | (ambient >> 6 & 0x3E0) | (ambient << 7 & 0x7C00)


def _fnv1a(s: str) -> int:
    h = 2166136261
    for b in s.encode("latin-1"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


# Exact ROM palette swap map per boss: boss_key -> { nsbmd_pal_name: [(alt_nbfp_name, optional_norm_nbfp), ...] }
# For z13..zf3, any matching *_2p{d,w,e}.nbfp file index is also aliased automatically (0 extra CLUTs).
BOSS_PAL_SWAPS: dict[str, dict[str, list[tuple[str, str | None]]]] = {
    "z13": {
        "boss01_00_pl": [("bs1_ham_00_1pd.nbfp", None)],
        "boss01_01_pl": [("bs1_ham_01_1pd.nbfp", None), ("bs1_neck_00_1pd.nbfp", None)],
        "boss01_02_pl": [("bs1_neck_01_1pd.nbfp", None)],
        "boss01_03_pl": [("bs1_neck_02_1pd.nbfp", None)],
        "boss01_04_pl": [("bs1_neck_03_1pd.nbfp", None)],
        "boss01_05_pl": [("bs1_ham_02_1pd.nbfp", None)],
        "boss01_06_pl": [("bs1_ham_03_1pd.nbfp", None), ("bs1_ham_03_1pw.nbfp", None)],
    },
    "z53": {
        "boss01_00_pl": [("bs5_ham_00_1pd.nbfp", "bs5_ham_00_1p.nbfp")],
        "boss01_01_pl": [("bs5_ham_01_1pd.nbfp", "bs5_ham_01_1p.nbfp"), ("bs5_neck_00_1pd.nbfp", "bs5_neck_00_1p.nbfp")],
        "boss01_02_pl": [("bs5_neck_01_1pd.nbfp", "bs5_neck_01_1p.nbfp")],
        "boss01_03_pl": [("bs5_neck_02_1pd.nbfp", "bs5_neck_02_1p.nbfp")],
        "boss01_04_pl": [("bs5_neck_03_1pd.nbfp", "bs5_neck_03_1p.nbfp")],
        "boss01_05_pl": [("bs5_ham_02_1pd.nbfp", "bs5_ham_02_1p.nbfp")],
        "boss01_06_pl": [("bs5_ham_03_1pd.nbfp", "bs5_ham_03_1p.nbfp"), ("bs5_ham_03_1pw.nbfp", "bs5_ham_03_1p.nbfp")],
    },
    "z23": {
        "boss02_00_pl": [("bs2_bod_00_1pd.nbfp", None), ("bs2_hed_00_1pd.nbfp", None)],
        "boss02_01_pl": [("bs2_bod_01_1pd.nbfp", None), ("bs2_hed_01_1pd.nbfp", None)],
        "boss02_02_pl": [("bs2_bod_02_1pd.nbfp", None)],
        "boss02_03_pl": [("bs2_nec_00_1pd.nbfp", None)],
        "boss02_04_pl": [("bs2_hed_02_1pd.nbfp", None)],
        "boss02_06_pl": [("bs2_pro_00_1pd.nbfp", None)],
        "boss02_07_pl": [("bs2_hed_03_1pd.nbfp", None), ("bs2_hed_03_1pw.nbfp", None)],
    },
    "z33": {
        "boss03_00_pl": [("bs3_ball_01_1pd.nbfp", None), ("bs3_ball_01_1pw.nbfp", None)],
        "boss03_01_pl": [("bs3_01_1pd.nbfp", None)],
        "boss03_02_pl": [("bs3_02_1pd.nbfp", None)],
        "boss03_03_pl": [("bs3_03_1pd.nbfp", None)],
        "boss03_04_pl": [("bs3_04_1pd.nbfp", None)],
        "boss03_05_pl": [("bs3_05_1pd.nbfp", None)],
        "boss03_06_pl": [("bs3_06_1pd.nbfp", None)],
    },
    "z43": {
        "boss04_00_pl": [("bs4_ene_00_1pd.nbfp", None)],
        "boss04_01_pl": [("bs4_arm_00_1pd.nbfp", None), ("bs4_arm_00_1pe.nbfp", None), ("bs4_rod_00_1pd.nbfp", None)],
        "boss04_02_pl": [("bs4_arm_01_1pd.nbfp", None), ("bs4_arm_01_1pe.nbfp", None), ("bs4_bod_00_1pd.nbfp", None), ("bs4_rod_01_1pd.nbfp", None)],
        "boss04_03_pl": [("bs4_arm_02_1pd.nbfp", None), ("bs4_arm_02_1pe.nbfp", None)],
        "boss04_04_pl": [("bs4_bod_01_1pd.nbfp", None)],
        "boss04_05_pl": [("bs4_arm_03_1pd.nbfp", None), ("bs4_arm_03_1pe.nbfp", None), ("bs4_bod_02_1pd.nbfp", None)],
        "boss04_06_pl": [("bs4_ele_00_1pd.nbfp", None)],
        "boss04_07_pl": [("bs4_bod_03_1pd.nbfp", None)],
        "boss04_08_pl": [("bs4_bod_04_1pd.nbfp", None)],
        "boss04_09_pl": [("bs4_bod_05_1pd.nbfp", None), ("bs4_bod_05_1pw.nbfp", None)],
        "boss04_10_pl": [("bs4_ele_01_1pd.nbfp", None)],
    },
    "z63": {
        "boss06_00_pl": [("bs6_bod_00_1pd.nbfp", None)],
        "boss06_01_pl": [("bs6_bod_01_1pd.nbfp", None)],
        "boss06_02_pl": [("bs6_bod_02_1pd.nbfp", None)],
        "boss06_03_pl": [("bs6_bod_03_1pd.nbfp", None), ("bs6_pl1_00_1pd.nbfp", None)],
        "boss06_04_pl": [("bs6_bod_04_1pd.nbfp", None)],
        "boss06_05_pl": [("bs6_bod_05_1pd.nbfp", None)],
        "boss06_06_pl": [("bs6_pl2_00_1pd.nbfp", None)],
        "boss06_07_pl": [("bs6_bod_06_1pd.nbfp", None)],
        "boss06_08_pl": [("bs6_bod_07_1pd.nbfp", None), ("bs6_bod_07_1pw.nbfp", None)],
    },
    "zf3": {
        "f_00_1p_pl": [("bsf_body_01_1pd.nbfp", None)],
        "f_01_1p_pl": [("bsf_body_02_1pd.nbfp", None)],
        "f_02_1p_pl": [("bsf_body_03_1pd.nbfp", None)],
        "f_03_1p_pl": [("bsf_body_04_1pd.nbfp", None)],
        "f_04_1p_pl": [("bsf_body_05_1pd.nbfp", None), ("bsf_body_05_1pw.nbfp", None)],
        "f_05_1p_pl": [("bsf_body_06_1pd.nbfp", None), ("bsf_body_06_1pw.nbfp", None)],
        "f_06_1p_pl": [("bsf_body_07_1pd.nbfp", None), ("bsf_body_07_1pw.nbfp", None)],
        "f_07_1p_pl": [("bsf_body_08_1pd.nbfp", None), ("bsf_body_08_1pw.nbfp", None)],
        "f_08_1p_pl": [("bsf_body_09_1pd.nbfp", None)],
        "f_09_1p_pl": [("bsf_body_10_1pd.nbfp", None), ("bsf_body_10_1pw.nbfp", None)],
        "f_10_1p_pl": [("bsf_body_11_1pd.nbfp", None), ("bsf_body_11_1pw.nbfp", None)],
        "f_11_1p_pl": [("bsf_body_12_1pd.nbfp", None)],
        "f_12_1p_pl": [("bsf_body_13_1pd.nbfp", None), ("bsf_body_13_1pw.nbfp", None)],
    },
    "bex": {
        "ex_arm_0_pl": [("ex_arm_0d.nbfp", None)],
        "ex_body_0_pl": [("ex_body_0d.nbfp", None)],
        "ex_eye_0_pl": [("ex_eye_0d.nbfp", None)],
        "ex_head_0_pl": [("ex_head_0d.nbfp", None)],
        "ex_head_1_pl": [("ex_head_1d.nbfp", None), ("ex_head_1w.nbfp", None)],
        "ex_head_2_pl": [("ex_head_2d.nbfp", None), ("ex_head_2w.nbfp", None)],
    },
}


def _remap_clut_nbfp(base_clut: bytes, orig_pal_raw: bytes, alt_pal_raw: bytes) -> bytes:
    """Remap each of the 16 PS1 BGR555 entries in base_clut via nearest RGB5 match in orig_pal -> alt_pal."""
    base_cols = struct.unpack("<16H", base_clut)
    n_orig = len(orig_pal_raw) // 2
    n_alt = len(alt_pal_raw) // 2
    n_pal = min(n_orig, n_alt)
    if n_pal == 0:
        return base_clut
    orig_cols = struct.unpack(f"<{n_pal}H", orig_pal_raw[:n_pal * 2])
    alt_cols = struct.unpack(f"<{n_pal}H", alt_pal_raw[:n_pal * 2])
    out = []
    for c in base_cols:
        if c == 0:
            out.append(0)
            continue
        r = c & 31
        g = (c >> 5) & 31
        b = (c >> 10) & 31
        best_j = 0
        best_d = 10**9
        for j, oc in enumerate(orig_cols):
            dr = (oc & 31) - r
            dg = ((oc >> 5) & 31) - g
            db = ((oc >> 10) & 31) - b
            d = dr * dr + dg * dg + db * db
            if d < best_d:
                best_d = d
                best_j = j
                if d == 0:
                    break
        ac = alt_cols[best_j] & 0x7FFF
        if ac == 0:
            ac = 0x0421  # avoid turning opaque black into PS1 transparent 0x0000
        out.append(ac | (c & 0x8000))
    return struct.pack("<16H", *out)


def _build_mpls(boss_key: str, dcm_names: list[str], parsed: list[dict],
                model_mat_cluts: list[list[int]], cluts: list[bytearray]) -> bytes:
    """Build MPLS (12 B/entry: palHash, modelIdx, matIdx, 0, fileIdx, clutIdx) from ROM NSBMD + NARC .nbfp."""
    swap_spec = BOSS_PAL_SWAPS.get(boss_key)
    if not swap_spec:
        return b""
    narc_name = "extra_act_lz7.narc" if boss_key == "bex" else f"{boss_key}_act_lz7.narc"
    narc_path = ROOT / "extract/eur/files/narc" / narc_name
    if not narc_path.exists():
        return b""
    sys.path.insert(0, str(ROOT / "tools/dreamcast/sprites"))
    sys.path.insert(0, str(ROOT / "tools/dreamcast/models"))
    from nds_archive import open_narc, maybe_decompress  # noqa: E402
    import g3d  # noqa: E402

    arc = open_narc(str(narc_path))
    narc_idx = {name: i for i, (name, _d) in enumerate(arc.files)}
    narc_data = {name: maybe_decompress(d) for name, d in arc.files}

    clut_dedup: dict[bytes, int] = {bytes(c): i for i, c in enumerate(cluts)}

    def intern_clut(raw32: bytes) -> int:
        idx = clut_dedup.get(raw32)
        if idx is None:
            idx = len(cluts)
            cluts.append(bytearray(raw32))
            clut_dedup[raw32] = idx
        return idx

    bmd_cache: dict[str, dict] = {}
    mpls = bytearray()
    for mi, fname in enumerate(dcm_names):
        if not (fname.startswith("mod__") and fname.endswith(".dcm")):
            continue
        parts = fname[:-4].split("__")
        if len(parts) != 3:
            continue
        src_name, dst_name = parts[1], parts[2]
        bmd_path = ROOT / "extract/eur/files/mod" / f"{src_name}.nsbmd"
        if not bmd_path.exists():
            continue
        if src_name not in bmd_cache:
            bmd_cache[src_name] = g3d.parse_bmd(bmd_path.read_bytes())
        bmd = bmd_cache[src_name]
        bm = next((m for m in bmd["models"] if m["name"] == dst_name), bmd["models"][0])
        texblk = bmd["tex"]
        mat_cluts = model_mat_cluts[mi]
        for mat_idx, bmat in enumerate(bm["materials"]):
            if mat_idx >= len(mat_cluts) or mat_cluts[mat_idx] < 0:
                continue
            pal_name = bmat.get("palette")
            if not pal_name or pal_name not in swap_spec:
                continue
            p_info = texblk["palettes"].get(pal_name)
            if p_info is None:
                continue
            base_clut_idx = mat_cluts[mat_idx]
            base_clut = bytes(cluts[base_clut_idx])
            p_off = p_info["offset"]
            p_hash = _fnv1a(pal_name)
            # Blaze's fight: the DS loads the _2p files, the normal state's too (gGameState.unk0)
            spec = [(re.sub(r"_1p\w*\.", "_2p.", a), n) for a, n in swap_spec[pal_name] if "_1p" in a]
            spec = list(dict.fromkeys(spec)) + [(a.replace("_1p", "_2p"), n) for a, n in swap_spec[pal_name] if "_1p" in a]
            for alt_name, opt_norm in swap_spec[pal_name] + spec:
                if alt_name not in narc_idx:
                    continue
                alt_raw = narc_data[alt_name]
                if opt_norm and opt_norm in narc_data:
                    orig_raw = narc_data[opt_norm]
                else:
                    orig_raw = texblk["palette_data"][p_off:p_off + len(alt_raw)]
                remapped = _remap_clut_nbfp(base_clut, orig_raw, alt_raw)
                if alt_name in ("bs3_ball_01_1pw.nbfp", "bs3_ball_01_2pw.nbfp"):
                    # DS Boss3_LoadBallPalette also sets NNS_G3dGlbMaterialColorSpecEmi(0x2108) -> bright cyan-blue glow
                    cols = list(struct.unpack("<16H", remapped))
                    cols = [0 if c == 0 else ((c & 0x8000) | (min(31, ((c >> 10) & 31) + 12) << 10) |
                                              (min(31, ((c >> 5) & 31) + 8) << 5) | min(31, (c & 31) + 2)) for c in cols]
                    remapped = struct.pack("<16H", *cols)
                alt_cidx = intern_clut(remapped)
                mpls += struct.pack("<IHBBHH", p_hash, mi, mat_idx, 0, narc_idx[alt_name], alt_cidx)
    return bytes(mpls)


def _defeat_lines(boss_key: str, pages: list[bytearray], textures: list[dict], cluts: list[bytearray]) -> bytes:
    """DFLN (u16 page, v << 8, CLUT, 0): the radial lines of the defeat (BG2, Boss_DrawExcBackground 6 / 7). The second
    picture is the first one mirrored and the lower half of each the upper one turned by 180 degrees, so the pack holds
    256 x 96 texels, in the free rows at the end of a page."""
    for d in ("tools/dreamcast/sprites", "dreamcast/game/ui/tools", "dreamcast/game/menus/tools"):
        sys.path.insert(0, str(ROOT / d))
    from nds_archive import open_narc, maybe_decompress  # noqa: E402
    import menubg  # noqa: E402
    import uibg  # noqa: E402
    files = dict(open_narc(str(ROOT / f"extract/eur/files/narc/{boss_key}_act_lz7.narc")).files)
    pic = []
    for n in (1, 2):
        bbg = maybe_decompress(files[f"concentrated_line_0{n}.bbg"])
        scr = menubg.decompress(bbg[struct.unpack_from("<I", bbg, 12)[0]:])
        base = min(e & 0x3FF for e in struct.unpack(f"<{len(scr) // 2}H", scr))
        _, w, h, px, pal = uibg.bbg_load(bbg, base)
        pic.append(bytes(px))
    if (w, h) != (256, 192) or max(pic[0]) > 15 or pic[0] != pic[0][::-1] or \
            pic[1] != b"".join(pic[0][y * 256:y * 256 + 256][::-1] for y in range(192)):
        raise SystemExit(f"pack_boss({boss_key}): the defeat pictures are not one mirrored quarter pair")
    page = next((i for i in range(len(pages)) if all(t["y"] + t["h"] <= 160 for t in textures if t["page"] == i)), None)
    if page is None:
        page = len(pages)
        pages.append(bytearray(32768))
    half = pic[0][:96 * 256]
    pages[page][160 * 128:] = bytes(half[i] | half[i + 1] << 4 for i in range(0, len(half), 2))
    cluts.append(bytearray(struct.pack("<16H", 0, *((c & 0x7FFF) or 0x0421 for c in pal[1:16]))))
    return struct.pack("<4H", page, 160 << 8, len(cluts) - 1, 0)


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
        if not rel.startswith("models/") or rel.endswith("_p1.dcm"):  # (the DC's models in Blaze's colours: MPLS here)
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


def _coalesce_limbs(raw_limbs, raw_verts, raw_faces):
    """Coalesce limbs sharing (mat, vis, visdef, flags, pal) up to 64 verts per limb.
    Vertex UV byte pairs at MVTX+14 are already normalized per-face before coalescing."""
    groups: dict[tuple, list[tuple[int, list[bytes], list[bytes]]]] = {}
    group_order: list[tuple] = []
    nvtx = len(raw_verts)
    nface = len(raw_faces)

    for lb in raw_limbs:
        l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(rcm.LIMB_FMT, lb, 0)
        if l_nv == 0 or l_nf == 0:
            continue
        vs = [bytes(raw_verts[vi][:8]) + bytes(6) + bytes(raw_verts[vi][14:16]) + bytes(4)
              for vi in range(l_fv, min(l_fv + l_nv, nvtx))]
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


def _limbs_along(raw_limbs, raw_verts, raw_faces, order, scale: float):
    """Limbs of neighbouring faces: the faces sorted by how far along the model they are, then filled into limbs of up to
    64 vertices and 85 units, so that a limb covers a short stretch of a long model (one material, palette and flag set at a time).
    order = (along(p), further(p, d)). Every quad's edges 0-2 and 1-3 run along the model (the renderer cuts those), and
    the model's far end reaches one unit into the next piece: no gap between them from the rounding of two matrices."""
    along, further = order
    end = max(along([c / scale for c in struct.unpack_from("<hhh", v, 0)]) for v in raw_verts)
    groups: dict[tuple, list] = {}
    for lb in raw_limbs:
        l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(rcm.LIMB_FMT, lb, 0)
        assert not l_fl & 1, "one palette matrix a limb"
        for fi in range(l_ff, l_ff + l_nf):
            kind, _p1, _p2, *ix = struct.unpack_from("<BBHBBBB", raw_faces[fi], 0)
            vs = []
            for k in range(kind):
                rv = raw_verts[l_fv + ix[k]]
                vs.append(bytes(rv[:8]) + bytes(6) + bytes(rv[14:16]) + bytes(4))
            pos = [[c / scale for c in struct.unpack_from("<hhh", v, 0)] for v in vs]
            at = [along(p) for p in pos]
            for k in range(kind):
                if at[k] > end - 0.1:
                    vs[k] = struct.pack("<hhh", *(round(c * scale) for c in further(pos[k], 1.0))) + vs[k][6:]
            if kind == 4 and abs(at[0] - at[2]) + abs(at[1] - at[3]) < abs(at[0] - at[1]) + abs(at[2] - at[3]):
                vs = [vs[2], vs[0], vs[3], vs[1]]   # a quarter turn: the same side stays in front
            groups.setdefault((l_pi, l_mat, l_vis, l_visdef, l_fl, l_pad), []).append((round(sum(at) / kind, 3), vs))
    m_limbs: list[bytes] = []
    m_verts: list[bytes] = []
    m_faces: list[bytes] = []
    for (l_pi, l_mat, l_vis, l_visdef, l_fl, l_pad), fl in groups.items():
        fl.sort(key=lambda f: f[0])
        batches: list[tuple[dict, list]] = [({}, [])]
        first = 0.0
        for a, vs in fl:
            vmap, fs = batches[-1]
            if fs and (len(vmap) + len({v for v in vs if v not in vmap}) > 64 or a - first >= 85):
                batches.append(({}, []))
                vmap, fs = batches[-1]
            if not fs:
                first = a
            fs.append([vmap.setdefault(v, len(vmap)) for v in vs])
        for vmap, fs in batches:
            m_limbs.append(struct.pack(rcm.LIMB_FMT, l_pi, len(m_verts), len(vmap), len(m_faces), len(fs), l_mat, l_vis,
                                       l_visdef, l_fl, l_pad))
            m_verts += list(vmap)
            m_faces += [struct.pack("<BBHBBBB", len(f), 0, 0, *(f + [0])[:4]) for f in fs]
    return m_limbs, m_verts, m_faces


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
        # BossChunk layout (boss_core.c:86): u32 addr, size, off
        a, sz, o = struct.unpack_from("<III", raw, 8 + i * 12)
        if a <= 0x02368bdc < a + sz:
            off = o + (0x02368bdc - a)
            vals = raw[off:off + 104]
            return set(v for v in vals if v < 104) | {0, 1, 2, 3, 4}
    return set(range(104))


def _uv_axis_texels(coords: list[float], size: int, repeat: bool, flip: bool) -> list[int]:
    """Map one face's float UV axis coordinates cleanly into [0, size-1] without ever
    wrapping u=1.0 back to 0 (which destroyed 710 repeated strips across all 9 bosses!)."""
    if size <= 1:
        return [0] * len(coords)
    if not repeat:
        out = []
        for c in coords:
            t = int(round(c * (size - 1)))
            out.append(0 if t < 0 else (size - 1 if t >= size else t))
        return out
    import math
    cmin = min(coords)
    cmax = max(coords)
    # Shift face uniformly by an integer tile index so [k, k+1] maps cleanly to [0, size-1]
    base = math.floor(cmin + 1e-4)
    if cmax - base > 1.02:
        # Face still spans >1 tile (e.g. cap reached on huge tiled surface): clamp cleanly inside [0, size-1]
        out = []
        for c in coords:
            u = c - base
            if flip and (base & 1):
                u = 1.0 - u
            t = int(round(u * (size - 1)))
            out.append(0 if t < 0 else (size - 1 if t >= size else t))
        return out
    odd_flip = flip and ((base & 1) != 0)
    out = []
    for c in coords:
        u = c - base
        if odd_flip:
            u = 1.0 - u
        t = int(round(u * (size - 1)))
        out.append(0 if t < 0 else (size - 1 if t >= size else t))
    return out


def _lerp_vert(va: tuple, vb: tuple, t: float) -> tuple:
    # (vx, vy, vz, u, v, nx, ny, nz, vp, vflags, colour)
    return (
        va[0] + (vb[0] - va[0]) * t,
        va[1] + (vb[1] - va[1]) * t,
        va[2] + (vb[2] - va[2]) * t,
        va[3] + (vb[3] - va[3]) * t,
        va[4] + (vb[4] - va[4]) * t,
        va[5], va[6], va[7], va[8], va[9], va[10],
    )


def _bilerp_quad(v0: tuple, v1: tuple, v2: tuple, v3: tuple, s: float, t: float) -> tuple:
    # PVR/PS1 Z-order: v0=(0,0), v1=(1,0), v2=(0,1), v3=(1,1)
    top = _lerp_vert(v0, v1, s)
    bot = _lerp_vert(v2, v3, s)
    return _lerp_vert(top, bot, t)


def _subdivide_quad_grid(v0: tuple, v1: tuple, v2: tuple, v3: tuple, nx: int, ny: int) -> list[tuple]:
    grid = [[_bilerp_quad(v0, v1, v2, v3, ix / nx, iy / ny) for ix in range(nx + 1)] for iy in range(ny + 1)]
    out = []
    for iy in range(ny):
        for ix in range(nx):
            out.append((grid[iy][ix], grid[iy][ix + 1], grid[iy + 1][ix], grid[iy + 1][ix + 1]))
    return out


def split_assets(files: list[str]) -> tuple[list[str], list[str], list[str]]:
    """An explicit model/anim list (P15 cutscene scenes, tools/ps1/pack_cs3d.py) in parse_assets' order."""
    dcms = [f for f in files if f.endswith(".dcm")]
    dcas = [f for f in files if f.endswith(".dca")]
    dcvs = [f for f in files if f.endswith(".dcv")]
    return dcms, dcas, dcvs


def build_boss_pak(boss_key: str, out_path: Path, stride: int = 2, files: list[str] | None = None,
                   models_dir: Path | None = None, anim_opts: dict | None = None,
                   extra: list[tuple[str, bytes]] | None = None, subdivide: bool = True, face_order=None) -> None:
    """boss_key 'cs' with files: a cutscene scene pack (the same runtime sections, no BDAT). P13 (pack_special.py):
    models_dir names another converted set, anim_opts are pack_dani's options, extra sections go before the VRAM tail
    and subdivide=False keeps the skies' faces whole."""
    dcms, dcas, dcvs = parse_assets(boss_key) if files is None else split_assets(files)
    models_dir = models_dir or ROOT / "build/dreamcast/models"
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
    model_mat_cluts: list[list[int]] = []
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
                                      rcm._q12(uva), rcm._q12(uvd), rcm._q12(uve), rcm._q12(uvf),
                                      _lit_word(light, ambient)))
            if (flags & 0x10) and texture < len(model["textures"]):
                trans_tex_idxs.add(texture)
        m_texs = []
        m_tex_pals = []
        for ti, _tex in enumerate(model["textures"]):
            rec = texture_records[tex_cursor]
            tex_cursor += 1
            if ti in trans_tex_idxs:
                # Set STP bit 15 on non-zero colors for clean PS1 semi-transparency
                cols = list(struct.unpack("<16H", cluts[rec["pal"]]))
                cols = [(c | 0x8000) if c != 0 else 0 for c in cols]
                cluts[rec["pal"]] = bytearray(struct.pack("<16H", *cols))
            m_tex_pals.append(rec["pal"])
            m_texs.append(struct.pack(rcm.TEX_FMT, rec["page"], rec["flags"] & 0x3, rec["pal"],
                                      rec["x"], rec["y"], rec["w"], rec["h"]))
        model_mat_cluts.append([
            m_tex_pals[mat[0]] if (mat[0] < len(m_tex_pals)) else -1
            for mat in model["materials"]
        ])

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

        is_sky = "_sky" in fname and subdivide
        is_heavy_sky = is_sky and "bsf_sky" in fname
        is_floor_base = ("bs6_base" in fname)
        is_arena_or_sky = (
            "_base" in fname or "_water" in fname or is_sky or "_passage" in fname
        )
        max_dim = max(
            (max(abs(v[0]), abs(v[1]), abs(v[2])) for v in model["vertices"]),
            default=1.0,
        )
        subdiv_edge = (0.35 if is_heavy_sky else (0.20 if is_floor_base else (0.25 if is_sky else 0.30))) * max(max_dim, 1.0)

        for strip_index, (first, count, _prim) in enumerate(model["strips"]):
            material, vis_node, vis_default = by_strip.get(strip_index, (0, 0xFFFF, 1))
            mat_ti, mflags = (0xFFFF, 0)
            tx = ty = 0
            tw = th = 1
            if material < len(m_mats):
                mat_ti, mflags = struct.unpack_from("<HH", m_mats[material], 0)
                if mat_ti < len(m_texs):
                    _pg, _fl, _pal, tx, ty, tw, th = struct.unpack_from(rcm.TEX_FMT, m_texs[mat_ti], 0)
            rep_s, rep_t = bool(mflags & 1), bool(mflags & 2)
            flp_s, flp_t = bool(mflags & 4), bool(mflags & 8)

            poly_verts: list[tuple] = []  # list of (tuple_of_vert_tuples, kind)
            if _prim == 0 and count >= 3:
                for i in range(0, count - 2, 3):
                    vs3 = (model["vertices"][first + i], model["vertices"][first + i + 1], model["vertices"][first + i + 2])
                    poly_verts.append((vs3, 3))
            elif _prim == 1 and count >= 4:
                for i in range(0, count - 3, 4):
                    vs4 = (model["vertices"][first + i], model["vertices"][first + i + 1],
                           model["vertices"][first + i + 2], model["vertices"][first + i + 3])
                    poly_verts.append((vs4, 4))
            elif _prim == 3 and count >= 4 and count % 2 == 0:
                for i in range(count // 2 - 1):
                    vs4 = (model["vertices"][first + 2 * i], model["vertices"][first + 2 * i + 1],
                           model["vertices"][first + 2 * i + 2], model["vertices"][first + 2 * i + 3])
                    poly_verts.append((vs4, 4))
            else:
                for k in range(count - 2):
                    tri = (first + k, first + k + 1, first + k + 2) if k % 2 == 0 else \
                          (first + k + 1, first + k, first + k + 2)
                    vs3 = (model["vertices"][tri[0]], model["vertices"][tri[1]], model["vertices"][tri[2]])
                    poly_verts.append((vs3, 3))

            # Expand multi-tile repeated quads and huge arena/sky quads into crisp PS1 sub-quads
            expanded: list[tuple] = []
            for fvs, kind in poly_verts:
                if kind == 4 and len(set(v[8] for v in fvs)) == 1:
                    v0, v1, v2, v3 = fvs
                    nx = 1
                    ny = 1
                    if rep_s:
                        du0 = max(abs(v1[3] - v0[3]), abs(v3[3] - v2[3]))
                        du1 = max(abs(v2[3] - v0[3]), abs(v3[3] - v1[3]))
                        if du0 > 1.05:
                            nx = max(nx, min(4, int(round(du0))))
                        if du1 > 1.05:
                            ny = max(ny, min(4, int(round(du1))))
                    if rep_t:
                        dv0 = max(abs(v1[4] - v0[4]), abs(v3[4] - v2[4]))
                        dv1 = max(abs(v2[4] - v0[4]), abs(v3[4] - v1[4]))
                        if dv0 > 1.05:
                            nx = max(nx, min(4, int(round(dv0))))
                        if dv1 > 1.05:
                            ny = max(ny, min(4, int(round(dv1))))
                    if is_arena_or_sky and nx == 1 and ny == 1:
                        ex = max(
                            ((v1[0] - v0[0]) ** 2 + (v1[1] - v0[1]) ** 2 + (v1[2] - v0[2]) ** 2) ** 0.5,
                            ((v3[0] - v2[0]) ** 2 + (v3[1] - v2[1]) ** 2 + (v3[2] - v2[2]) ** 2) ** 0.5,
                        )
                        ey = max(
                            ((v2[0] - v0[0]) ** 2 + (v2[1] - v0[1]) ** 2 + (v2[2] - v0[2]) ** 2) ** 0.5,
                            ((v3[0] - v1[0]) ** 2 + (v3[1] - v1[1]) ** 2 + (v3[2] - v1[2]) ** 2) ** 0.5,
                        )
                        max_div = 3 if ((is_sky and not is_heavy_sky) or is_floor_base) else 2
                        if ex > subdiv_edge:
                            nx = min(max_div, int(ex / subdiv_edge) + 1)
                        if ey > subdiv_edge:
                            ny = min(max_div, int(ey / subdiv_edge) + 1)
                    if nx > 1 or ny > 1:
                        for sq in _subdivide_quad_grid(v0, v1, v2, v3, nx, ny):
                            expanded.append((sq, 4))
                        continue
                expanded.append((fvs, kind))

            for fvs, kind in expanded:
                palette = fvs[0][8]
                key = (palette, material, vis_node, vis_default)
                if active is None or active["key"] != key:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)

                if mat_ti < len(m_texs):
                    us_px = _uv_axis_texels([v[3] for v in fvs], tw, rep_s, flp_s)
                    vs_px = _uv_axis_texels([v[4] for v in fvs], th, rep_t, flp_t)
                    uv_words = [(((vs_px[k] + ty) & 0xFF) << 8) | ((us_px[k] + tx) & 0xFF) for k in range(len(fvs))]
                else:
                    uv_words = [0] * len(fvs)

                vbytes_list = []
                for k, vt in enumerate(fvs):
                    vx, vy, vz, u, v, nx_, ny_, nz_, vp, _vflags, _colour = vt
                    vb = struct.pack(
                        rcm.VTX_FMT,
                        max(-32768, min(32767, int(round(vx * scale)))),
                        max(-32768, min(32767, int(round(vy * scale)))),
                        max(-32768, min(32767, int(round(vz * scale)))),
                        vp,
                        nx_ >> 2, ny_ >> 2, nz_ >> 2, 0,
                        max(-32768, min(32767, int(round(u * rcm.UV_ONE)))),
                        max(-32768, min(32767, int(round(v * rcm.UV_ONE)))),
                    )
                    vbm = bytearray(vb)
                    struct.pack_into("<H", vbm, 14, uv_words[k])
                    vbytes_list.append((bytes(vbm), vp))

                new_count = sum(1 for vb, _ in set(vbytes_list) if vb not in active["map"])
                if len(active["verts"]) + new_count > rcm.LIMB_VERTS:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)
                idx = []
                for vb, vp in vbytes_list:
                    if vb not in active["map"]:
                        if vp != active["palette"]:
                            active["flags"] |= 1
                        active["map"][vb] = len(active["verts"])
                        active["verts"].append(vb)
                        raw_verts.append(bytearray(vb))
                    idx.append(active["map"][vb])
                d = idx[3] if kind == 4 else 0
                raw_faces.append(struct.pack(rcm.FACE_FMT, kind, 0, 0, idx[0], idx[1], idx[2], d))
                active["faces"].append(1)
        flush()

        along = face_order(fname) if face_order else None
        if along:
            m_limbs, m_verts, m_faces = _limbs_along(raw_limbs, raw_verts, raw_faces, along, float(scale))
        else:
            m_limbs, m_verts, m_faces = _coalesce_limbs(raw_limbs, raw_verts, raw_faces)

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
    bdat_raw = (ROOT / "build/dreamcast/boss/bossdata.bin").read_bytes() if boss_key not in ("bex", "cs") else b""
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
        if boss_key == "z73" and fname == "narc__player_lz7__son.dca":
            # Boss 7 shares M06.PAK / BLZ.PAK resident son.dca (ALL 81 anims at stride=2, zero RAM duplication!)
            continue
        else:
            dani = pack_dani(p, set(range(na)), stride=eff_stride, **(anim_opts or {}))
        while len(anmb) & 3:
            anmb.append(0)
        off = len(anmb)
        anmb += dani
        anmt += struct.pack("<64sII", fname.encode("latin-1")[:63].ljust(64, b"\0"), off, len(dani))

    # Pack all .dcv visibility animations
    vist = bytearray()
    visb = bytearray()
    for fname in dcvs:
        if boss_key == "z73" and fname == "narc__player_lz7__son.dcv":
            # Boss 7 shares M06.PAK / BLZ.PAK resident son.dcv directly!
            continue
        p = models_dir / fname
        if not p.exists():
            continue
        raw = p.read_bytes()
        while len(visb) & 3:
            visb.append(0)
        off = len(visb)
        visb += raw
        vist += struct.pack("<64sII", fname.encode("latin-1")[:63].ljust(64, b"\0"), off, len(raw))

    mpls = _build_mpls(boss_key, dcm_names, parsed, model_mat_cluts, cluts)

    lines = _defeat_lines(boss_key, pages, texture_records, cluts) if boss_key in BOSS_STAGE_IDS else b""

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
    if mpls:
        sections.append(("MPLS", mpls))
    if lines:
        sections.append(("DFLN", lines))

    sections += extra or []
    if boss_key == "cs":
        pass
    elif boss_key == "bex":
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

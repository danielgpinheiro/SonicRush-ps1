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
    MLBB  8 B per limb: the ball around its vertices, int16 x, y, z, uint16 radius (0xffff: they hang on several bones)
    MVTX  12 B per vertex (x, y, z, palette index, page u, v; pack_player.vtx12)
    MFAC   8 B per face (PS1 POLY_FT4 Z-order / POLY_FT3)
    ANMT  72 B per .dca animation file: char name[64], u32 off, u32 size (in ANMB)
    ANMB  concatenated compact DANI blobs (Q11 T, Q14 quat R, Q12 S)
    VIST  72 B per .dcv visibility file: char name[64], u32 off, u32 size (in VISB)
    VISB  raw DCA1 kind-2 visibility blobs
    BDAT  bossdata.bin (or bossex.bin for bex)
    B7BC  boss7bac.bin (z73 only)
    ZEXD  zex.bin without its picture: the sky's 22 palettes (bex only)
    ZEXT  the sky's picture at the PS1's size, as VRAM rows (bex only, extra_sky)
    VSSH  the two VS panels at the size they are shown (bex only, extra_vs)
    MTPG  [TAIL] 32 KiB per 4bpp 256x256 texture page (streamed to VRAM, reclaimed)
    MTPL  [TAIL] 32 B per 16-color BGR555 CLUT (streamed to VRAM, reclaimed)
"""
from __future__ import annotations

import math
import os
import re
import struct
import subprocess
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


def _lit_word(light: int, ambient: int, alpha: int = 31) -> int:
    """MMAT's last word: DS polygon alpha << 24 | light mask << 16 | ambient colour (DS 15-bit, lit materials only)."""
    return alpha << 24 | (0 if not light & 7 else (light & 7) << 16 | _rgb15(ambient))


def _rgb15(argb: int) -> int:
    return (argb >> 19 & 31) | (argb >> 6 & 0x3E0) | (argb << 7 & 0x7C00)


# MMAT flags of this packer: the uv is computed at the draw (REG-147) / the texture itself has half clear texels
MF_UVANIM, MF_CLEARTEX = 0x1000, 0x2000
LF_TEXELS = 4     # MLIM flag: the texture moves and repeats; whole texels from the limb's first, its place in the repeat in the last field
LF_COLOUR = 2     # MLIM flag: every vertex carries its own colour (REG-149)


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


def _cell(raw_verts, shift: int) -> float | None:
    """How wide a limb of this model may be, in its vertex units: the arenas and their scenery are far wider than the
    picture, and a limb is transformed whole as soon as any of it may be in sight. None: a small model, or a sky (the
    limbs srLimbRun does not draw cost more each than their points)."""
    if not raw_verts or shift == 14:
        return None
    pts = [struct.unpack_from("<3h", v, 0) for v in raw_verts]
    wide = max(max(p[k] for p in pts) - min(p[k] for p in pts) for k in range(3))
    return max(100 * (1 << shift), wide / 12) if wide > 400 * (1 << shift) else None


def _split_by_place(faces: list[list[bytes]], cell: float) -> list[list[list[bytes]]]:
    """faces (their vertices) in groups of neighbours, each of at most 64 vertices and, down to six faces, one cell wide"""
    pts = [[struct.unpack_from("<3h", v, 0) for v in f] for f in faces]
    ext = [(min(p[k] for f in pts for p in f), max(p[k] for f in pts for p in f)) for k in range(3)]
    k = max(range(3), key=lambda a: ext[a][1] - ext[a][0])
    if len({v for f in faces for v in f}) <= 64 and (ext[k][1] - ext[k][0] <= cell or len(faces) <= 6):
        return [faces]
    by = sorted(range(len(faces)), key=lambda i: sum(p[k] for p in pts[i]) / len(pts[i]))
    low = set(by[:len(by) // 2])
    return (_split_by_place([f for i, f in enumerate(faces) if i in low], cell)
            + _split_by_place([f for i, f in enumerate(faces) if i not in low], cell))


def _texels(v: bytes, scale) -> tuple[int, int]:
    """a corner's texels, counted on over the repeats (emitMoving in ps1/render/boss_ps1.cpp reckons the same)"""
    return tuple(c * s >> 14 for c, s in zip(struct.unpack_from("<2h", v, 14), scale))


def _split_by_texels(faces: list[list[bytes]], scale) -> list[list[list[bytes]]]:
    """faces whose texture (a, d, w, h) moves and repeats, in groups of at most 64 vertices whose texels fit a corner's 8 bits
    wherever in the repeat the first one is"""
    uv = [[_texels(v, scale) for v in f] for f in faces]
    ext = [max(p[k] for f in uv for p in f) - min(p[k] for f in uv for p in f) + scale[2 + k] for k in (0, 1)]
    if len(faces) == 1 or len({v for f in faces for v in f}) <= 64 and max(ext) <= 256:
        return [faces]
    k = 0 if ext[0] > ext[1] else 1
    by = sorted(range(len(faces)), key=lambda i: sum(p[k] for p in uv[i]) / len(uv[i]))
    low = set(by[:len(by) // 2])
    return (_split_by_texels([f for i, f in enumerate(faces) if i in low], scale)
            + _split_by_texels([f for i, f in enumerate(faces) if i not in low], scale))


def _coalesce_limbs(raw_limbs, raw_verts, raw_faces, shift: int = 0, moving={}):
    """Coalesce limbs sharing (mat, vis, visdef, flags, pal) up to 64 verts per limb. moving: the materials whose texture
    moves and repeats at one scale: (a, d, w, h).
    Vertex UV byte pairs at MVTX+14 are already normalized per-face before coalescing."""
    cell = _cell(raw_verts, shift)
    groups: dict[tuple, list[tuple[int, list[bytes], list[bytes]]]] = {}
    group_order: list[tuple] = []
    nvtx = len(raw_verts)
    nface = len(raw_faces)

    for lb in raw_limbs:
        l_pi, l_fv, l_nv, l_ff, l_nf, l_mat, l_vis, l_visdef, l_fl, l_pad = struct.unpack_from(rcm.LIMB_FMT, lb, 0)
        if l_nv == 0 or l_nf == 0:
            continue
        vs = [bytes(raw_verts[vi][:8]) + bytes(6) + bytes(raw_verts[vi][14:18]) + bytes(2)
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
        if pi_key >= 0 and not l_fl & LF_COLOUR and (cell or l_mat in moving):
            quads = [[vs[i] for i in struct.unpack_from("<4B", f, 4)[:f[0]]] for _pi, vs, fs in groups[key] for f in fs]
            for part in _split_by_texels(quads, moving[l_mat]) if l_mat in moving else _split_by_place(quads, cell):
                vmap: dict[bytes, int] = {}
                fl, at = l_fl, l_pad
                if l_mat in moving:
                    size = moving[l_mat][2:]
                    uv = {v: _texels(v, moving[l_mat]) for q in part for v in q}
                    lo = [min(p[k] for p in uv.values()) for k in (0, 1)]
                    if all(max(p[k] for p in uv.values()) - lo[k] + size[k] <= 256 for k in (0, 1)):   # (or one face too large: cut at the draw)
                        part = [[v[:14] + bytes((uv[v][0] - lo[0], uv[v][1] - lo[1])) + v[16:] for v in q] for q in part]
                        fl, at = l_fl | LF_TEXELS, lo[0] % size[0] | lo[1] % size[1] << 8
                fs = [struct.pack("<BBH4B", len(q), 0, 0, *([vmap.setdefault(v, len(vmap)) for v in q] + [0])[:4]) for q in part]
                flush_batch(b_pi, l_mat, l_vis, l_visdef, fl, at, list(vmap), fs)
            continue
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


# z63, z73: their arenas are mostly in sight at once: more limbs cost 3 lines a picture there and save none (P19).
# zf3: 8 KB more left no room for the boss's banks after Blaze's story scene (REG-168)
WHOLE_ARENA = ("z63", "z73", "zf3")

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
                vs.append(bytes(rv[:8]) + bytes(6) + bytes(rv[14:18]) + bytes(2))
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


def limb_balls(headers, limbs, vertices) -> bytes:
    """MLBB: what the drawing code needs to leave a limb out of sight alone (P19)"""
    limbs, vertices = b"".join(limbs), b"".join(vertices)
    out = bytearray(len(limbs) // 16 * 8)
    for h in headers:
        nl, first_limb, first_vert = struct.unpack_from("<H", h, 30)[0], *struct.unpack_from("<2I", h, 52)
        for li in range(first_limb, first_limb + nl):
            _pi, fv, nv = struct.unpack_from("<3H", limbs, li * 16)
            pts = [struct.unpack_from("<4h", vertices, (first_vert + fv + i) * rcm.VTX_SIZE) for i in range(nv)]
            r, mid = 0xffff, (0, 0, 0)
            if pts and len({p[3] for p in pts}) == 1:
                mid = tuple((min(p[k] for p in pts) + max(p[k] for p in pts)) // 2 for k in range(3))
                r = min(0xffff, math.isqrt(max(sum((p[k] - mid[k]) ** 2 for k in range(3)) for p in pts)) + 1)
            struct.pack_into("<3hH", out, li * 8, *mid, r)
    return bytes(out)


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
        va[5], va[6], va[7], va[8], va[9],
        va[10] if va[10] == vb[10] else sum(
            round((va[10] >> k & 255) + ((vb[10] >> k & 255) - (va[10] >> k & 255)) * t) << k for k in (0, 8, 16)),
    )


def _bilerp_quad(v0: tuple, v1: tuple, v2: tuple, v3: tuple, s: float, t: float) -> tuple:
    # PVR/PS1 Z-order: v0=(0,0), v1=(1,0), v2=(0,1), v3=(1,1)
    top = _lerp_vert(v0, v1, s)
    bot = _lerp_vert(v2, v3, s)
    return _lerp_vert(top, bot, t)


def _tile_cuts(a0: tuple, a1: tuple, b0: tuple, b1: tuple, rep_s: bool, rep_t: bool) -> list[float]:
    """Where a quad's edges a0-a1 and b0-b1 cross the borders of a repeated texture (REG-148): [0, ..., 1]"""
    cuts = {0.0, 1.0}
    for k, rep in ((3, rep_s), (4, rep_t)):
        da, db = a1[k] - a0[k], b1[k] - b0[k]
        if not rep or max(abs(da), abs(db)) < 0.05:
            continue
        lo, hi = sorted((a0[k], a1[k]))
        for n in range(math.ceil(lo + 0.03), math.floor(hi - 0.03) + 1):
            if abs(da) > 0.05:
                cuts.add((n - a0[k]) / da)
    return sorted(cuts)


def _cut_quad(v0: tuple, v1: tuple, v2: tuple, v3: tuple, sx: list[float], sy: list[float]) -> list[tuple]:
    grid = [[_bilerp_quad(v0, v1, v2, v3, s, t) for s in sx] for t in sy]
    return [(grid[j][i], grid[j][i + 1], grid[j + 1][i], grid[j + 1][i + 1])
            for j in range(len(sy) - 1) for i in range(len(sx) - 1)]


def _match_cuts(polys: list[tuple], scale: float, match: bool = True) -> list[tuple]:
    """[(corners, kind, where edge 0-1 is cut, where edge 0-2 is cut)] -> the pieces of every face, [[(corners, kind)]].
    Two faces that share an edge cut it at the same points: a corner of one inside the other's edge leaves a dotted line
    of empty pixels between them (REG-151). A quad's opposite edges have the same cuts, so they go on through its row."""
    def at(v):
        return tuple(int(round(c * scale)) for c in v[:3]) + (v[8],)

    def one(vs):
        return len({v[8] for v in vs}) == 1

    def side(a, b, cuts=None):
        ka, kb = at(a), at(b)
        turn = kb < ka
        have = edges.setdefault((kb, ka) if turn else (ka, kb), set())
        if cuts:
            have |= {round(1 - c if turn else c, 6) for c in cuts if 0 < c < 1}
        return {round(1 - c, 6) if turn else c for c in have}

    if not match:
        return [[(q, 4) for q in _cut_quad(*vs, sx, sy)] if len(sx) + len(sy) > 4 else [(vs, kind)] for vs, kind, sx, sy in polys]

    edges: dict = {}
    for vs, kind, sx, sy in polys:
        if kind == 4 and one(vs):
            side(vs[0], vs[1], sx), side(vs[2], vs[3], sx), side(vs[0], vs[2], sy), side(vs[1], vs[3], sy)
    before = -1
    while before != sum(map(len, edges.values())):
        before = sum(map(len, edges.values()))
        for vs, kind, _sx, _sy in polys:
            if kind == 4 and one(vs):
                a, b, c, d = vs
                for e, g in (((a, b), (c, d)), ((a, c), (b, d))):
                    if at(e[0]) != at(e[1]) and at(g[0]) != at(g[1]):
                        side(*g, side(*e)), side(*e, side(*g))
    out = []
    for vs, kind, _sx, _sy in polys:
        if not one(vs):
            out.append([(vs, kind)])
        elif kind == 4:
            a, b, c, d = vs
            sx = sorted({0.0, 1.0} | side(a, b) | side(c, d))
            sy = sorted({0.0, 1.0} | side(a, c) | side(b, d))
            out.append([(q, 4) for q in _cut_quad(a, b, c, d, sx, sy)] if len(sx) + len(sy) > 4 else [(vs, 4)])
        else:
            # a triangle: the cuts of its edges become corners, joined to one of them
            ring = []
            for k in range(3):
                p, q = vs[k], vs[(k + 1) % 3]
                ring.append(p)
                ring += [_bilerp_quad(p, q, p, q, t, 0.0) for t in sorted(side(p, q))]
            if len(ring) > 3:   # from a point next to two cut edges, so that no piece is a line
                pieces, todo = [], ring[:]
                while len(todo) > 3:
                    area = []
                    for k in range(len(todo)):
                        p, q, r = todo[k - 1], todo[k], todo[(k + 1) % len(todo)]
                        u, w = [q[j] - p[j] for j in range(3)], [r[j] - p[j] for j in range(3)]
                        x = (u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0])
                        rest = [v for v in todo if v not in (p, q, r)]
                        # the rest must not end up on one line
                        flat = len(todo) == 4 and _tri_area(p, r, rest[0]) < 1e-9
                        area.append((not flat and sum(c * c for c in x) > 1e-18, -sum((r[j] - p[j]) ** 2 for j in range(3)), k))
                    k = max(area)[2]
                    pieces.append(((todo[k - 1], todo[k], todo[(k + 1) % len(todo)]), 3))
                    del todo[k]
                out.append(pieces + [(tuple(todo), 3)])
            else:
                out.append([(vs, 3)])
    return out


def _tri_area(p: tuple, q: tuple, r: tuple) -> float:
    u, w = [q[j] - p[j] for j in range(3)], [r[j] - p[j] for j in range(3)]
    return ((u[1] * w[2] - u[2] * w[1]) ** 2 + (u[2] * w[0] - u[0] * w[2]) ** 2 + (u[0] * w[1] - u[1] * w[0]) ** 2) ** 0.5


def _cstr(b: bytes) -> str:
    return b.split(b"\0")[0].decode("latin-1")


def _set_anims(path: Path) -> list[tuple[int, set[str]]] | None:
    """[(frames, material names)] of a converted material animation set (.dcc / .dcp / .dct); None for another file."""
    d = path.read_bytes()
    magic, _ver, kind, _size, na, _maxj, oa = struct.unpack_from("<4sHHIHHI", d, 0)
    if magic != b"DCA1" or not 3 <= kind <= 5:
        return None
    out = []
    for i in range(na):
        _nm, nf, nmat, oc, _od, _pad = struct.unpack_from("<16sHHIII", d, oa + i * 32)
        out.append((nf, {_cstr(d[oc + k * 76:oc + k * 76 + 16]) for k in range(nmat)}))
    return out


def _mat_names(path: Path) -> list[str]:
    d = path.read_bytes()
    n, ofs = struct.unpack_from("<H", d, 42)[0], struct.unpack_from("<I", d, 140)[0]
    return [_cstr(d[ofs + i * 52:ofs + i * 52 + 16]) for i in range(n)]


def _matset_names(raw: bytes, stage: int) -> list[tuple[str, str]]:
    """bossdata.bin's names of the material sets: (timing-table name, file), ("E<stage>:<effect>.<slot 0..2>", file)"""
    end = max(o + z for _a, z, o in (struct.unpack_from("<III", raw, 8 + i * 12)
                                     for i in range(struct.unpack_from("<H", raw, 6)[0])))
    end = (end + 3) & ~3
    end += 4 + struct.unpack_from("<I", raw, end)[0] * 36
    end += 4 + struct.unpack_from("<I", raw, end)[0] * 220
    na = struct.unpack_from("<I", raw, end)[0]
    end += 4
    for _ in range(na):
        end += 28 + ((struct.unpack_from("<I", raw, end + 24)[0] * 2 + 3) & ~3)
    out = []
    n = struct.unpack_from("<I", raw, end)[0]
    for i in range(n):
        r = raw[end + 4 + i * 120:end + 4 + (i + 1) * 120]
        out.append((_cstr(r[:24]), _cstr(r[24:])))
    end += 4 + n * 120
    for i in range(struct.unpack_from("<I", raw, end)[0]):
        r = raw[end + 4 + i * 316:end + 4 + (i + 1) * 316]
        if r[0] == stage:
            out += [("E%d:%s.%d" % (stage, _cstr(r[4:28]), k), _cstr(r[28 + k * 96:28 + (k + 1) * 96])) for k in range(3)]
    return [(a, f) for a, f in out if f]


def matbake() -> Path:
    """sp_matbake.c, built with the Dreamcast port's own model runtime"""
    exe = ROOT / "build/ps1/host/sp_matbake"
    src = [ROOT / "tools/ps1/sp_matbake.c", ROOT / "dreamcast/game/model/model.c"]
    if not exe.exists() or exe.stat().st_mtime < max(p.stat().st_mtime for p in src):
        exe.parent.mkdir(parents=True, exist_ok=True)
        tmp = exe.with_suffix(".%d" % os.getpid())
        subprocess.run(["cc", "-O1", "-I", str(ROOT / "dreamcast/game"), "-o", str(tmp), *map(str, src), "-lm"], check=True)
        tmp.replace(exe)
    return exe


def bake_materials(files: list[str], dcm_names: list[str], models_dir: Path, aliases: list[tuple[str, str]]):
    """The material animations (REG-147): {set file: [(frames, {(model, material): {channel: [value per frame]}})]}.
    Channels: alpha 0..31, dif and amb (DS colour), tex (index in the model), and the uv's a, d (Q12), e, f (Q12, not yet
    texels). Only what the set drives, evaluated by the Dreamcast port's own dcm_matanim_apply / dcm_matstate_uv."""
    names = [_mat_names(models_dir / f) for f in dcm_names]
    out: dict[str, list] = {}
    for f in dict.fromkeys([*files, *(f for _a, f in aliases)]):
        if f[-4:] not in (".dcc", ".dcp", ".dct") or not (models_dir / f).exists():
            continue
        sets = _set_anims(models_dir / f)
        if sets is None:
            continue
        anims = []
        for ai, (nf, mats) in enumerate(sets):
            bound: dict = {}
            for mi, mn in enumerate(names):
                if not mats & set(mn):
                    continue
                txt = subprocess.run([str(matbake()), "-a", str(ai), str(models_dir / dcm_names[mi]), str(models_dir / f)],
                                     check=True, capture_output=True, text=True).stdout
                for ln in txt.splitlines():
                    _fr, m, tex, alpha, dif, a, d, e, g, amb, on = map(int, ln.split())
                    ch = {}
                    if on & 1:
                        ch.update(alpha=alpha, dif=_rgb15(dif), amb=_rgb15(amb))
                    if on & 2:
                        ch["tex"] = tex
                    if on & 4 or (on & 2 and (a, d) != (4096, 4096)):
                        ch.update(a=a, d=d, e=e, f=g)
                    for k, v in ch.items():
                        bound.setdefault((mi, m), {}).setdefault(k, []).append(v)
            anims.append((nf, bound))
        out[f] = anims
    return out


def _build_manm(baked: dict, aliases: list[tuple[str, str]], tex_size, flags) -> bytes:
    """The section MANM: u32 names, then {u32 name hash, u32 offset}; a set: u16 animations, u16 0, u16 frames[] (4-byte
    aligned), u32 offset[]; an animation: u16 bindings, u16 0, then {u8 model, u8 material, u8 what (1 colour, 2 texture,
    4 uv), u8 0, u16 channel[4]} (colour: alpha, diffuse, ambient; texture: index; uv: a, d in Q12, e, f in texels). A
    channel is a list of keys in the pool at the end, in u16 units: count, first frames, values (held to the next key)."""
    pool: list[int] = []
    known: dict[tuple, int] = {}

    def channel(vals: list[int]) -> int:
        keys = [(0, vals[0])] + [(i, v) for i, v in enumerate(vals) if i and v != vals[i - 1]]
        rec = (len(keys), *(k for k, _v in keys), *(v & 0xFFFF for _k, v in keys))
        if rec not in known:
            known[rec] = len(pool)
            pool.extend(rec)
        return known[rec]

    body = bytearray()
    at: dict[str, int] = {}
    order = [(n, f) for n, f in [*((f, f) for f in baked), *aliases] if f in baked]
    base = 8 + 8 * len(order)
    for f, anims in baked.items():
        at[f] = base + len(body)
        head = struct.pack("<HH", len(anims), 0) + b"".join(struct.pack("<H", nf) for nf, _b in anims)
        head += b"\0" * (-len(head) % 4)
        ofs, recs = [], bytearray()
        for _nf, bound in anims:
            ofs.append(at[f] + len(head) + 4 * len(anims) + len(recs))
            rows = []
            for (mi, m), ch in sorted(bound.items()):
                if "alpha" in ch:
                    rows.append((mi, m, 1, [channel(ch["alpha"]), channel(ch["dif"]), channel(ch["amb"]), 0]))
                if "tex" in ch:
                    rows.append((mi, m, 2, [channel(ch["tex"]), 0, 0, 0]))
                if "a" in ch:
                    w, h = tex_size(mi, m)
                    fl = flags(mi, m)
                    e = [round(v * w / 4096) for v in ch["e"]]
                    g = [round(v * h / 4096) for v in ch["f"]]
                    if fl & 1:
                        e = [v % (w * 2) for v in e]   # (twice: a mirrored texture)
                    if fl & 2:
                        g = [v % (h * 2) for v in g]
                    rows.append((mi, m, 4, [channel(ch["a"]), channel(ch["d"]), channel(e), channel(g)]))
            recs += struct.pack("<HH", len(rows), 0)
            for mi, m, what, c in rows:
                recs += struct.pack("<BBBB4H", mi, m, what, 0, *c)
        body += head + struct.pack("<%dI" % len(ofs), *ofs) + recs
    if len(pool) > 0xFFFF:
        raise SystemExit("pack_boss: MANM: too many keys")
    names = b"".join(struct.pack("<II", _fnv1a(n), at[f]) for n, f in order)
    return struct.pack("<II", len(order), base + len(body)) + names + bytes(body) + struct.pack("<%dH" % len(pool), *pool)


def _material_sets(boss_key: str) -> list[str]:
    """the material sets the boss's own code asks for by file name"""
    if boss_key == "bex":
        rel = (ROOT / "build/dreamcast/boss/extra/assets.txt").read_text().split()
    else:
        rel = [t[1] for t in (ln.split() for ln in (ROOT / "build/dreamcast/boss/assets.txt").read_text().splitlines())
               if len(t) == 2 and t[0] == boss_key]
    return [r[7:] for r in rel if r[-4:] in (".dcc", ".dcp", ".dct") and r.startswith("models/")]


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

    # the material animations; the Special Stage (another models_dir) has its own (pack_special.py: SPMA)
    full = models_dir == ROOT / "build/dreamcast/models"
    aliases = [] if boss_key in ("bex", "cs") else _matset_names(
        (ROOT / "build/dreamcast/boss/bossdata.bin").read_bytes(), BOSS_STAGE_IDS[boss_key])
    baked = bake_materials(_material_sets(boss_key) if files is None else files, dcm_names, models_dir, aliases) if full else {}
    uv_mats: set[tuple[int, int]] = set()         # the materials whose uv moves
    fade_mats: set[tuple[int, int]] = set()       # the materials whose alpha moves
    mat_texs: dict[tuple[int, int], set[int]] = {}   # every texture an animation gives a material
    for anims in baked.values():
        for _nf, bound in anims:
            for mm, ch in bound.items():
                mat = parsed[mm[0]]["materials"][mm[1]]
                mat_texs.setdefault(mm, {mat[0]}).update(ch.get("tex", ()))
                if min(ch.get("alpha", [31])) < 31:
                    fade_mats.add(mm)
                if "a" in ch and mat[0] < len(parsed[mm[0]]["textures"]):
                    uv_mats.add(mm)
    # those that repeat both ways at one scale, by powers of two: the GPU's texture window does the repeating
    uv_even: dict[tuple[int, int], tuple[int, int, int, int]] = {}
    for mm in uv_mats:
        mat, seen = parsed[mm[0]]["materials"][mm[1]], [b[mm] for an in baked.values() for _nf, b in an if mm in b]
        tex = parsed[mm[0]]["textures"][mat[0]]
        scales = {(a, d) for ch in seen if "a" in ch for a, d in zip(ch["a"], ch["d"])} | {(rcm._q12(mat[10]), rcm._q12(mat[11]))}
        if (mat[1] & 15 == 3 and len(scales) == 1 and mat_texs[mm] == {mat[0]}
                and all(8 <= tex[k] <= 128 and not tex[k] & (tex[k] - 1) for k in ("w", "h"))):
            uv_even[mm] = (*scales.pop(), tex["w"], tex["h"])
    # A repeated texture that moves is stored twice in that direction, so a face (at most one repeat wide) never crosses
    # its end and the console cuts nothing: boss 2's water cost 2,000 lines a frame. TEX flags 4 (u) and 8 (v).
    twice: dict[tuple[int, int], int] = {}
    for tex in (t for model in parsed for t in model["textures"]):
        tex["ow"], tex["oh"] = tex["w"], tex["h"]
    for (mi, m), mat in ((mm, parsed[mm[0]]["materials"][mm[1]]) for mm in sorted(uv_mats)):
        for ti in mat_texs.get((mi, m), {mat[0]}):
            if ti < len(parsed[mi]["textures"]) and not mat[1] & 0xC:
                tex = parsed[mi]["textures"][ti]
                twice[mi, ti] = (4 if mat[1] & 1 and tex["w"] <= 64 else 0) | (8 if mat[1] & 2 and tex["h"] <= 64 else 0)
    for (mi, ti), how in twice.items():
        tex = parsed[mi]["textures"][ti]
        rows = [tex["pixels"][y * tex["w"] * 2:(y + 1) * tex["w"] * 2] * (2 if how & 4 else 1) for y in range(tex["h"])]
        parsed[mi]["textures"][ti] = tex | {"w": tex["w"] * (2 if how & 4 else 1), "h": tex["h"] * (2 if how & 8 else 1),
                                            "pixels": b"".join(rows) * (2 if how & 8 else 1)}
    # a sky's colour ramp keeps all its colours (REG-150): 8 bits a texel, TEX flag 16
    for model, fname in zip(parsed, dcm_names):
        for tex in model["textures"] if full and "_sky" in fname else ():
            n = len(set(struct.unpack("<%dH" % (tex["w"] * tex["h"]), tex["pixels"])))
            tex["deep"] = tex["format"] == 0 and tex["w"] <= 16 and 32 < n <= 255
    pages_obj, texture_records, raw_cluts = rcm._pack_textures([t for m in parsed for t in m["textures"]])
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
    for mdl_index, (model, fname) in enumerate(zip(parsed, dcm_names)):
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
            if full and texture < len(model["textures"]) and model["textures"][texture]["format"] == 2:
                flags |= MF_CLEARTEX
            if (mdl_index, len(m_mats)) in uv_mats:
                flags |= MF_UVANIM
            if (mdl_index, len(m_mats)) in fade_mats or flags & 0x10:
                trans_tex_idxs |= mat_texs.get((mdl_index, len(m_mats)), {texture})
            m_mats.append(struct.pack(rcm.MAT_FMT, texture, flags, diffuse,
                                      rcm._q12(uva), rcm._q12(uvd), rcm._q12(uve), rcm._q12(uvf),
                                      _lit_word(light, ambient, alpha if full else 0)))
        m_texs = []
        m_tex_pals = []
        for ti, _tex in enumerate(model["textures"]):
            rec = texture_records[tex_cursor]
            tex_cursor += 1
            how = twice.get((mdl_index, ti), 0)
            if ti in trans_tex_idxs:
                assert not rec["deep"], fname
                # Set STP bit 15 on non-zero colors for clean PS1 semi-transparency
                cols = list(struct.unpack("<16H", cluts[rec["pal"]]))
                cols = [(c | 0x8000) if c != 0 else 0 for c in cols]
                cluts[rec["pal"]] = bytearray(struct.pack("<16H", *cols))
            m_tex_pals.append(rec["pal"])
            m_texs.append(struct.pack(rcm.TEX_FMT, rec["page"], rec["flags"] & 0x3 | how | (16 if rec["deep"] else 0), rec["pal"], rec["x"], rec["y"],
                                      rec["w"] >> (how >> 2 & 1), rec["h"] >> (how >> 3)))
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
                    "default": default, "flags": LF_COLOUR if key[-1] else 0, "first_vertex": len(raw_verts),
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

        whole: list[tuple] = []     # every face of the model with its cuts
        strips: list[tuple] = []    # how many of them each strip has, and what drawing it needs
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

            # the material's fixed texture scale and shift (REG-148): u' = a * u + e, v' = d * v + f
            ua, vd, ue, vf = model["materials"][material][-4:] if material < len(m_mats) else (1.0, 1.0, 0.0, 0.0)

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

            # a uv that moves is put together at the draw: the plain texel here, the scale and shift there (REG-147)
            moving = (mdl_index, material) in uv_mats
            if full and not moving and (ua, vd, ue, vf) != (1.0, 1.0, 0.0, 0.0):
                poly_verts = [(tuple(v[:3] + (ua * v[3] + ue, vd * v[4] + vf) + v[5:] for v in fvs), kind)
                              for fvs, kind in poly_verts]

            # painted vertices (REG-149): the DS shows those colours, the material's own at the others
            painted = full and not moving and not mflags & 0x40 and any(v[9] & 1 and v[10] & 0xFFFFFF != 0xFFFFFF for fvs, _k in poly_verts for v in fvs)
            if painted:
                own = model["materials"][material][6]
                poly_verts = [(tuple(v if v[9] & 1 else v[:10] + (own,) for v in fvs), kind) for fvs, kind in poly_verts]

            # Expand multi-tile repeated quads and huge arena/sky quads into crisp PS1 sub-quads
            for fvs, kind in poly_verts:
                sx, sy = [0.0, 1.0], [0.0, 1.0]
                if kind == 4 and len(set(v[8] for v in fvs)) == 1:
                    v0, v1, v2, v3 = fvs
                    if full and not moving:
                        sx = _tile_cuts(v0, v1, v2, v3, rep_s, rep_t)
                        sy = _tile_cuts(v0, v2, v1, v3, rep_s, rep_t)
                    if is_arena_or_sky and len(sx) == len(sy) == 2:
                        ex = max(math.dist(v0[:3], v1[:3]), math.dist(v2[:3], v3[:3]))
                        ey = max(math.dist(v0[:3], v2[:3]), math.dist(v1[:3], v3[:3]))
                        max_div = 3 if ((is_sky and not is_heavy_sky) or is_floor_base) else 2
                        nx = min(max_div, int(ex / subdiv_edge) + 1) if ex > subdiv_edge else 1
                        ny = min(max_div, int(ey / subdiv_edge) + 1) if ey > subdiv_edge else 1
                        sx, sy = [k / nx for k in range(nx + 1)], [k / ny for k in range(ny + 1)]
                whole.append((fvs, kind, sx, sy))
            strips.append((len(poly_verts), material, vis_node, vis_default, painted, moving, mat_ti, rep_s, rep_t, flp_s, flp_t, tx, ty, tw, th))

        # boss 5's arena keeps its own cuts: 380 more faces would close 24 of its 85 open corners, the others are the game's
        cut = iter(_match_cuts(whole, scale, "bs5_base" not in fname))
        for nfaces, material, vis_node, vis_default, painted, moving, mat_ti, rep_s, rep_t, flp_s, flp_t, tx, ty, tw, th in strips:
            expanded = [piece for _ in range(nfaces) for piece in next(cut)]
            for fvs, kind in expanded:
                palette = fvs[0][8]
                key = (palette, material, vis_node, vis_default, painted)
                if active is None or active["key"] != key:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)

                if moving:
                    # quarter texels, 16 bits each, over the page uv and the colour of the other vertices
                    uvs = [(round(v[3] * tw * 4), round(v[4] * th * 4)) for v in fvs]
                elif mat_ti < len(m_texs):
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
                    if moving:
                        struct.pack_into("<hhH", vbm, 14, *uvs[k], 0)
                    else:
                        struct.pack_into("<HHH", vbm, 14, uv_words[k], _rgb15(_colour) if painted else 0, 0)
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
            m_limbs, m_verts, m_faces = _coalesce_limbs(raw_limbs, raw_verts, raw_faces, 14 if boss_key in WHOLE_ARENA else shift,
                                                        {m: s for (mi, m), s in uv_even.items() if mi == mdl_index})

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
        ("MLBB", limb_balls(headers, limbs, vertices)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("ANMT", bytes(anmt)),
        ("ANMB", bytes(anmb)),
        ("VIST", bytes(vist)),
        ("VISB", bytes(visb)),
    ]
    if baked:
        def tex_of(mi, m):
            return parsed[mi]["textures"][parsed[mi]["materials"][m][0]]
        sections.append(("MANM", _build_manm(
            baked, aliases, lambda mi, m: (tex_of(mi, m)["ow"], tex_of(mi, m)["oh"]) if (mi, m) in uv_mats else (1, 1),
            lambda mi, m: parsed[mi]["materials"][m][1])))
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
        zexd, zext = extra_sky((exdir / "zex.bin").read_bytes())
        sections.append(("ZEXD", zexd))
        sections.append(("ZEXT", zext))
        sections.append(("VSSH", extra_vs(exdir)))
    sections.append(("MTPG", b"".join(bytes(p) for p in pages)))
    sections.append(("MTPL", b"".join(bytes(c) for c in cluts)))

    pak = write_pak(sections, lambda d: b"".join(d[i:i + 8] + d[i + 14:i + 18] for i in range(0, len(d), 20)))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak)

    res_bytes = sum(len(d) for tag, d in sections if tag not in ("MTPG", "MTPL", "ZEXD", "ZEXT", "VSSH"))
    print(f"pack_boss({boss_key:3s} -> {out_path.name:7s}): {len(headers):2d} mdls, {len(dcas):2d} dca, {len(dcvs)} dcv | "
          f"res={res_bytes/1024:6.1f} KiB (ANMB={len(anmb)/1024:5.1f}K) | "
          f"VRAM={len(pages):2d}/{MAX_BOSS_PAGES} pages, {len(cluts):2d}/{MAX_BOSS_CLUTS} CLUTs | "
          f"total={len(pak)/1024:6.1f} KiB")


def extra_sky(zex: bytes) -> tuple[bytes, bytes]:
    """The Extra boss's sky (zex.bin: 256 x 256, 22 palettes of 192 colours) at 5/4, both ways, wrapped: 320 x 320.
    Every new texel is the palette entry nearest to the smooth colour in all 22 palettes at once, so the game's palette
    animation stays as it is. -> (header and palettes, w = h = 0; the picture: rows 0..255, then rows 256..319 as two
    halves of 160 texels, one above the other)."""
    import numpy as np
    w, h, npal = struct.unpack_from("<HHH", zex, 4)
    head = 12 + 512 + 384 * npal
    base = np.frombuffer(zex, "<u2", 192, 12)
    pals = np.vstack([base, np.frombuffer(zex, "<u2", 192 * npal, 12 + 512).reshape(npal, 192)])
    px = np.frombuffer(zex, "u1", w * h, head).reshape(h, w)
    px = np.where(px & 15, px, 0)      # colour 0 of every bank: the backdrop
    vec = np.stack([pals >> s & 31 for s in (0, 5, 10)], 2).astype(np.float64).transpose(1, 0, 2).reshape(192, -1)
    img = vec[px]
    for ax in (0, 1):
        n = img.shape[ax]
        at = (np.arange(n * 5 // 4) + 0.5) * 0.8 - 0.5
        i = np.floor(at).astype(int)
        f = (at - i).reshape([-1 if a == ax else 1 for a in range(3)])
        img = np.take(img, i % n, ax) * (1 - f) + np.take(img, (i + 1) % n, ax) * f
    used = np.unique(px)
    u, flat = vec[used], img.reshape(-1, vec.shape[1])
    near = np.concatenate([((u ** 2).sum(1)[None] - 2 * t @ u.T).argmin(1) for t in np.array_split(flat, 32)])
    out = used[near].astype("u1").reshape(320, 320)
    return (struct.pack("<4sHHHH", zex[:4], 0, 0, npal, 0) + zex[12:head],
            out[:256].tobytes() + out[256:, :160].tobytes() + out[256:, 160:].tobytes())


# the VS panel: the DS sub screen's rows 40..151 at 5/8 (the Dreamcast's 1.25 on 640 x 480) = 160 x 70
VS_K, VS_Y0 = 0.625, 40
VS_W, VS_H = 160, 128            # its sheet, in texels
VS_SPR = ("vs", "name", "enemy")


def extra_vs(exdir: Path) -> bytes:
    """Per character: u8 u, v, w, h, s8 x, y (from the sprite's place), 2 spare, for each of VS_SPR; pad to 32; the
    256-colour palette; the sheet. The panel's rows, averaged from the DS's (never across two bands that slide apart):
      v 0..29   rows 0..10, 31, 52..69: they stand still
      v 30..49  rows 11..30, columns 0..159 of 240 (the upper portrait slides 80 to the left)   rest at v 70, u 0
      v 50..69  rows 32..51, columns 0..159 of 240 (the lower one, 80 to the right)             rest at v 70, u 80"""
    import numpy as np
    from PIL import Image

    def shrink(rgba, x0, y0, w, h):
        """w x h pixels of 1.6 x 1.6 source pixels from (x0, y0): the mean of what is not clear"""
        def cover(n, a, size):
            m = np.zeros((n, size))
            for i in range(n):
                lo, hi = a + i / VS_K, a + (i + 1) / VS_K
                for k in range(max(0, math.floor(lo)), min(size, math.ceil(hi))):
                    m[i, k] = min(hi, k + 1) - max(lo, k)
            return m
        pre = rgba.copy()
        pre[..., :3] *= pre[..., 3:]
        got = np.einsum("yj,jic,xi->yxc", cover(h, y0, rgba.shape[0]), pre, cover(w, x0, rgba.shape[1])) * VS_K ** 2
        a = got[..., 3:]
        return np.concatenate([got[..., :3] / np.maximum(a, 1e-6), a >= 0.5], 2)

    def rgb(c):
        return [c & 31, c >> 5 & 31, c >> 10 & 31]

    d = exdir / "sprites/ex_vs"
    fr = (d / "frames.bin").read_bytes()
    npages, nimg, nanim = struct.unpack_from("<HHH", fr, 6)
    pw, ph = struct.unpack_from("<HH", fr, 16)
    images = [struct.unpack_from("<8h", fr, 16 + 4 * npages + 16 * i) for i in range(nimg)]
    anims = 16 + 4 * npages + 16 * nimg
    first = [struct.unpack_from("<H", fr, anims + 12 * i)[0] for i in range(nanim)]
    shown = [struct.unpack_from("<H", fr, anims + 12 * nanim + 4 * f)[0] for f in first]
    atlas = np.array([[(c >> 10) & 31, (c >> 5) & 31, c & 31, c >> 15]
                      for c in struct.unpack(f"<{pw * ph}H", (d / "atlas0.argb1555").read_bytes())],
                     float).reshape(ph, pw, 4)

    def sprite(ids, x, y):
        """the sprites `ids` at (x, y) of the DS screen, shrunk where they stand -> picture, offset from the place"""
        scr = np.zeros((192, 256, 4))
        for i in ids:
            _, ix, iy, iw, ih, ox, oy, _ = images[shown[i]]
            part = atlas[iy:iy + ih, ix:ix + iw]
            at = scr[y - oy:y - oy + ih, x - ox:x - ox + iw]
            at[part[..., 3] > 0] = part[part[..., 3] > 0]
        small = shrink(scr, 0, VS_Y0, 160, 70)
        ys, xs = np.nonzero(small[..., 3])
        small = small[ys.min():ys.max() + 1, xs.min():xs.max() + 1]
        return small, int(xs.min()) - round(x * VS_K), int(ys.min()) - round((y - VS_Y0) * VS_K)

    blob = b""
    for ch, name in enumerate(("vs_son.bin", "vs_blz.bin")):
        b = (exdir / name).read_bytes()
        w, h = struct.unpack_from("<HH", b, 4)
        pal = struct.unpack_from("<256H", b, 12)
        pic = np.array([rgb(pal[i]) + [1 if i & 15 else 0] for i in b[524:524 + w * h]], float).reshape(h, w, 4)
        sheet = np.zeros((VS_H, VS_W, 4))
        v = 0
        for y0, y1, r0, r1 in ((0, 11, 40, 58), (31, 32, 90, 92), (52, 70, 124, 152)):
            part = np.where((np.arange(h)[:, None, None] >= r0) & (np.arange(h)[:, None, None] < r1), pic, 0)
            got = shrink(part, 128, VS_Y0 + y0 / VS_K, 160, y1 - y0)
            sheet[v:v + y1 - y0] = got
            v += y1 - y0
        for y0, r0, r1, x0, at in ((11, 58, 90, 128, 30), (32, 92, 124, 0, 50)):
            band = shrink(pic[r0:r1], x0, 0, 240, 20)     # 32 rows are exactly 20
            sheet[at:at + 20] = band[:, :160]
            u = 0 if at == 30 else 80
            sheet[70:90, u:u + 80] = band[:, 160:]
        recs, u = b"", 0
        for ids, x, y in ((range(4, 8), 128, 91), ((ch,), 8, 47), ((2 + ch,), 160, 136)):
            small, ox, oy = sprite(ids, x, y)
            sh, sw = small.shape[:2]
            if u + sw > VS_W or 90 + sh > VS_H:
                raise SystemExit("pack_boss: the VS panel's sprites do not fit its sheet")
            sheet[90:90 + sh, u:u + sw] = small
            recs += struct.pack("<4B2b2x", u, 90, sw, sh, ox, oy)
            u += sw
        im = Image.fromarray(np.clip(np.round(sheet[..., :3] * 255 / 31), 0, 255).astype("u1"))
        q = im.quantize(255, kmeans=4, dither=Image.Dither.NONE)
        idx = np.where(sheet[..., 3] > 0, np.array(q) + 1, 0).astype("u1")
        qp = (q.getpalette() + [0] * 765)[:765]
        # bit 15: these colours blend when the panel fades (an opaque primitive ignores it)
        clut = [0] + [0x8000 | (qp[3 * i] * 31 + 127) // 255 | (qp[3 * i + 1] * 31 + 127) // 255 << 5
                      | (qp[3 * i + 2] * 31 + 127) // 255 << 10 for i in range(255)]
        blob += recs.ljust(32, b"\0") + struct.pack("<256H", *clut) + idx.tobytes()
    return blob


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

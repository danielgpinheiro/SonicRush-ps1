#!/usr/bin/env python3
"""P02: readers shared by the census tools (static stage census, PS1 VRAM plan, budgets).

Everything here reads the port's *converted* data in build/dreamcast (never the ROM itself), which is what
the PS1 build will consume: level.bin / blocktex.bin / bg.bin per stage, the sprite atlas dirs (frames.bin +
palettes.bin + atlasN.pt4|.argb1555), the NSBMD-derived .dcm models, and the module manifests that list which
resources a mode preloads.

Formats: docs/dreamcast/formats/*.md, tools/dreamcast/stages/level_format.h, tools/dreamcast/models/dcm.py.
"""
from __future__ import annotations

import importlib.util
import json
import os
import struct
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]          # ports/SonicRush-ps1
BUILD = ROOT / "build" / "dreamcast"

STAGES = ["z11", "z12", "z13", "z21", "z22", "z23", "z31", "z32", "z33", "z41", "z42", "z43",
          "z51", "z52", "z53", "z61", "z62", "z63", "z71", "z72", "z73", "z81", "z82", "z83",
          "z91", "z92"]

STAGES = [s for s in STAGES if (BUILD / "stages" / s / "level.bin").exists()]

# ---------------------------------------------------------------- level.bin
LVL_HDR = "<IHHBBBBHHHHHHIII"
LVL_NAMES = ("magic version header_size stage zone act flags width_blocks height_blocks num_blocks "
             "num_chars region_cols region_rows num_objects num_rings num_decor").split()
SEC_NAMES = ("palette chartex blocks layer_a layer_b coll_height coll_width coll_angle coll_attr split "
             "objects obj_region rings decor sections extra0 extra1").split()


def read_level(stage_dir: Path) -> dict:
    raw = (stage_dir / "level.bin").read_bytes()
    vals = struct.unpack_from(LVL_HDR, raw, 0)
    h = dict(zip(LVL_NAMES, vals))
    if h["magic"] != 0x4C564C52:
        raise ValueError(f"{stage_dir}/level.bin: not RLVL")
    base = struct.calcsize(LVL_HDR)
    secs = []
    for i in range(16):
        off, size = struct.unpack_from("<II", raw, base + 8 * i)
        secs.append({"off": off, "size": size})
    h["sections"] = dict(zip(SEC_NAMES, secs))
    h["bytes"] = len(raw)
    h["layer_a_words"] = h["width_blocks"] * h["height_blocks"]
    h["layer_b_words"] = secs[4]["size"] // 2
    return h


def read_blocktex(stage_dir: Path) -> dict | None:
    p = stage_dir / "blocktex.bin"
    if not p.exists():
        return None
    bt = p.read_bytes()
    magic, ver, fmt, page, bpr, npg, nblk, poff = struct.unpack_from("<IHHHHHHI", bt, 0)
    return {"magic": magic, "format": fmt, "page": page, "blocks_per_row": bpr,
            "num_pages": npg, "num_blocks": nblk, "used_bytes": nblk * 128,
            "bytes": len(bt)}


def read_bg(stage_dir: Path) -> dict | None:
    p = stage_dir / "bg.bin"
    if not p.exists():
        return None
    b = p.read_bytes()
    magic, ver, stype, w, h, tw, th, npal, r0, poff, toff = struct.unpack_from("<IHHHHHHHHII", b, 0)
    return {"magic": magic, "src_type": stype, "width": w, "height": h,
            "tex_w": tw, "tex_h": th, "num_palettes": npal,
            "texture_bytes": tw * th, "bytes": len(b)}


# ---------------------------------------------------------------- sprite atlases
@dataclass
class Page:
    w: int
    h: int
    pal4: bool = False
    pixels: int = 0
    pals: list = field(default_factory=list)      # palette ids this page's images use


def read_atlas(d: Path) -> list[Page] | None:
    fb = d / "frames.bin"
    if not fb.exists():
        return None
    b = fb.read_bytes()
    magic, npages, nimg, nanim, _, _ = struct.unpack_from("<HHHHHH", b, 4)
    pages = [Page(*struct.unpack_from("<HH", b, 16 + 4 * i)) for i in range(npages)]
    img_page = [b[16 + 4 * npages + 16 * i] for i in range(nimg)]
    pal = d / "palettes.bin"
    if pal.exists():
        pb = pal.read_bytes()
        _, np_, ni, na, npal, _ = struct.unpack_from("<HHHHHH", pb, 4)
        pal4 = [pb[16 + i] == 1 and (d / f"atlas{i}.pt4").exists() for i in range(np_)]
        for i, pg in enumerate(pages):
            pg.pal4 = pal4[i] if i < len(pal4) else False
        o = 16 + (np_ + 3) // 4 * 4
        img_pal = struct.unpack_from("<%dH" % ni, pb, o + 34 * npal) if ni else ()
        for page, pid in zip(img_page, img_pal):
            if pid != 0xFFFF and page < len(pages):
                pages[page].pals.append(pid)
    for i, pg in enumerate(pages):
        pg.pixels = pg.w * pg.h
    return pages


def atlas_dirs(root: Path = BUILD) -> list[Path]:
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        if "frames.bin" in filenames:
            out.append(Path(dirpath))
            dirnames[:] = []
    return sorted(out)


# ---------------------------------------------------------------- .dcm textures
def _dcm_module():
    spec = importlib.util.spec_from_file_location("dc_dcm", ROOT / "tools/dreamcast/models/dcm.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def read_dcm(path: Path, pixels: bool = False) -> dict:
    dcm = _dcm_module()
    m = dcm.load(str(path))
    # dcm_strip_t: count = vertices of that one PVR primitive, ds_prim 0/2 = triangle, 1/3 = quad
    tris = quads = 0
    for first, n, kind in m.strips:
        if kind in (0, 2):
            tris += 1
        else:
            quads += 1
    tex = [{"w": t["w"], "h": t["h"], "format": t["format"]} for t in m.textures]
    if pixels:
        for d, t in zip(tex, m.textures):
            d["rgba"] = t["rgba"]
    return {"name": m.name, "joints": len(m.joints), "verts": len(m.vtx),
            "tris": tris, "quads": quads, "textures": tex, "bytes": len(m.data)}


def _strip_kind(m):
    """the strip table's third word is the primitive kind (tri/quad) in the DS export."""
    pass


# ---------------------------------------------------------------- PS1 geometry
def ps1_words(w_texels: int, h_texels: int, bpp: int) -> tuple[int, int]:
    """(words per row, rows) a texture occupies in PS1 VRAM; rows are 1 word tall."""
    return (max(1, (w_texels * bpp + 15) // 16), h_texels)


def ps1_bytes(w_texels: int, h_texels: int, bpp: int) -> int:
    w, h = ps1_words(w_texels, h_texels, bpp)
    return w * h * 2


def manifest_load(name: str) -> dict:
    p = BUILD / name
    return json.loads(p.read_text()) if p.exists() else {}


def boss_assets() -> dict[str, list[dict]]:
    """stage -> the .dcm models (and their textures) the stage's boss loads."""
    out: dict[str, list[dict]] = {}
    p = BUILD / "boss" / "assets.txt"
    if not p.exists():
        return out
    for line in p.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        stage, rel = line.split(None, 1)
        if rel.endswith(".dcm"):
            out.setdefault(stage, []).append({"path": rel, "dcm": read_dcm(BUILD / rel)})
    return out

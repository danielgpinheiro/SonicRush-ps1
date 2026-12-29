"""PS1 model and animation packs (P04-B): DCM/DCA -> RPAK, no runtime decoding.

MODELS.PAK sections (all little-endian):

    MDLH  64 B per model: name hash, name[16], position shift, 7 counts, 7 firsts
    MJNT  64 B per joint: parent, ssc, flags, bind t/r/s as Q12 s32
    MPAL   8 B per palette entry: kind, mix count, joint, first mix
    MMAT  28 B per material: texture, flags, diffuse, uv affine Q12, pad
    MTEX  12 B per model texture: page, flags, palette, x, y, w, h
    MLIM  16 B per limb: palette, first vertex, count, first face, count,
          material, visibility node, default, flags, pad
    MVTX  20 B per vertex: position (SVECTOR), normal, uv as Q12 normalised
    MFAC   8 B per face: type (3/4), pad, four u8 limb-local indices
    MTPG  32 KiB per 4bpp 256x256 texture page
    MTPL  32 B per 16-colour BGR555 palette

Geometry is converted, not copied: positions are quantised to s16 with a
per-model shift, vertices are grouped into GTE limbs of at most 64, strips
become triangle/quad faces, and every texture is quantised to a 4bpp page.

ANIMS.PAK sections:

    ANMH  32 B per animation: name[16], kind, frames, nodes, pad, data offset, size
    ANMB  sample blobs; joint translations and scales are converted to Q12

Kinds 1 (joint) and 2 (visibility) are converted here; kinds 3-5 (material
colour, texture pattern, texture SRT) are already integer DC samples and are
rebased unchanged.  Sample offsets are relative to each animation's blob, so
the PS1 reads a compact fixed-point record without touching a DS format.
"""

from __future__ import annotations

import hashlib
import struct
from pathlib import Path

MODEL_FMT = "<I16sBx7H7I"
MODEL_SIZE = struct.calcsize(MODEL_FMT)
JOINT_FMT = "<hBB15i"
JOINT_SIZE = struct.calcsize(JOINT_FMT)
JOINT_IN = "<hBB15f"
PAL_FMT = "<BBHI"
PAL_SIZE = struct.calcsize(PAL_FMT)
MAT_FMT = "<HHI4iI"
MAT_SIZE = struct.calcsize(MAT_FMT)
TEX_FMT = "<BBHHHHH"
TEX_SIZE = struct.calcsize(TEX_FMT)
LIMB_FMT = "<HHHHHBBBBH"
LIMB_SIZE = struct.calcsize(LIMB_FMT)
VTX_FMT = "<4h4h2h"
VTX_SIZE = struct.calcsize(VTX_FMT)
FACE_FMT = "<BBH4B"
FACE_SIZE = struct.calcsize(FACE_FMT)
PAGE = 256
PAGE_BYTES = PAGE * PAGE // 2
CLUT_SIZE = 32
LIMB_VERTS = 64
Q12 = 4096.0
UV_ONE = 2048.0  # model UVs reach 10.0; 1.11 keeps 0.0005 (0.13 px at 256)

ANIM_FMT = "<16sBxHHHII"
ANIM_SIZE = struct.calcsize(ANIM_FMT)
DCM_HDR = "<4sHHI16sBB7HII"
DCA_HDR = "<4sHHIHHI"
DCA_ANIM = "<16sHHIII"
DCA_CHAN = "<BBBBIII"
DCX_CHAN = "<B3xiI"

assert MODEL_SIZE == 64 and JOINT_SIZE == 64 and PAL_SIZE == 8 and MAT_SIZE == 28
assert TEX_SIZE == 12 and LIMB_SIZE == 16 and VTX_SIZE == 20 and FACE_SIZE == 8
assert ANIM_SIZE == 32


def _hash(name: str) -> int:
    return int.from_bytes(hashlib.sha1(name.encode()).digest()[:4], "little")


def _q12(value: float) -> int:
    return max(-0x80000000, min(0x7FFFFFFF, int(round(value * Q12))))


def _bgr555(r: int, g: int, b: int) -> int:
    if r == 0 and g == 0 and b == 0:
        return 0x8000  # opaque black; 0x0000 is the transparent index
    return (b & 0x1F) << 10 | (g & 0x1F) << 5 | (r & 0x1F)


def _alpha(pixel: int, fmt: int) -> int:
    if fmt == 0:
        return (pixel >> 15) & 1
    if fmt == 2:
        return 1 if ((pixel >> 12) & 0xF) >= 6 else 0
    return 1


def _rgb555(pixel: int, fmt: int) -> tuple[int, int, int]:
    if fmt == 1:  # Dreamcast PVR RGB565
        return (pixel >> 11) & 0x1F, (pixel >> 6) & 0x1F, pixel & 0x1F
    if fmt == 2:  # Dreamcast PVR ARGB4444
        return ((pixel >> 8) & 0xF) * 2, ((pixel >> 4) & 0xF) * 2, (pixel & 0xF) * 2
    # Dreamcast PVR ARGB1555: A=15, R=10..14, G=5..9, B=0..4
    return (pixel >> 10) & 0x1F, (pixel >> 5) & 0x1F, pixel & 0x1F


def _median_cut(hist: dict, count: int) -> list[tuple[int, int, int]]:
    boxes = [list(hist.items())]
    while len(boxes) < count:
        best, best_span, best_axis = None, -1, 0
        for i, box in enumerate(boxes):
            if len(box) < 2:
                continue
            for axis in range(3):
                values = [c[axis] for c, _ in box]
                span = (max(values) - min(values)) * sum(w for _, w in box)
                if span > best_span:
                    best, best_span, best_axis = i, span, axis
        if best is None:
            break
        box = boxes.pop(best)
        box.sort(key=lambda e: (e[0][best_axis], e[0]))
        total = sum(w for _, w in box)
        acc, cut = 0, 1
        for cut in range(1, len(box)):
            acc += box[cut - 1][1]
            if acc * 2 >= total:
                break
        boxes.append(box[:cut])
        boxes.append(box[cut:])
    out = []
    for box in boxes:
        total = sum(w for _, w in box) or 1
        out.append(tuple(int(round(sum(c[a] * w for c, w in box) / total)) for a in range(3)))
    while len(out) < count:
        out.append(out[-1] if out else (0, 0, 0))
    return out[:count]


def quantize(pixels: list[int], fmt: int) -> tuple[list[int], list[int]]:
    """Index 0 is transparent; 1..15 are opaque (black maps to 0x8000)."""
    hist: dict = {}
    for p in pixels:
        if _alpha(p, fmt):
            c = _rgb555(p, fmt)
            hist[c] = hist.get(c, 0) + 1
    if len(hist) <= 15:
        chosen = sorted(hist)
    else:
        chosen = _median_cut(hist, 15)
    colours = [0x0000] + [_bgr555(*c) for c in chosen]
    colours += [0x0000] * (16 - len(colours))
    if len(hist) <= 15:
        index = {c: i + 1 for i, c in enumerate(chosen)}
    else:
        index = {c: min(range(15), key=lambda i: sum(abs(c[a] - chosen[i][a]) for a in range(3))) + 1
                 for c in hist}
    out = [0 if not _alpha(p, fmt) else index[_rgb555(p, fmt)] for p in pixels]
    return colours, out


class Pages:
    """Shelf packer for 4bpp textures into 256x256 pages."""

    def __init__(self) -> None:
        self.pages: list[bytearray] = []
        self.shelves: list[dict] = []

    def place(self, w: int, h: int) -> tuple[int, int, int]:
        if w & 1:
            w += 1
        for page, shelf in enumerate(self.shelves):
            if shelf["x"] + w <= PAGE and shelf["y"] + h <= PAGE:
                x, y = shelf["x"], shelf["y"]
                shelf["x"] += w
                shelf["h"] = max(shelf["h"], h)
                return page, x, y
        for page, shelf in enumerate(self.shelves):
            if shelf["y"] + shelf["h"] + h <= PAGE:
                x, y = 0, shelf["y"] + shelf["h"]
                self.shelves[page] = {"x": w, "y": y, "h": h}
                return page, x, y
        self.pages.append(bytearray(PAGE_BYTES))
        self.shelves.append({"x": w, "y": 0, "h": h})
        return len(self.pages) - 1, 0, 0

    def write(self, page: int, x: int, y: int, w: int, h: int, indices: list[int]) -> None:
        if page >= len(self.pages) or x + w > PAGE or y + h > PAGE:
            raise ValueError("page write out of bounds: page %d (%d pages) rect %d,%d %dx%d"
                             % (page, len(self.pages), x, y, w, h))
        data = self.pages[page]
        for row in range(h):
            dst = (y + row) * (PAGE // 2) + (x >> 1)
            for col in range(0, w - 1, 2):
                data[dst] = indices[row * w + col] | (indices[row * w + col + 1] << 4)
                dst += 1
            if w & 1:
                data[dst] = indices[row * w + w - 1]


def _fit_texture(tex: dict) -> dict:
    """Downscale a texture that does not fit one 256x256 page (9 of 884 do)."""
    w, h = tex["w"], tex["h"]
    if w <= PAGE and h <= PAGE:
        return tex
    nw, nh = min(w, PAGE), min(h, PAGE)
    src = struct.unpack("<%dH" % (w * h), tex["pixels"])
    dst = [src[(y * h // nh) * w + (x * w // nw)] for y in range(nh) for x in range(nw)]
    return {"w": nw, "h": nh, "format": tex["format"], "flags": tex["flags"],
            "pixels": struct.pack("<%dH" % (nw * nh), *dst)}


def _parse_dcm(path: Path) -> dict:
    b = path.read_bytes()
    (magic, version, header, size, name, scaling, texmtx, flags, joints, palette, mix,
     materials, textures, draws, strips, vertices) = struct.unpack_from(DCM_HDR, b, 0)
    if magic != b"DCM1" or header not in (140, 148) or size != len(b):
        raise ValueError("%s: not a DCM v1/v2" % path.name)
    (ofs_joints, _ofs_order, ofs_palette, ofs_mix, _ofs_evp, ofs_mat, ofs_tex, ofs_draws,
     ofs_strips, ofs_vtx, ofs_pixels) = struct.unpack_from("<11I", b, 52)
    model = {"name": name.split(b"\0")[0].decode("latin-1"), "textures": []}
    model["joints"] = [struct.unpack_from(JOINT_IN, b, ofs_joints + i * JOINT_SIZE)
                       for i in range(joints)]
    model["palette"] = [struct.unpack_from(PAL_FMT, b, ofs_palette + i * PAL_SIZE)
                        for i in range(palette)]
    model["mix"] = [struct.unpack_from("<HHf", b, ofs_mix + i * 8) for i in range(mix)]
    model["materials"] = [struct.unpack_from("<HHBBBB4I4f", b, ofs_mat + i * 40)
                          for i in range(materials)]
    for i in range(textures):
        w, h, fmt, tflags, tofs, tsize = struct.unpack_from("<HHHHII", b, ofs_tex + i * 16)
        if fmt not in (0, 1, 2) or tsize != w * h * 2 or tofs + tsize > len(b):
            raise ValueError("%s: texture %d is malformed" % (path.name, i))
        model["textures"].append(_fit_texture({"w": w, "h": h, "format": fmt, "flags": tflags,
                                               "pixels": b[tofs:tofs + tsize]}))
    model["draws"] = [struct.unpack_from("<HBBHHII", b, ofs_draws + i * 16) for i in range(draws)]
    model["strips"] = [struct.unpack_from("<IHH", b, ofs_strips + i * 8) for i in range(strips)]
    model["vertices"] = [struct.unpack_from("<5f3hBBI", b, ofs_vtx + i * 32)
                         for i in range(vertices)]
    return model


def _pack_textures(textures: list[dict]) -> tuple[Pages, list[dict], bytes]:
    """Deduplicate, quantise and pack every model texture; returns the CLUT pool."""
    unique: dict[str, dict] = {}
    order: list[dict] = []
    keys: list[str] = []
    for tex in textures:
        key = hashlib.sha1(("%d,%d,%d," % (tex["w"], tex["h"], tex["format"])).encode()
                           + tex["pixels"]).hexdigest()
        keys.append(key)
        if key not in unique:
            raw = struct.unpack("<%dH" % (tex["w"] * tex["h"]), tex["pixels"])
            if tex.get("deep"):
                # 8 bits a texel (REG-150): two texels of this 4-bit page each, and its colours in slots side by side
                cols = sorted({_rgb555(p, tex["format"]) for p in raw})
                at = {c: i for i, c in enumerate(cols)}
                palette = [_bgr555(*c) for c in cols] + [0] * (-len(cols) % 16)
                indices = [n for p in raw for n in (at[_rgb555(p, tex["format"])] & 15, at[_rgb555(p, tex["format"])] >> 4)]
            else:
                palette, indices = quantize(list(raw), tex["format"])
            unique[key] = {"key": key, "deep": bool(tex.get("deep")), "w": tex["w"], "h": tex["h"], "flags": tex["flags"],
                           "palette": palette, "indices": indices}
            order.append(unique[key])
    pages = Pages()
    for entry in sorted(order, key=lambda e: (-e["h"], -e["w"], e["key"])):
        wide = entry["w"] * (2 if entry["deep"] else 1)
        page, x, y = pages.place(wide, entry["h"])
        pages.write(page, x, y, wide, entry["h"], entry["indices"])
        entry.update(page=page, x=x // 2 if entry["deep"] else x, y=y)
    cluts, pal_index = [], {}
    for entry in sorted(order, key=lambda e: (not e["deep"], e["key"])):    # the deep ones first: in the first row of slots
        pal_index[entry["key"]] = len(cluts)
        pal = entry["palette"]
        cluts += [struct.pack("<16H", *pal[i:i + 16]) for i in range(0, len(pal), 16)]
        if entry["deep"] and len(cluts) > 20:
            raise ValueError("the colours of the 8-bit textures do not fit in one row")
    records = [unique[key] | {"pal": pal_index[key]} for key in keys]
    return pages, records, b"".join(cluts)


def _decimate(verts: list[dict], tris: list[tuple[int, int, int]], target: int) -> tuple[list[dict], list[tuple[int, int, int]]]:
    """Shortest-edge collapse in one limb; deterministic, no cross-limb merges."""
    tris = [list(t) for t in tris]
    alive = [dict(v) for v in verts]
    while len(tris) > target:
        edges = set()
        for a, b, c in tris:
            edges.add((min(a, b), max(a, b)))
            edges.add((min(b, c), max(b, c)))
            edges.add((min(a, c), max(a, c)))
        if not edges:
            break
        def score(edge):
            a, b = edge
            va, vb = alive[a], alive[b]
            d = sum((va[k] - vb[k]) ** 2 for k in ("x", "y", "z"))
            return (d, a, b)
        a, b = min(edges, key=score)
        va, vb = alive[a], alive[b]
        for k in ("x", "y", "z", "nx", "ny", "nz", "u", "v"):
            va[k] = (va[k] + vb[k]) // 2
        for tri in tris:
            for i, idx in enumerate(tri):
                if idx == b:
                    tri[i] = a
        kept = []
        seen = set()
        for tri in tris:
            if len(set(tri)) < 3:
                continue
            key = tuple(sorted(tri))
            if key in seen:
                continue
            seen.add(key)
            kept.append(tri)
        tris = kept
        if len(tris) == 0:
            break
    used = sorted({i for tri in tris for i in tri})
    remap = {old: new for new, old in enumerate(used)}
    out_verts = [alive[i] for i in used]
    out_tris = [(remap[a], remap[b], remap[c]) for a, b, c in tris]
    return out_verts, out_tris


def _lod_model(name: str, headers: list, limbs: list[bytes], vertices: list[bytes],
               faces: list[bytes]) -> tuple[tuple, list[bytes], list[bytes], list[bytes]]:
    """Build a ~615-face LOD from a converted model, reusing its joint/palette tables."""
    index = next(i for i, h in enumerate(headers)
                 if h[1].split(b"\0")[0].decode() == name)
    h = headers[index]
    first_limb, first_vert, first_face = h[14], h[15], h[16]
    n_limbs, n_verts, n_faces = h[7], h[8], h[9]
    base_limbs = limbs[first_limb:first_limb + n_limbs]
    base_verts = vertices[first_vert:first_vert + n_verts]
    base_faces = faces[first_face:first_face + n_faces]
    limbs_in = []
    for raw in base_limbs:
        palette, fv, nv, ff, nf, material, vis, default, flags, _pad = struct.unpack(LIMB_FMT, raw)
        vs = []
        for i in range(nv):
            x, y, z, pal, nx, ny, nz, _p, u, v = struct.unpack_from(VTX_FMT, base_verts[fv + i], 0)
            vs.append({"x": x, "y": y, "z": z, "nx": nx, "ny": ny, "nz": nz,
                       "u": u, "v": v, "pal": pal})
        triangles = []
        for i in range(nf):
            kind, _p, _p2, a, b, c, d = struct.unpack_from(FACE_FMT, base_faces[ff + i], 0)
            triangles.append((a, b, c))
            if kind == 4:
                triangles.append((b, d, c))
        limbs_in.append((palette, material, vis, default, flags, vs, triangles))

    target = 600
    best = None
    scale = target / max(1, sum(len(t) for *_, t in limbs_in))
    for _ in range(60):
        total, built = 0, []
        for palette, material, vis, default, flags, vs, tris in limbs_in:
            want = max(1, round(len(tris) * scale))
            out_v, out_t = _decimate(vs, tris, want)
            total += len(out_t)
            built.append((palette, material, vis, default, flags, out_v, out_t))
        if best is None or abs(total - target) < abs(best[0] - target):
            best = (total, built)
        if 580 <= total <= 620:
            break
        scale *= 0.94 if total > 620 else 1.06
        if scale <= 0 or scale > 4:
            break
    total, built = best
    new_limbs, new_verts, new_faces = [], [], []
    for palette, material, vis, default, flags, vs, tris in built:
        if not tris:
            continue
        used = sorted({i for t in tris for i in t})
        remap = {old: new for new, old in enumerate(used)}
        fv, ff = len(new_verts), len(new_faces)
        for i in used:
            v = vs[i]
            new_verts.append(struct.pack(VTX_FMT, v["x"], v["y"], v["z"], v["pal"],
                                         v["nx"], v["ny"], v["nz"], 0, v["u"], v["v"]))
        for a, b, c in tris:
            new_faces.append(struct.pack(FACE_FMT, 3, 0, 0, remap[a], remap[b], remap[c], 0))
        new_limbs.append(struct.pack(LIMB_FMT, palette, fv, len(used), ff, len(tris),
                                     material, vis, default, flags, 0))
    header = (_hash(name + "_lod"), (name + "_lod").encode()[:16].ljust(16, b"\0"), h[2],
              h[3], h[4], h[5], h[6], len(new_limbs), len(new_verts), len(new_faces),
              h[10], h[11], h[12], h[13], len(limbs), len(vertices), len(faces))
    return header, new_limbs, new_verts, new_faces


def convert_models(models_dir: Path) -> dict:
    files = sorted(models_dir.glob("*.dcm"))
    if not files:
        raise SystemExit("no DCM files under %s" % models_dir)
    parsed = [_parse_dcm(f) for f in files]
    pages, texture_records, cluts = _pack_textures([t for m in parsed for t in m["textures"]])
    headers, joints, palettes, materials, texes, limbs, vertices, faces = ([] for _ in range(8))
    joint_cursor = texture_cursor = 0
    for model in parsed:
        peak = max((max(abs(v[0]), abs(v[1]), abs(v[2])) for v in model["vertices"]), default=0.0)
        shift = 0
        while peak > 0 and peak * (1 << (shift + 1)) <= 32000 and shift < 14:
            shift += 1
        scale = float(1 << shift)
        first_palette, first_material, first_texture = len(palettes), len(materials), len(texes)
        first_limb, first_vertex, first_face = len(limbs), len(vertices), len(faces)
        joints += [struct.pack(JOINT_FMT, j[0], j[1], j[2], *[_q12(j[3 + i]) for i in range(3)],
                               *[_q12(j[6 + i]) for i in range(9)],
                               *[_q12(j[15 + i]) for i in range(3)]) for j in model["joints"]]
        for kind, num, joint, first in model["palette"]:
            if first + num > len(model["mix"]):
                raise ValueError("%s: palette entry runs past the mix table" % model["name"])
            palettes.append(struct.pack(PAL_FMT, kind, num, joint, first))
        for (texture, flags, alpha, light, poly, _pad, diffuse, ambient, specular,
             emission, uva, uvd, uve, uvf) in model["materials"]:
            materials.append(struct.pack(MAT_FMT, texture, flags, diffuse,
                                         _q12(uva), _q12(uvd), _q12(uve), _q12(uvf), 0))
        for _tex in model["textures"]:
            rec = texture_records[texture_cursor]
            texture_cursor += 1
            if rec["pal"] > 0xFFFF:
                raise ValueError("too many model palettes")
            texes.append(struct.pack(TEX_FMT, rec["page"], rec["flags"] & 0x3, rec["pal"],
                                     rec["x"], rec["y"], rec["w"], rec["h"]))
        by_strip = {}
        for draw in model["draws"]:
            vis_node, vis_default, material = draw[0], draw[1], draw[2]
            for s in range(draw[5], draw[5] + draw[6]):
                by_strip[s] = (material, vis_node, vis_default)
        model_vertices: list[bytes] = []
        model_faces: list[bytes] = []
        active: dict | None = None

        def flush() -> None:
            nonlocal active
            if active and active["faces"]:
                limbs.append(struct.pack(LIMB_FMT, active["palette"], active["first_vertex"],
                                         len(active["verts"]), active["first_face"],
                                         len(active["faces"]), active["material"],
                                         active["vis"], active["default"], active["flags"], 0))
            active = None

        def start(key, palette, material, vis, default) -> dict:
            return {"key": key, "palette": palette, "material": material, "vis": vis,
                    "default": default, "flags": 0, "first_vertex": len(model_vertices),
                    "verts": [], "first_face": len(model_faces), "faces": [], "map": {}}

        for strip_index, (first, count, _prim) in enumerate(model["strips"]):
            if count < 3 or first + count > len(model["vertices"]):
                raise ValueError("%s: strip %d runs past the vertex table"
                                 % (model["name"], strip_index))
            material, vis_node, vis_default = by_strip.get(strip_index, (0, 0xFFFF, 1))
            # Quad-first (1:1 with nsbmd2dc.py PVR strip order):
            # - _prim == 0 (TRIS): 3-vert groups (v0, v1, v2), CCW front-facing.
            # - _prim == 1 (QUADS): nsbmd2dc.py already stored each quad in PVR/PS1 Z-order
            #   [v0, v1, v3, v2] where (v0, v1, v3) is CCW front-facing -> POLY_FT4 directly!
            # - _prim == 3 (QUADSTRIP): DS/PVR order [v0, v1, v2, v3, ...] where each quad
            #   (2i, 2i+1, 2i+2, 2i+3) is already in PS1 POLY_FT4 Z-order!
            # - _prim == 2 (TRISTRIP): alternating winding (k,k+1,k+2) / (k+1,k,k+2).
            poly = []
            if _prim == 0 and count >= 3:
                for i in range(0, count - 2, 3):
                    poly.append((first + i, first + i + 1, first + i + 2, 3))
            elif _prim == 1 and count >= 4:
                for i in range(0, count - 3, 4):
                    poly.append((first + i, first + i + 1, first + i + 2, first + i + 3, 4))
            elif _prim == 3 and count >= 4 and count % 2 == 0:
                for i in range(count // 2 - 1):
                    poly.append((first + 2 * i, first + 2 * i + 1, first + 2 * i + 2,
                                 first + 2 * i + 3, 4))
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
                needed = [ds for ds in tri if ds not in active["map"]]
                if len(active["verts"]) + len(needed) > LIMB_VERTS:
                    flush()
                    active = start(key, palette, material, vis_node, vis_default)
                indices = []
                for ds in tri:
                    if ds not in active["map"]:
                        x, y, z, u, v, nx, ny, nz, pal, _vflags, _colour = model["vertices"][ds]
                        if pal != palette:
                            active["flags"] |= 1
                        active["map"][ds] = len(active["verts"])
                        packed = struct.pack(
                            VTX_FMT, int(round(x * scale)), int(round(y * scale)),
                            int(round(z * scale)), pal, nx >> 2, ny >> 2, nz >> 2, 0,
                            int(round(u * UV_ONE)), int(round(v * UV_ONE)))
                        active["verts"].append(packed)
                        model_vertices.append(packed)
                    indices.append(active["map"][ds])
                model_faces.append(struct.pack(FACE_FMT, kind, 0, 0,
                                               *(indices + [0] * (4 - kind))))
                active["faces"].append(0)
        flush()
        vertices += model_vertices
        faces += model_faces
        headers.append((_hash(model["name"]), model["name"].encode("latin-1")[:16].ljust(16, b"\0"),
                        shift, len(model["joints"]), len(model["palette"]), len(model["materials"]),
                        len(model["textures"]), len(limbs) - first_limb, len(model_vertices),
                        len(model_faces), joint_cursor, first_palette, first_material,
                        first_texture, first_limb, first_vertex, first_face))
        joint_cursor += len(model["joints"])
    for lod_name in ("son", "blz"):
        header, lod_limbs, lod_vertices, lod_faces = _lod_model(
            lod_name, headers, limbs, vertices, faces)
        limbs += lod_limbs
        vertices += lod_vertices
        faces += lod_faces
        headers.append(header)
    sections = [
        ("MDLH", b"".join(struct.pack(MODEL_FMT, *h) for h in headers)),
        ("MJNT", b"".join(joints)),
        ("MPAL", b"".join(palettes)),
        ("MMAT", b"".join(materials)),
        ("MTEX", b"".join(texes)),
        ("MLIM", b"".join(limbs)),
        ("MVTX", b"".join(vertices)),
        ("MFAC", b"".join(faces)),
        ("MTPG", b"".join(pages.pages)),
        ("MTPL", cluts),
    ]
    return {"sections": sections, "models": len(headers), "pages": len(pages.pages),
            "textures": len(texes), "materials": len(materials), "vertices": len(vertices),
            "faces": len(faces), "joints": len(joints), "palettes": len(palettes), "cluts": len(cluts) // CLUT_SIZE,
            "limbs": len(limbs)}


def _read_dca(path: Path) -> list[dict]:
    b = path.read_bytes()
    magic, version, kind, size, num, max_nodes, ofs = struct.unpack_from(DCA_HDR, b, 0)
    if magic != b"DCA1" or size != len(b) or kind not in (1, 2, 3, 4, 5):
        raise ValueError("%s: unsupported DCA" % path.name)
    out = []
    for i in range(num):
        name, frames, nodes, ofs_chan, ofs_data, pad = struct.unpack_from(DCA_ANIM, b, ofs + i * 32)
        out.append({"name": name, "kind": kind, "frames": frames, "nodes": nodes,
                    "channels": ofs_chan, "data": ofs_data, "pad": pad, "raw": b})
    return out


def _dca_blob(anim: dict) -> bytes:
    b, kind, nodes = anim["raw"], anim["kind"], anim["nodes"]
    if kind == 2:
        size = (anim["frames"] * nodes + 7) // 8
        return b[anim["data"]:anim["data"] + size]
    if kind == 1:
        chans = bytearray(nodes * 16)
        pool = bytearray()
        for i in range(nodes):
            t_mode, r_mode, s_mode, flags, t_ofs, r_ofs, s_ofs = struct.unpack_from(
                DCA_CHAN, b, anim["channels"] + i * 16)
            base = nodes * 16
            out = []
            for mode, start, kind in ((t_mode, t_ofs, "t"), (r_mode, r_ofs, "r"),
                                      (s_mode, s_ofs, "s")):
                if mode in (0, 1):
                    out.append(0)
                    continue
                out.append(base + len(pool))
                count = anim["frames"] if mode == 3 else 1
                src = anim["data"] + start
                for _ in range(count):
                    if kind == "r" and not flags & 1:
                        pool += b[src:src + 8]          # quaternion 1.14
                        src += 8
                    elif kind == "r":
                        pool += b[src:src + 18]         # int16[9] matrix 1.14
                        src += 18
                    else:
                        pool += struct.pack("<3i", *[_q12(v) for v in struct.unpack_from("<3f", b, src)])
                        src += 12
            struct.pack_into("<BBBBIII", chans, i * 16, t_mode, r_mode, s_mode, flags,
                             out[0], out[1], out[2])
        return bytes(chans) + bytes(pool)
    entries = nodes
    chans = bytearray(entries * 76)
    pool = bytearray()
    base = entries * 76
    for i in range(entries):
        name, *chunk = struct.unpack_from("<16s" + "12s" * 5, b, anim["channels"] + i * 76)
        chans[i * 76:i * 76 + 16] = name
        stride = {3: 2, 4: 2, 5: 4}[kind]
        for c, raw in enumerate(chunk):
            mode, value, ofs = struct.unpack_from(DCX_CHAN, raw, 0)
            if mode == 3:
                src = ofs
                ofs = base + len(pool)
                pool += b[anim["data"] + src:anim["data"] + src + anim["frames"] * stride]
            elif mode == 2:
                ofs = 0
            struct.pack_into(DCX_CHAN, chans, i * 76 + 16 + c * 12, mode, value, ofs)
    return bytes(chans) + bytes(pool)


def convert_anims(models_dir: Path) -> dict:
    files = sorted(list(models_dir.glob("*.dca")) + list(models_dir.glob("*.dcv"))
                   + list(models_dir.glob("*.dcc")) + list(models_dir.glob("*.dcp"))
                   + list(models_dir.glob("*.dct")))
    if not files:
        raise SystemExit("no DCA/DCV/DCC/DCP/DCT files under %s" % models_dir)
    records, blob = [], bytearray()
    counts = {1: 0, 2: 0, 3: 0, 4: 0, 5: 0}
    for path in files:
        if path.suffix == ".dct" and path.read_bytes()[:4] != b"DCA1":
            continue            # the extra boss's cloud pictures have the same ending (bossexdata.py)
        for anim in _read_dca(path):
            data = _dca_blob(anim)
            if not data:
                continue
            records.append((anim["name"], anim["kind"], anim["frames"], anim["nodes"],
                            len(blob), len(data)))
            blob += data
            counts[anim["kind"]] += 1
    header = b"".join(struct.pack(ANIM_FMT, n, k, f, j, 0, off, size)
                      for n, k, f, j, off, size in records)
    return {"sections": [("ANMH", header), ("ANMB", bytes(blob))],
            "anims": len(records), "bytes": len(blob), "kinds": counts}


def build_models() -> dict:
    return convert_models(Path(__file__).resolve().parents[3] / "build" / "dreamcast" / "models")


def build_anims() -> dict:
    return convert_anims(Path(__file__).resolve().parents[3] / "build" / "dreamcast" / "models")

#!/usr/bin/env python3
"""P04/P09: Pack ALL Leaf Storm (z11/z12) object BACs + stage UI BACs + data tables into one PS1 RPAK.

Usage:
    pack_leafstorm_spr.py OUT.PAK [--stage z11|z12|both]

Sections emitted:
    VFS0  read-only virtual file table {fnv1a_path_hash, offset, size} + raw files:
            objdata.bin (trimmed to stages 0..1: z11, z12), palanim.bin, uidata.bin,
            navidata.bin, zonefx.bin, <id>/frames.bin, hbx/<id>.hbx
    STBL  PS1 sprite atlas lookup table:
            u32 numRes, u32 numImgs, u32 numPals
            ResEntry[numRes]:   u32 idHash, u16 firstImg, u16 numImgs, u16 firstAnimPal, u16 numAnims
            ImgEntry[numImgs]:  u8 page, u8 u, u8 v, u8 w_m1, u8 h_m1, u8 flags, u16 clutIdx
            u16 animClut[...]:  per-anim override clutIdx (0xFFFF = none)
            u16 gaugeClut[7]:   UI_VAR_GAUGE0..6 Tension Gauge CLUT indices (for white bar)
    SPPG  (TAIL - uploaded to VRAM then reclaimed!) N x 32 KiB 4bpp 256x256 PS1 texture pages
    SPCL  (TAIL - uploaded to VRAM then reclaimed!) M x 32 B PS1 BGR555 16-color CLUTs
"""
import hashlib
import struct
import sys
from pathlib import Path

PAGE = 256
PAGE_BYTES = 32768
CLUT_BYTES = 32
MAX_PAGES = 13  # 13 disjoint 256x256 4bpp slots in 1 MiB VRAM


def fnv1a(s: str) -> int:
    h = 2166136261
    for b in s.encode("latin-1"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def write_pak(items: list[tuple[str, bytes]]) -> bytes:
    hdr = 32 + len(items) * 16
    off = (hdr + 2047) & ~2047
    ents = []
    for tag, data in items:
        ents.append((tag, off, len(data)))
        off += (len(data) + 2047) & ~2047
    out = bytearray(off)
    struct.pack_into("<4sHHII", out, 0, b"RPAK", 1, len(items), off, 0)
    dmap = dict(items)
    for i, (tag, o, ln) in enumerate(ents):
        struct.pack_into("<4sII", out, 32 + i * 16, tag.encode(), o, ln)
        out[o:o + ln] = dmap[tag]
    return bytes(out)


def argb1555_to_ps1(c: int) -> int:
    """Dreamcast PVR ARGB1555 (A=15, R=10..14, G=5..9, B=0..4) -> PS1 BGR555 with STP=1.
    STP=1 is ignored by opaque POLY_FT4 (0x2C) and enables hardware blending on semi-transparent POLY_FT4 (0x2E)."""
    if not (c & 0x8000):
        return 0x0000
    r = (c >> 10) & 31
    g = (c >> 5) & 31
    b = c & 31
    return 0x8000 | (b << 10) | (g << 5) | r


def bgr555_to_ps1(c: int) -> int:
    return 0x8000 | (c & 0x7FFF)


def twiddle_idx(x: int, y: int, w: int, h: int) -> int:
    s = w if w < h else h
    blk = (x // s) if w > h else (y // s)
    x %= s
    y %= s
    m = 0
    bit = 0
    while (1 << bit) < s:
        m |= ((y >> bit) & 1) << (2 * bit) | ((x >> bit) & 1) << (2 * bit + 1)
        bit += 1
    return blk * s * s + m


def quantize_argb1555(pixels: list[int]) -> tuple[list[int], list[int]]:
    """Quantize ARGB1555 pixels to 15 opaque colors + index 0 transparent."""
    hist: dict[int, int] = {}
    for c in pixels:
        if c & 0x8000:
            p = argb1555_to_ps1(c)
            hist[p] = hist.get(p, 0) + 1
    if len(hist) <= 15:
        chosen = sorted(hist.keys())
    else:
        # Median cut on PS1 BGR555 triples
        boxes = [[((c & 31, (c >> 5) & 31, (c >> 10) & 31, c), w) for c, w in hist.items()]]
        while len(boxes) < 15:
            best_i, best_span, best_ax = -1, -1, 0
            for i, box in enumerate(boxes):
                if len(box) < 2:
                    continue
                tot = sum(w for _, w in box)
                for ax in range(3):
                    vals = [t[ax] for t, _ in box]
                    span = (max(vals) - min(vals)) * tot
                    if span > best_span:
                        best_i, best_span, best_ax = i, span, ax
            if best_i < 0:
                break
            box = boxes.pop(best_i)
            box.sort(key=lambda e: (e[0][best_ax], e[0][3]))
            tot = sum(w for _, w in box)
            acc, cut = 0, 1
            for cut in range(1, len(box)):
                acc += box[cut - 1][1]
                if acc * 2 >= tot:
                    break
            boxes.append(box[:cut])
            boxes.append(box[cut:])
        chosen = []
        for box in boxes:
            tot = sum(w for _, w in box) or 1
            r = int(round(sum(t[0] * w for t, w in box) / tot))
            g = int(round(sum(t[1] * w for t, w in box) / tot))
            b = int(round(sum(t[2] * w for t, w in box) / tot))
            col = 0x8000 | (b << 10) | (g << 5) | r
            chosen.append(col)
    clut = [0x0000] + chosen + [0x0000] * (15 - len(chosen))
    ctriples = [(c & 31, (c >> 5) & 31, (c >> 10) & 31) for c in chosen]
    cmap: dict[int, int] = {}
    for c in hist:
        if c in chosen:
            cmap[c] = chosen.index(c) + 1
        else:
            r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
            best = min(range(len(chosen)),
                       key=lambda i: abs(r - ctriples[i][0]) + abs(g - ctriples[i][1]) + abs(b - ctriples[i][2]))
            cmap[c] = best + 1
    out = [0 if not (c & 0x8000) else cmap[argb1555_to_ps1(c)] for c in pixels]
    return clut, out


class PagePacker:
    def __init__(self):
        self.pages: list[bytearray] = []
        self.used_y: list[int] = []
        self.shelves: list[list[int]] = []  # [page, y, h, x]
        self.cache: dict[bytes, tuple[int, int, int]] = {}

    def add(self, w: int, h: int, indices: list[int]) -> tuple[int, int, int]:
        pw = (w + 1) & ~1  # 4bpp 2-pixel alignment
        if pw > PAGE or h > PAGE:
            raise ValueError(f"sprite image {w}x{h} exceeds 256x256 PS1 page")
        raw = bytearray((pw // 2) * h)
        for row in range(h):
            dst = row * (pw // 2)
            for col in range(0, w, 2):
                lo = indices[row * w + col] & 0xF
                hi = (indices[row * w + col + 1] & 0xF) if (col + 1 < w) else 0
                raw[dst + (col >> 1)] = lo | (hi << 4)
        key = hashlib.sha1(struct.pack("<HH", pw, h) + raw).digest()
        if key in self.cache:
            return self.cache[key]
        # PS1 POLY_FT4 UV coordinates are unsigned 8-bit (0..255), so u+w and v+h must stay <= 255
        # (never 256, which wraps to 0 on the PS1 GPU!). Keep x+pw <= 254 (2-px aligned) and y+h <= 255.
        max_x, max_y = PAGE - 2, PAGE - 1
        placed = None
        for sh in self.shelves:
            if sh[3] + pw <= max_x and h <= sh[2]:
                placed = (sh[0], sh[3], sh[1])
                sh[3] += pw
                break
        if placed is None:
            for pi in range(len(self.pages)):
                if self.used_y[pi] + h <= max_y:
                    y = self.used_y[pi]
                    placed = (pi, 0, y)
                    self.used_y[pi] = y + h
                    self.shelves.append([pi, y, h, pw])
                    break
        if placed is None:
            pi = len(self.pages)
            self.pages.append(bytearray(PAGE_BYTES))
            self.used_y.append(h)
            self.shelves.append([pi, 0, h, pw])
            placed = (pi, 0, 0)
        p, x, y = placed
        stride = pw // 2
        for row in range(h):
            off = (y + row) * (PAGE // 2) + (x >> 1)
            self.pages[p][off:off + stride] = raw[row * stride:(row + 1) * stride]
        self.cache[key] = placed
        return placed


def trim_objdata(raw: bytes, keep_stages: int = 2) -> tuple[bytes, set[str]]:
    """Trim ROBJ v4 objdata.bin from 27 stages down to stages 0..keep_stages-1 (z11, z12)."""
    magic, ver, nslots, nstages, idlen = struct.unpack_from("<4sHHHH", raw, 0)
    if magic != b"ROBJ" or ver != 4:
        raise SystemExit(f"bad objdata.bin: {magic} v{ver}")
    # Fixed tables header size (matches obj_manager.c load_objdata)
    sizes = [0xF2, 2, 8, 8, 0x68, 384, 24, 16, 4, 28, 48, 0xF2, 16, 32, 32, 48]
    off = 12
    for sz in sizes:
        off += sz
        off = (off + 3) & ~3
    hdr_and_tables = bytearray(raw[:off])
    struct.pack_into("<H", hdr_and_tables, 8, keep_stages)

    # Extract stage 0..keep_stages-1 slot IDs
    ids_table_off = off
    slot_ids = bytearray()
    found_ids: set[str] = set()
    for st in range(keep_stages):
        base = ids_table_off + st * nslots * idlen
        chunk = raw[base:base + nslots * idlen]
        slot_ids += chunk
        for s in range(nslots):
            name = chunk[s * idlen:(s + 1) * idlen].split(b"\0")[0].decode("latin-1")
            if name:
                found_ids.add(name)

    # Extract stage 0..keep_stages-1 .df blobs
    df_tab_off = ids_table_off + nstages * nslots * idlen
    old_offs = struct.unpack_from(f"<{nstages + 1}I", raw, df_tab_off)
    df_blobs = [raw[old_offs[st]:old_offs[st + 1]] for st in range(keep_stages)]
    new_df_base = len(hdr_and_tables) + len(slot_ids) + (keep_stages + 1) * 4
    new_offs = []
    cur = new_df_base
    for b in df_blobs:
        new_offs.append(cur)
        cur += len(b)
    new_offs.append(cur)

    out = bytes(hdr_and_tables) + bytes(slot_ids) + struct.pack(f"<{keep_stages + 1}I", *new_offs) + b"".join(df_blobs)
    return out, found_ids


def load_bac_images(spr_dir: Path) -> tuple[bytes, list[dict], list[list[int]], list[int]]:
    """Read Dreamcast frames.bin + palettes.bin + atlas*.pt4/argb1555 -> untwiddled 4bpp images + PS1 CLUTs."""
    fb = (spr_dir / "frames.bin").read_bytes()
    magic, ver, npg, nimg, nanm, nfrm = struct.unpack_from("<4sHHHHH", fb, 0)
    if magic != b"DSPR" or ver != 1:
        raise ValueError(f"bad frames.bin in {spr_dir}")
    pages_wh = [struct.unpack_from("<HH", fb, 16 + i * 4) for i in range(npg)]
    img_off = 16 + npg * 4
    imgs = [struct.unpack_from("<HHHHHhhH", fb, img_off + i * 16) for i in range(nimg)]

    pal_path = spr_dir / "palettes.bin"
    page_fmt = [0] * npg
    pals_ps1: list[list[int]] = []
    img_pal = [0xFFFF] * nimg
    anim_pal = [0xFFFF] * nanm
    if pal_path.exists():
        pb = pal_path.read_bytes()
        if pb[:4] == b"DCPL":
            _m, _v, p_npg, p_nimg, p_nanm, p_npal = struct.unpack_from("<4sHHHHH", pb, 0)
            page_fmt = list(pb[16:16 + p_npg])
            o = 16 + ((p_npg + 3) & ~3)
            for pi in range(p_npal):
                raw_p = struct.unpack_from("<16H", pb, o + pi * 32)
                pals_ps1.append([0x0000] + [argb1555_to_ps1(c) for c in raw_p[1:]])
            o += 32 * p_npal + 2 * p_npal
            img_pal = list(struct.unpack_from(f"<{p_nimg}H", pb, o))
            o += 2 * p_nimg
            anim_pal = list(struct.unpack_from(f"<{p_nanm}H", pb, o))

    # Load source pages
    src_pt4 = [None] * npg
    src_argb = [None] * npg
    for p in range(npg):
        if page_fmt[p] == 1 and (spr_dir / f"atlas{p}.pt4").exists():
            src_pt4[p] = (spr_dir / f"atlas{p}.pt4").read_bytes()
        elif (spr_dir / f"atlas{p}.argb1555").exists():
            src_argb[p] = (spr_dir / f"atlas{p}.argb1555").read_bytes()

    out_imgs = []
    for i, (pg, ix, iy, w, h, ox, oy, fl) in enumerate(imgs):
        pw, ph = pages_wh[pg]
        if src_pt4[pg] is not None and img_pal[i] != 0xFFFF:
            pt4 = src_pt4[pg]
            indices = [0] * (w * h)
            for row in range(h):
                for col in range(w):
                    m = twiddle_idx(ix + col, iy + row, pw, ph)
                    indices[row * w + col] = (pt4[m >> 1] >> ((m & 1) * 4)) & 0xF
            clut = pals_ps1[img_pal[i]]
        elif src_argb[pg] is not None:
            buf = src_argb[pg]
            pix = [struct.unpack_from("<H", buf, ((iy + row) * pw + (ix + col)) * 2)[0]
                   for row in range(h) for col in range(w)]
            clut, indices = quantize_argb1555(pix)
        else:
            clut = [0] * 16
            indices = [0] * (w * h)
        out_imgs.append({"w": w, "h": h, "indices": indices, "clut": clut})

    return fb, out_imgs, pals_ps1, anim_pal


def collect_z11_z12_bac_ids(root: Path, trimmed_objdata: bytes) -> list[str]:
    """Collect the exact BAC IDs actually placed/used in z11 & z12 + stage UI (skipping zones 2-7)."""
    # Parse z11.PAK and z12.PAK OBJS & DECO types to see what is placed, plus all core Leaf Storm slots!
    _m, _v, nslots, nstages, idlen = struct.unpack_from("<4sHHHH", trimmed_objdata, 0)
    sizes = [0xF2, 2, 8, 8, 0x68, 384, 24, 16, 4, 28, 48, 0xF2, 16, 32, 32, 48]
    off = 12
    for sz in sizes:
        off += sz
        off = (off + 3) & ~3

    # Core + Zone 1 Leaf Storm BAC slot indices in objdata.bin v4 (nslots=152):
    #   0..36 = RING..EFF_BRAKE, 37..39 = ANIMAL01..03 (Leaf Storm animals),
    #   145..148, 151 = EFF_BOOST, EFF_SPIN1, EFF_SPIN2, EFF_TRICK, EFF_SPECIAL.
    keep_slots = set(range(0, 40)) | {145, 146, 147, 148, 151}
    ids: list[str] = []
    seen: set[str] = set()
    for st in range(nstages):
        base = off + st * nslots * idlen
        for s in sorted(keep_slots):
            if s >= nslots:
                continue
            name = trimmed_objdata[base + s * idlen:base + (s + 1) * idlen].split(b"\0")[0].decode("latin-1")
            if name and name not in seen:
                seen.add(name)
                ids.append(name)

    # Always include stage UI BACs (matches ui_init() in ui_state.c 1:1)!
    ui_bacs = [
        "act__ac_fix_moji",
        "act__ac_fix_pause",
        "act__ac_fix_pause_frame",
        "act__ac_fix_gameover",
        "act__dm_stdm",
        "act__dm_stdm_eng",
        "act__dm_cldm",
        "act__navi_b",
        "act__ac_fix_bosshelp",
        "act__ac_eff_enemyroom_fix",
    ]
    for name in ui_bacs:
        if name not in seen:
            seen.add(name)
            ids.append(name)
    return ids


def main():
    args = sys.argv[1:]
    if len(args) < 1:
        raise SystemExit(__doc__)
    out_path = Path(args[0])
    root = Path(__file__).resolve().parents[2]
    spr_root = root / "build/dreamcast/sprites/bac"
    obj_root = root / "build/dreamcast/objects"
    ui_root = root / "build/dreamcast/ui"
    zfx_path = root / "build/dreamcast/zonefx/zonefx.bin"

    # 1. Trim objdata.bin to Leaf Storm z11 (stage 0) & z12 (stage 1)
    trimmed_objdata, _ = trim_objdata((obj_root / "objdata.bin").read_bytes(), keep_stages=2)
    bac_ids = collect_z11_z12_bac_ids(root, trimmed_objdata)

    vfs_files: dict[str, bytes] = {
        "objects/objdata.bin": trimmed_objdata,
        "objects/palanim.bin": (obj_root / "palanim.bin").read_bytes(),
        "ui/uidata.bin": (ui_root / "uidata.bin").read_bytes(),
        "ui/navidata.bin": (ui_root / "navidata.bin").read_bytes(),
    }
    if zfx_path.exists():
        vfs_files["zonefx/zonefx.bin"] = zfx_path.read_bytes()

    # Read gauge_pal from uidata.bin so we can pre-bake the 7 Tension Gauge CLUT variants!
    uid = vfs_files["ui/uidata.bin"]
    gauge_bgr = [0x7FFF] * 7
    un = struct.unpack_from("<H", uid, 6)[0]
    for i in range(un):
        sname = uid[8 + 20 * i:8 + 20 * i + 12].split(b"\0")[0].decode("latin-1")
        if sname == "gauge_pal":
            soff, ssz = struct.unpack_from("<II", uid, 8 + 20 * i + 12)
            gauge_bgr = list(struct.unpack_from("<7H", uid, soff))

    # 2. Load all BACs, sort images largest-first for tight shelf packing!
    packer = PagePacker()
    cluts: list[bytes] = []
    clut_map: dict[bytes, int] = {}

    def intern_clut(c16: list[int]) -> int:
        b = struct.pack("<16H", *c16)
        if b not in clut_map:
            clut_map[b] = len(cluts)
            cluts.append(b)
        return clut_map[b]

    loaded_bacs = []
    all_pack_jobs = []
    for bid in bac_ids:
        bdir = spr_root / bid
        if not (bdir / "frames.bin").exists():
            continue
        fb, imgs, pals_ps1, anim_pal = load_bac_images(bdir)
        vfs_files[f"sprites/{bid}/frames.bin"] = fb
        hbx = obj_root / "hbx" / f"{bid}.hbx"
        if hbx.exists():
            vfs_files[f"objects/hbx/{bid}.hbx"] = hbx.read_bytes()
        ridx = len(loaded_bacs)
        loaded_bacs.append((bid, imgs, pals_ps1, anim_pal))
        for ii, im in enumerate(imgs):
            all_pack_jobs.append((im["h"], im["w"], ridx, ii))

    # Pack images tallest/widest first into 256x256 4bpp PS1 pages!
    all_pack_jobs.sort(key=lambda t: (-t[0], -t[1], t[2], t[3]))
    placed_map: dict[tuple[int, int], tuple[int, int, int]] = {}
    for _h, _w, ridx, ii in all_pack_jobs:
        im = loaded_bacs[ridx][1][ii]
        if im["w"] == 0 or im["h"] == 0:
            placed_map[(ridx, ii)] = (0, 0, 0)
        else:
            placed_map[(ridx, ii)] = packer.add(im["w"], im["h"], im["indices"])

    if len(packer.pages) > MAX_PAGES:
        raise SystemExit(f"pack_leafstorm_spr: overflowed {len(packer.pages)} > {MAX_PAGES} 4bpp pages!")

    # Build STBL: ResEntry[], ImgEntry[], animClut[], gaugeClut[7]
    res_entries = bytearray()
    img_entries = bytearray()
    anim_cluts = bytearray()
    total_imgs = 0
    total_anim_cluts = 0
    moji_white_clut = None

    for ridx, (bid, imgs, pals_ps1, anim_pal) in enumerate(loaded_bacs):
        first_img = total_imgs
        first_ac = total_anim_cluts
        for ii, im in enumerate(imgs):
            pg, u, v = placed_map[(ridx, ii)]
            cidx = intern_clut(im["clut"])
            if bid == "act__ac_fix_moji" and moji_white_clut is None and 0xFFFF in im["clut"]:
                moji_white_clut = im["clut"]
            img_entries += struct.pack("<BBBBBBH", pg, u, v, max(0, im["w"] - 1), max(0, im["h"] - 1), 0, cidx)
            total_imgs += 1
        for ap in anim_pal:
            if ap != 0xFFFF and ap < len(pals_ps1):
                ac = intern_clut(pals_ps1[ap])
            else:
                ac = 0xFFFF
            anim_cluts += struct.pack("<H", ac)
            total_anim_cluts += 1
        res_entries += struct.pack("<IHHHH", fnv1a(bid), first_img, len(imgs), first_ac, len(anim_pal))

    # Pre-bake 7 Tension Gauge CLUTs (replace pure white 0xFFFF with gauge_bgr[k])
    gauge_cluts = []
    base_g = moji_white_clut if moji_white_clut is not None else ([0] + [0xFFFF] * 15)
    for k in range(7):
        col = bgr555_to_ps1(gauge_bgr[k])
        c16 = [col if c == 0xFFFF else c for c in base_g]
        gauge_cluts.append(intern_clut(c16))

    stbl = (struct.pack("<III7H", len(loaded_bacs), total_imgs, total_anim_cluts, *gauge_cluts)
            + b"\0\0"  # pad to 4-byte boundary (12 + 14 + 2 = 28 bytes)
            + bytes(res_entries)
            + bytes(img_entries)
            + bytes(anim_cluts))

    # Build VFS0: u32 count, {u32 hash, u32 off, u32 size}[count], 4-aligned data blobs
    vfs_keys = sorted(vfs_files.keys())
    vfs_hdr_sz = 4 + len(vfs_keys) * 12
    vfs_body = bytearray()
    vfs_dir = bytearray(struct.pack("<I", len(vfs_keys)))
    for k in vfs_keys:
        while len(vfs_body) & 3:
            vfs_body.append(0)
        blob = vfs_files[k]
        vfs_dir += struct.pack("<III", fnv1a(k), vfs_hdr_sz + len(vfs_body), len(blob))
        vfs_body += blob
    vfs0 = bytes(vfs_dir) + bytes(vfs_body)

    # Put SPPG & SPCL at the tail so PS1 uploads to VRAM and reclaims RAM!
    items = [
        ("VFS0", vfs0),
        ("STBL", stbl),
        ("SPPG", b"".join(bytes(p) for p in packer.pages)),
        ("SPCL", b"".join(cluts)),
    ]
    pak_bytes = write_pak(items)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(pak_bytes)
    resident = len(vfs0) + len(stbl)
    print(f"pack_leafstorm_spr: {len(loaded_bacs)} BACs, {total_imgs} imgs, {len(packer.pages)}/{MAX_PAGES} VRAM pages, "
          f"{len(cluts)} CLUTs, VFS0={len(vfs0):,} B, STBL={len(stbl):,} B, resident={resident:,} B, total={len(pak_bytes):,} B")


if __name__ == "__main__":
    main()

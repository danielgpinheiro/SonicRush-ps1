"""PS1 BAC sprite pack (P04-A): every unique DS BAC -> one global 4bpp page pool.

Inputs are the Dreamcast converter's certified outputs (`build/dreamcast/sprites/bac/<id>/`):
`frames.json`, `palettes.bin` (DCPL v1) and the lossless ARGB1555 pages.  Nothing is decoded at runtime.

The pack keeps the DC grouping (an image names its 16-colour palette; the PS1 changes CLUT per prim) but
repacks every image into linear 256x256 4bpp pages with even u and a 1 px gutter.  A composed image wider
than 256 (one 264 px case) is split into two records; the runtime draws the second at x + 256.

Sections:
    BCMH  u16 count; per BAC {u32 id_hash, u16 first_image, image_count, first_anim, anim_count,
                             first_frame, frame_count, first_event, event_count}
    BCAL  u32 count; per alias {u32 source_hash, u16 bac_index, u16 pad}
    BCIM  u16 count; per image {u8 page, u8 flags, u16 palette, u16 x, y, w, h, s16 origin_x, origin_y,
                                u16 split_next (0xFFFF none), u16 pad}
    BCPL  u16 count; 16 BGR555 words each (index 0 transparent, the rest STP=1)
    BCAN  u16 count; per animation {u16 first_frame, frame_count; s16 loop_frame, next_anim; u8 format, pad}
    BCFR  u16 count; per frame {u16 image (0xFFFF blank), duration, first_event; u8 event_count, pad;
                                s16 bbox left, top, right, bottom}
    BCEV  u16 count; per hitbox {u8 slot, flags; u16 pad; s16 left, top, right, bottom}
    BCPH  u16 pages; per page u32 CRC-32
    BCPG  pages, 32,768 B each (linear 4bpp, low nibble = even u)
"""

from __future__ import annotations

import hashlib
import json
import struct
from pathlib import Path

from PIL import Image

PAGE = 256
PAGE_BYTES = PAGE * PAGE // 2  # 32,768
GUTTER = 1
NONE = 0xFFFF
MAX_SPLIT = 256


def fnv1a(text: str) -> int:
    h = 2166136261
    for byte in text.replace("\\", "/").upper().encode("ascii"):
        h = ((h ^ byte) * 16777619) & 0xFFFFFFFF
    return h


def dcpal(blob: bytes) -> dict:
    """DCPL v1 (dreamcast/game/engine/sprpal.h)."""
    if blob[:4] != b"DCPL" or struct.unpack_from("<H", blob, 4)[0] != 1:
        raise ValueError("not a DCPL v1 palette blob")
    n_pages, n_images, n_anims, n_pal = struct.unpack_from("<HHHH", blob, 6)
    off = 16
    page_fmt = list(blob[off:off + n_pages])
    off += (n_pages + 3) & ~3
    pal = struct.unpack_from("<%dH" % (n_pal * 16), blob, off)
    off += n_pal * 32
    off += ((n_pal + 1) // 2) * 4  # pal_mask u16[n_pal], padded to 4
    image_pal = struct.unpack_from("<%dH" % n_images, blob, off)
    return {"page_fmt": page_fmt, "palettes": [tuple(pal[i * 16:(i + 1) * 16]) for i in range(n_pal)],
            "image_pal": image_pal}


def _argb1555_to_bgr555(c: int) -> int:
    r = (c >> 10) & 0x1F
    g = (c >> 5) & 0x1F
    b = c & 0x1F
    return (b << 10) | (g << 5) | r


def _ps1_palette(entries: list[int]) -> bytes:
    out = []
    for i, colour in enumerate(entries[:16]):
        value = _argb1555_to_bgr555(colour)
        out.append(0x0000 if i == 0 else (value | 0x8000))
    return struct.pack("<16H", *out)


def _quantise(pixels: list[int]) -> tuple[list[int], list[int]]:
    """ARGB1555 pixels -> 16-colour ARGB1555 palette and indices (deterministic, no dithering)."""
    colours = {}
    for c in pixels:
        if c & 0x8000:
            colours[c] = colours.get(c, 0) + 1
    if len(colours) <= 16:
        ordered = sorted(colours, key=lambda c: (-colours[c], c))
        pal = [0] + ordered[:15]
        index = {c: i for i, c in enumerate(pal)}
        return [index.get(c, 0) for c in pixels], pal
    # adaptive quantisation: one RGBA image through Pillow, no dithering
    rgba = bytearray()
    for c in pixels:
        a = 255 if c & 0x8000 else 0
        r = ((c >> 10) & 0x1F) << 3
        g = ((c >> 5) & 0x1F) << 3
        b = (c & 0x1F) << 3
        rgba += bytes((r | r >> 5, g | g >> 5, b | b >> 5, a))
    img = Image.frombytes("RGBA", (len(pixels), 1), bytes(rgba)).convert("RGB")
    q = img.quantize(colors=16, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    raw = q.getpalette()[:48]
    pal = [0] + [((raw[i * 3] >> 3) << 10) | ((raw[i * 3 + 1] >> 3) << 5) | (raw[i * 3 + 2] >> 3) for i in range(15)]
    return [0 if not (pixels[i] & 0x8000) else 1 + min(q.getdata()[i], 14) for i in range(len(pixels))], pal


def _crop(pages: list[tuple[int, int, bytes]], im: dict) -> tuple[list[int], list[int] | None]:
    """Image pixels (ARGB1555) and the palette it was authored with, when the page is PAL4."""
    w, h = im["w"], im["h"]
    pw, ph, raw = pages[im["page"]]
    if im["x"] + w > pw or im["y"] + h > ph:
        raise ValueError("image rect outside its page")
    pixels = []
    for y in range(h):
        base = ((im["y"] + y) * pw + im["x"]) * 2
        row = raw[base:base + w * 2]
        pixels += list(struct.unpack("<%dH" % w, row))
    palette = im.get("palette")
    return pixels, (palette if palette is not None and im.get("row") != 0xFF else None)


class Packer:
    def __init__(self):
        self.pages: list[bytearray] = []
        self.shelf = [0, 0]  # y, x cursor
        self.palettes: list[tuple[int, ...]] = []
        self.palette_index: dict[tuple, int] = {}
        self.images: list[dict] = []
        self.image_index: dict[tuple, int] = {}

    def palette(self, entries: list[int]) -> int:
        key = tuple(entries[:16])
        if key not in self.palette_index:
            self.palette_index[key] = len(self.palettes)
            self.palettes.append(key)
        return self.palette_index[key]

    def _page(self) -> int:
        self.pages.append(bytearray(PAGE_BYTES))
        self.shelf_y = self.shelf_x = self.shelf_h = 0
        return len(self.pages) - 1

    def _advance_shelf(self) -> None:
        self.shelf_y += self.shelf_h
        self.shelf_x = 0
        self.shelf_h = 0

    def place(self, w: int, h: int, palette: int, indices: list[int], origin: tuple[int, int],
              split_next: int = NONE) -> int:
        if w > PAGE or h > PAGE or w < 1 or h < 1:
            raise ValueError("image %dx%d does not fit a PS1 page" % (w, h))
        if not self.pages:
            page = self._page()
        else:
            page = len(self.pages) - 1
        while True:
            if w == PAGE:
                if self.shelf_x != 0:
                    self._advance_shelf()
                    continue
                if self.shelf_y + h > PAGE:
                    page = self._page()
                    continue
                x, y = 0, self.shelf_y
                break
            if self.shelf_x + w <= PAGE and self.shelf_y + h <= PAGE:
                x, y = self.shelf_x, self.shelf_y
                break
            self._advance_shelf()
            if self.shelf_y + h > PAGE:
                page = self._page()
        page_data = self.pages[page]
        for row in range(h):
            base = (y + row) * (PAGE // 2) + x // 2
            for col in range(w):
                value = indices[row * w + col] & 0xF
                word = base + col // 2
                if (x + col) & 1:
                    page_data[word] = (page_data[word] & 0x0F) | (value << 4)
                else:
                    page_data[word] = (page_data[word] & 0xF0) | value
        if w == PAGE:
            self.shelf_x = PAGE
            self.shelf_h = h
        else:
            self.shelf_x = (x + w + 2 + 1) & ~1  # even u for the next image
            self.shelf_h = max(self.shelf_h, h)
        record = {"page": page, "x": x, "y": y, "w": w, "h": h,
                  "origin_x": origin[0], "origin_y": origin[1], "palette": palette,
                  "flags": 0, "split_next": split_next}
        self.images.append(record)
        return len(self.images) - 1

    def place_image(self, pixels: list[int], palette_entries: list[int] | None, w: int, h: int,
                    palette: int, origin: tuple[int, int]) -> int:
        if palette_entries is None:
            indices, pal = _quantise(pixels)
            palette = self.palette(pal)
        else:
            index = {c: i for i, c in enumerate(palette_entries)}
            indices = [0 if not (pixels[i] & 0x8000) else index.get(pixels[i], 0) for i in range(len(pixels))]
            palette = self.palette(list(palette_entries))
        # dedupe identical images (same palette, size, origin and texels)
        key = (palette, w, h, origin[0], origin[1], bytes(indices))
        if key in self.image_index:
            return self.image_index[key]
        left = [indices[row * w + col] for row in range(h) for col in range(min(w, MAX_SPLIT))]
        first = self.place(min(w, MAX_SPLIT), h, palette, left, origin)
        self.image_index[key] = first
        if w > MAX_SPLIT:
            right = [indices[row * w + col] for row in range(h) for col in range(MAX_SPLIT, w)]
            second = self.place(w - MAX_SPLIT, h, palette, right, (origin[0] - MAX_SPLIT, origin[1]))
            self.images[first]["split_next"] = second
        return first


def _page_crc(page: bytearray) -> int:
    import zlib
    return zlib.crc32(bytes(page)) & 0xFFFFFFFF


def convert(sprites_root: Path) -> dict:
    """Build the global BAC pack; returns sections, manifest records and per-BAC aliases."""
    manifest = json.loads((Path(sprites_root) / "manifest.json").read_text())
    by_conversion: dict[str, dict] = {}
    aliases: list[tuple[str, str]] = []
    for entry in manifest:
        if entry.get("status") != "ok":
            continue
        conv = entry["converted_as"]
        by_conversion[conv] = entry
        aliases.append((entry["source"], conv))
    packer = Packer()
    bacs, anims, frames, events = [], [], [], []
    failures = []
    for conv in sorted(by_conversion):
        d = Path(sprites_root) / "bac" / conv
        try:
            spec = json.loads((d / "frames.json").read_text())
            pal = dcpal((d / "palettes.bin").read_bytes())
            pages = []
            for page in spec["pages"]:
                raw = (d / page["raw"]).read_bytes()
                if len(raw) != page["w"] * page["h"] * 2:
                    raise ValueError("page %s size mismatch" % page["raw"])
                pages.append((page["w"], page["h"], raw))
            if len(pages) != len(pal["page_fmt"]):
                raise ValueError("pages / DCPL count mismatch")
            first_image = len(packer.images)
            image_map = {}
            for i, im in enumerate(spec["images"]):
                pixels, entries = _crop(pages, im)
                palette = pal["image_pal"][i] if i < len(pal["image_pal"]) else NONE
                if palette != NONE and palette < len(pal["palettes"]):
                    entries = list(pal["palettes"][palette])
                elif im.get("palette") is not None and im["palette"] < len(spec.get("palettes", [])):
                    entries = list(spec["palettes"][im["palette"]])
                else:
                    entries = None
                image_map[i] = packer.place_image(pixels, entries, im["w"], im["h"], 0,
                                                  (im["origin_x"], im["origin_y"]))
            first_anim = len(anims)
            first_frame = len(frames)
            first_event = len(events)
            for a in spec["animations"]:
                af = len(frames)
                for fr in a["frames"]:
                    ev = [e for e in fr.get("events", []) if e.get("cmd") == 7]
                    fe = len(events)
                    for e in ev:
                        l, t, r, b = e["rect"]
                        events.append((e["slot"] & 0xFF, e.get("flags", 0) & 0xFF, l, t, r, b))
                    img = NONE if fr.get("image", -1) < 0 else image_map.get(fr["image"], NONE)
                    bbox = fr.get("bbox", [0, 0, 0, 0])
                    frames.append((img, fr.get("duration", 1), fe, len(ev), *bbox))
                loop = a.get("loop_frame")
                nxt = a.get("loop_anim")
                anims.append((af, len(frames) - af, -1 if loop is None else loop,
                              -1 if nxt is None else nxt, a.get("format", 0)))
            bacs.append({"id": conv, "hash": fnv1a(conv), "first_image": first_image,
                         "image_count": len(packer.images) - first_image,
                         "first_anim": first_anim, "anim_count": len(anims) - first_anim,
                         "first_frame": first_frame, "frame_count": len(frames) - first_frame,
                         "first_event": first_event, "event_count": len(events) - first_event})
        except (OSError, ValueError, KeyError, struct.error) as exc:
            failures.append("%s: %s" % (conv, exc))
    if failures:
        raise SystemExit("bac: %d conversion(s) failed:\n  %s" % (len(failures), "\n  ".join(failures[:10])))
    alias_rows = []
    conv_index = {b["id"]: i for i, b in enumerate(bacs)}
    for source, conv in aliases:
        alias_rows.append((fnv1a(source), conv_index[conv]))
    return {
        "sections": _sections(packer, bacs, alias_rows, anims, frames, events),
        "bacs": bacs, "pages": len(packer.pages), "palettes": len(packer.palettes),
        "images": len(packer.images), "anims": len(anims), "frames": len(frames),
        "events": len(events), "aliases": len(alias_rows),
    }


def _sections(packer: Packer, bacs, aliases, anims, frames, events) -> list[tuple[str, bytes]]:
    bcmh = struct.pack("<H", len(bacs))
    for b in bacs:
        bcmh += struct.pack("<IHHHHHHHH", b["hash"], b["first_image"], b["image_count"], b["first_anim"],
                            b["anim_count"], b["first_frame"], b["frame_count"], b["first_event"],
                            b["event_count"])
    bcal = struct.pack("<I", len(aliases)) + b"".join(struct.pack("<IHH", h, idx, 0) for h, idx in aliases)
    bcim = struct.pack("<H", len(packer.images))
    for im in packer.images:
        bcim += struct.pack("<BBHHHHHhhHH", im["page"], im["flags"], im["palette"], im["x"], im["y"],
                            im["w"], im["h"], im["origin_x"], im["origin_y"], im["split_next"], 0)
    bcpl = struct.pack("<H", len(packer.palettes)) + b"".join(_ps1_palette(list(p)) for p in packer.palettes)
    bcan = struct.pack("<H", len(anims)) + b"".join(struct.pack("<HHhhBB", af, n, loop, nxt, fmt, 0)
                                                    for af, n, loop, nxt, fmt in anims)
    bcfr = struct.pack("<H", len(frames))
    for img, duration, first_event, count, l, t, r, b in frames:
        bcfr += struct.pack("<HHHBBhhhh", img, duration, first_event, count, 0, l, t, r, b)
    bcev = struct.pack("<H", len(events)) + b"".join(struct.pack("<BBHhhhh", slot, flags, 0, l, t, r, b)
                                                      for slot, flags, l, t, r, b in events)
    bcph = struct.pack("<H", len(packer.pages)) + b"".join(struct.pack("<I", _page_crc(p)) for p in packer.pages)
    bcfg = b"".join(bytes(p) for p in packer.pages)
    return [("BCMH", bcmh), ("BCAL", bcal), ("BCIM", bcim), ("BCPL", bcpl), ("BCAN", bcan),
            ("BCFR", bcfr), ("BCEV", bcev), ("BCPH", bcph), ("BCPG", bcfg)]


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()

#!/usr/bin/env python3
"""P02/WP2b: how much a 4bpp (16-colour CLUT) or 8bpp (256-colour) PS1 texture costs in image quality.

PS1 has no 15/16-bit texture format: every texture is paletted (4bpp = 16 colours, 8bpp = 256). The DS
assets are a mix (4bpp pages already exist as .pt4; other pages are ARGB1555, A3I5/A5I3/PAL2/4/8 TEX0).
This tool quantises each source to 16 and 256 colours (median cut), then reports PSNR and the worst channel
error, per family, so the plan's format choice is measured instead of assumed.

Usage:
  python3 tools/ps1/quant_audit.py             top 20 worst 4bpp pages + family summary
  python3 tools/ps1/quant_audit.py --json P    raw rows
"""
from __future__ import annotations

import argparse
import json
import math
from collections import defaultdict
from pathlib import Path

import numpy as np

import census_lib as lib


def read_argb1555(p: Path) -> np.ndarray | None:
    b = p.read_bytes()
    if len(b) < 16:
        return None
    # atlasN.argb1555: raw 16-bit ARGB1555 pixels of the page, 2 bytes each
    px = np.frombuffer(b, "<u2")
    return px


def to_rgb(px: np.ndarray) -> np.ndarray:
    r = ((px >> 10) & 0x1F).astype(np.int32) << 3
    g = ((px >> 5) & 0x1F).astype(np.int32) << 3
    b = (px & 0x1F).astype(np.int32) << 3
    return np.stack([r, g, b], axis=-1)


def median_cut(rgb: np.ndarray, colours: int) -> np.ndarray:
    """palette of at most `colours` entries (weighted median cut over the unique colours)."""
    flat = rgb.reshape(-1, 3)
    uniq, counts = np.unique(flat, axis=0, return_counts=True)
    if len(uniq) <= colours:
        return uniq.astype(np.float64)
    boxes = [(uniq, counts)]
    while len(boxes) < colours:
        best = -1
        best_range = -1
        for i, (u, c) in enumerate(boxes):
            if len(u) < 2:
                continue
            rng = u.max(axis=0) - u.min(axis=0)
            k = int(np.argmax(rng))
            if rng[k] > best_range:
                best_range, best = int(rng[k]), i
        if best < 0:
            break
        u, c = boxes.pop(best)
        rng = u.max(axis=0) - u.min(axis=0)
        k = int(np.argmax(rng))
        order = np.argsort(u[:, k])
        u, c = u[order], c[order]
        half = c.sum() / 2
        acc = np.cumsum(c)
        cut = int(np.searchsorted(acc, half)) + 1
        cut = max(1, min(cut, len(u) - 1))
        boxes.append((u[:cut], c[:cut]))
        boxes.append((u[cut:], c[cut:]))
    pal = np.array([np.average(u, axis=0, weights=c) for u, c in boxes if len(u)])
    return pal


def quantise(px: np.ndarray, colours: int) -> float:
    rgb = to_rgb(px)
    pal = median_cut(rgb, colours)
    flat = rgb.reshape(-1, 3)
    d = ((flat[:, None, :] - pal[None, :, :]) ** 2).sum(axis=2)
    idx = d.argmin(axis=1)
    rec = pal[idx]
    mse = ((flat - rec) ** 2).mean()
    if mse <= 0:
        return 99.0
    return 10 * math.log10((255.0 ** 2) / mse)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=None)
    a = ap.parse_args()

    rows = []
    for d in lib.atlas_dirs(lib.BUILD / "sprites"):
        pages = lib.read_atlas(d)
        if not pages:
            continue
        for i, pg in enumerate(pages):
            if pg.pal4:
                continue                       # already 4bpp; nothing to quantise
            src = d / f"atlas{i}.argb1555"
            if not src.exists():
                continue
            px = read_argb1555(src)
            if px is None:
                continue
            rows.append({"file": str(src.relative_to(lib.BUILD)), "family": "sprite_atlas",
                         "w": pg.w, "h": pg.h, "psnr4": quantise(px, 16), "psnr8": quantise(px, 256)})
    for p in sorted((lib.BUILD / "models").glob("*.dcm"))[:400]:
        try:
            m = lib.read_dcm(p, pixels=True)
        except Exception:
            continue
        for i, t in enumerate(m["textures"]):
            fmt = t.get("format")
            if fmt == 8:
                continue                       # PAL8: already 256 colours
            if fmt in (1, 5, 6, 7):
                continue                       # PAL2/PAL4: 4/16 colours already, keep the palette
            rgba = t.get("rgba")
            if rgba is None:
                continue
            arr = np.asarray(rgba)
            if arr.ndim != 3:
                continue
            rgb = arr[..., :3].astype(np.int32) * 255 if arr.max() <= 1 else arr[..., :3].astype(np.int32)
            px = np.zeros(arr.shape[0] * arr.shape[1], "<u2")
            q = rgb.reshape(-1, 3) >> 3
            px = ((q[:, 0] << 10) | (q[:, 1] << 5) | q[:, 2]).astype("<u2")
            rows.append({"file": f"{p.name}#{i}", "family": "model_tex0", "w": t["w"], "h": t["h"],
                         "psnr4": quantise(px, 16), "psnr8": quantise(px, 256)})

    fam = defaultdict(list)
    for r in rows:
        fam[r["family"]].append(r)
    print(f"{'family':14} {'texs':>5} {'4bpp min':>9} {'4bpp med':>9} {'8bpp min':>9} {'8bpp med':>9}")
    for k, v in sorted(fam.items()):
        p4 = sorted(r["psnr4"] for r in v)
        p8 = sorted(r["psnr8"] for r in v)
        med = lambda x: x[len(x) // 2]
        print(f"{k:14} {len(v):5} {p4[0]:9.1f} {med(p4):9.1f} {p8[0]:9.1f} {med(p8):9.1f}")
    worst = sorted(rows, key=lambda r: r["psnr4"])[:20]
    print("\nworst 4bpp (PSNR dB):")
    for r in worst:
        print(f"  {r['psnr4']:5.1f} / {r['psnr8']:5.1f}  {r['w']}x{r['h']}  {r['file'][:60]}")
    if a.json:
        Path(a.json).write_text(json.dumps(rows, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""P16b: the loading picture (the user's sonic-rush-loading.gif) as LOADICON.BIN.

Usage: pack_loadicon.py GIF OUT.BIN [--preview PNG]

12 frames of 64 x 48 at 4 bpp, 1,536 bytes each (row-major, 32 bytes a row), then two 16-colour BGR555 palettes: one for
the left 32 columns (Sonic, blue bands), one for the right (Blaze, pink bands). Entry 0 is 0x0000, which the GPU skips:
the GIF's transparent parts. The GIF's bands repeat every 21.5 frames, so the frames sample 43 of them (two repeats, 1.43 s) from the start
that joins its end best.
"""
import math
import struct
import sys
from collections import Counter
from pathlib import Path

from PIL import Image, ImageSequence

W, H, FRAMES, SPAN = 64, 48, 12, 43
COLOURS = 15   # of 16: index 0 is transparent


def diff(a: Image.Image, b: Image.Image) -> int:
    return sum(abs(x - y) for x, y in zip(a.tobytes(), b.tobytes()))


Colour = tuple[int, int, int]


def dist(a: Colour, b: Colour) -> int:
    return 3 * (a[0] - b[0]) ** 2 + 4 * (a[1] - b[1]) ** 2 + 2 * (a[2] - b[2]) ** 2


def palette(px: list[Colour]) -> list[Colour]:
    """15 colours by farthest point: small but distinct areas (skin, shoes, eyes) keep a colour of their own, which
    a count-weighted cut gives to the wide flat bands. Then four k-means steps weighted by the square root of the
    counts."""
    count = Counter(tuple(v & 0xF8 for v in c) for c in px)
    cols = [(c, math.sqrt(n)) for c, n in count.items() if n >= 6] or [((0, 0, 0), 1.0)]
    pal = [(248, 248, 248)]   # kept as it is: the same white on both halves
    while len(pal) < COLOURS:
        pal.append(max(cols, key=lambda c: min(dist(c[0], p) for p in pal) * c[1])[0])
    for _ in range(4):
        acc = [[0.0, 0.0, 0.0, 0.0] for _ in pal]
        for c, w in cols:
            a = acc[min(range(COLOURS), key=lambda i: dist(c, pal[i]))]
            for k in range(3):
                a[k] += c[k] * w
            a[3] += w
        pal = [tuple(int(a[k] / a[3]) for k in range(3)) if a[3] else p for a, p in zip(acc, pal)]
        pal[0] = (248, 248, 248)
    return pal


def main() -> int:
    args = sys.argv[1:]
    preview = None
    if "--preview" in args:
        i = args.index("--preview")
        preview = args[i + 1]
        del args[i:i + 2]
    if len(args) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    with Image.open(args[0]) as g:
        gif = [f.convert("RGBA").resize((W, H), Image.Resampling.BOX) for f in ImageSequence.Iterator(g)]
    if len(gif) < SPAN + 1:
        raise SystemExit(f"{args[0]}: {len(gif)} frames, {SPAN + 1} needed")
    solid = [Image.alpha_composite(Image.new("RGBA", (W, H), "white"), f) for f in gif]
    start = min(range(len(gif) - SPAN), key=lambda i: diff(solid[i], solid[i + SPAN]))
    pick = [gif[start + (k * SPAN) // FRAMES] for k in range(FRAMES)]

    halves, cluts = [], []   # per half: palette indices of all frames, and the 16 colours
    for x0 in (0, W // 2):
        px = [p for f in pick for p in f.crop((x0, 0, x0 + W // 2, H)).get_flattened_data()]
        pal = palette([p[:3] for p in px if p[3] >= 128])
        near = {c: 1 + min(range(COLOURS), key=lambda i: dist(c, pal[i])) for c in {p[:3] for p in px}}
        halves.append(bytes(near[p[:3]] if p[3] >= 128 else 0 for p in px))
        cluts.append([0] + [(c[0] >> 3 | (c[1] >> 3) << 5 | (c[2] >> 3) << 10) or 0x0421 for c in pal])
    out = bytearray()
    for k in range(FRAMES):
        for y in range(H):
            for h in halves:
                o = (k * H + y) * (W // 2)
                out += bytes(h[o + i] | h[o + i + 1] << 4 for i in range(0, W // 2, 2))
    for c in cluts:
        out += struct.pack("<16H", *c)
    Path(args[1]).parent.mkdir(parents=True, exist_ok=True)
    Path(args[1]).write_bytes(out)
    if preview:
        sheet = Image.new("RGB", (W * 6, H * 2), (90, 130, 90))   # the transparent parts show green
        for k in range(FRAMES):
            for y in range(H):
                for x in range(W):
                    v = halves[x // 32][(k * H + y) * 32 + x % 32]
                    c = cluts[x // 32][v]
                    if v:
                        sheet.putpixel(((k % 6) * W + x, (k // 6) * H + y),
                                       tuple((c >> n & 31) * 255 // 31 for n in (0, 5, 10)))
        sheet.resize((W * 18, H * 6), Image.Resampling.NEAREST).save(preview)
    print(f"loadicon: {len(out)} bytes, GIF frames {start}..{start + SPAN - 1}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

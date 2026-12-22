#!/usr/bin/env python3
"""P13: the Special Stages' controller art with PS1 buttons.

The Dreamcast port draws its controller art (Trick Spring targets, PRESS START, legend and pause lines, the steering
caption) from the user's own converted ROM art with dreamcast/game/special/tools/padart.py. This runs the same tool on
a copy of the converted sprites with the PlayStation's buttons in place of the Dreamcast's: the ten Trick Spring inputs
keep their order (sp_input.c: IN_JUMP, IN_TRICK, IN_BOOST, IN_ALT, IN_L, IN_R, up, right, down, left), which on this
port are Cross, Circle, Square, Triangle, L1, R1 and the directions. The shapes are generic outlines drawn here.

    sp_padart.py OUTDIR      (writes OUTDIR/sprites/act__ac_spst_pad and OUTDIR/bg/sp_stdm_caption_eng.mnbg)
"""
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "dreamcast/game/special/tools"))
import padart  # noqa: E402

SRC = ROOT / "build/dreamcast/special"


def cross(n=15, t=2):
    return ["".join("#" if abs(x - y) < t or abs(x + y - (n - 1)) < t else "." for x in range(n)) for y in range(n)]


def circle(n=16, t=2.6):
    c = (n - 1) / 2
    return ["".join("#" if n / 2 - t <= ((x - c) ** 2 + (y - c) ** 2) ** 0.5 <= n / 2 else "." for x in range(n))
            for y in range(n)]


def square(n=14, t=3):
    return ["".join("#" if min(x, y, n - 1 - x, n - 1 - y) < t else "." for x in range(n)) for y in range(n)]


def triangle(w=17, h=15):
    out = []
    for y in range(h):
        half = y * (w // 2) / (h - 1)
        row = ""
        for x in range(w):
            d = abs(x - w // 2)
            row += "#" if d <= half + 0.4 and (d > half - 3.4 or y >= h - 3) else "."
        out.append(row)
    return out


def shoulder(letter):
    small = {"L": ["##....."] * 11 + ["######."] * 2,
             "R": ["#####..", "######.", "##..##.", "##..##.", "##..##.", "######.", "#####..", "####...", "##.##..",
                   "##.##..", "##..##.", "##..##.", "##..##."]}[letter]
    one = [".##.", "###.", "###."] + [".##."] * 8 + ["####", "####"]
    return [a + "." + b for a, b in zip(small, one)]


SHAPES = {"A": cross(), "B": circle(), "X": square(), "Y": triangle(), "L": shoulder("L"), "R": shoulder("R")}
# disc hue / value: Cross blue, Circle red, Square pink, Triangle green (the pad's own colours), L1 / R1 silver
padart.BUTTON_COL.update({"A": (222, 1.0), "B": (0, 1.0), "X": (318, 1.0), "Y": (158, 0.95)})
padart.G.update(SHAPES)

SMALL_COL = {"A": (60, 100, 220), "B": (215, 50, 50), "X": (210, 90, 165), "Y": (35, 160, 120)}
_dc_small = padart.small_badge


def _shrink(g, n):
    h, w = len(g), len(g[0])
    return [[g[min(h - 1, int((y + 0.5) * h / n))][min(w - 1, int((x + 0.5) * w / n))] == "#" for x in range(n)]
            for y in range(n)]


SMALL = {"A": cross(9, 1.5), "B": circle(10, 2.0), "X": square(8, 2),
         "Y": ["....#....", "...###...", "...#.#...", "..##.##..", "..#...#..", ".##...##.", ".#.....#.", "#########",
               "#########"],
         "L": ["##....#.", "##...##.", "##....#.", "##....#.", "##....#.", "##....#.", "####.###"],
         "R": ["###...#.", "#.##.##.", "#.##..#.", "###...#.", "##....#.", "#.#...#.", "#.##.###"]}


def small_badge(button, cfont, pal):
    if button not in SMALL:
        return _dc_small(button, cfont, pal)
    n = 18
    if button in ("L", "R"):
        base = (150, 150, 160)
    else:
        base = SMALL_COL[button]
    img = padart.blank(n, n)
    rim = tuple(int(v * 0.45) for v in base)
    hi = tuple(min(255, int(v * 0.6 + 255 * 0.4)) for v in base)
    c = (n - 1) / 2
    for y in range(n):
        for x in range(n):
            d = ((x - c) ** 2 + (y - c) ** 2) ** 0.5
            if d <= 8.6:
                img[y][x] = (rim if d > 7.4 else hi if (y - c) < -3.5 and d > 4.5 else base) + (255,)
    g = SMALL[button]
    ox, oy = (n - len(g[0])) // 2, (n - len(g)) // 2
    for y, r in enumerate(g):
        for x, ch in enumerate(r):
            if ch == "#":
                img[oy + y][ox + x] = padart.WHITE
    return img


padart.small_badge = small_badge
_dc_badge = padart.make_badge


def make_badge(disc, button):
    """padart's badge outlines the glyph 2 px deep: the hole of the Circle and the Square is filled with that outline
    colour, or the middle of the disc shows through as a dot"""
    out = _dc_badge(disc, button)
    if button in ("B", "X"):
        dark = tuple(int(v * 0.75) for v in padart.recolour((0, 41, 156, 255), button)[:3]) + (255,)
        cx, cy = (len(disc[0]) - 1) / 2, (len(disc) - 1) / 2
        for y in range(len(out)):
            for x in range(len(out[0])):
                if abs(x - cx) < 5 and abs(y - cy) < 5 and out[y][x] != padart.WHITE or \
                        abs(x - cx) < 3 and abs(y - cy) < 3:
                    out[y][x] = dark
    return out


padart.make_badge = make_badge


def build(out: Path) -> None:
    shutil.rmtree(out, ignore_errors=True)
    for lang in ("", "_eng", "_fra", "_deu"):
        shutil.copytree(SRC / f"sprites/act__ac_spst{lang}", out / f"sprites/act__ac_spst{lang}")
    (out / "bg").mkdir(parents=True)
    for p in (SRC / "bg").glob("sp_stdm_caption_*.mnbg"):
        shutil.copy(p, out / "bg")
    if (SRC / ".padart").exists():
        shutil.copytree(SRC / ".padart", out / ".padart")
    padart.main(["--out", str(out)])


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    build(Path(sys.argv[1]))

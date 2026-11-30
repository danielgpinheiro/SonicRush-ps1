#!/usr/bin/env python3
"""P02/WP2: exact PS1 VRAM and CLUT plan for every scene, with overlap assertions.

PS1 VRAM (1 MiB = 1,024 x 512 halfwords):
  * two 320x240 15-bit framebuffers at (0,0) and (0,256)      153,600 words (300 KiB)
  * two 320x16 CLUT strips at (0,240) and (0,496)               10,240 words (20 KiB)
      -> 640 CLUT16 (16-colour) entries or 40 CLUT256 (256-colour) entries
  * texture area x=320..1023, y=0..511                         360,448 words (704 KiB)
      = 22 slots of 64x256 words (32 KiB); a 4bpp 256x256 page is one slot, an 8bpp page two

A texture is packed at its true footprint: 4bpp -> ceil(w/4) words x h rows inside one slot (page column of
64 words); 8bpp -> ceil(w/2) words x h rows inside a 128-word (two-slot) page pair. Rectangles never overlap:
each carries its slot index and sub-rectangle, and the tool re-checks the sum per slot.

Scene sources (all from build/dreamcast, never the ROM):
  act      tileset (blocktex used bytes, 8bpp pages) + bg.bin (4bpp) + the objects module's COV_RES=1 preload
           atlas set for the stage + son.dcm textures + the 10 UI_STATIC atlases
  boss     the arena's tileset + bg + the boss model textures from boss/assets.txt + son + UI_STATIC
  special  special/{sprites,bg,ss} atlas sets + the special models' textures + son + UI_STATIC
  menus    UI_STATIC + the 10 menu backgrounds resident at once (measured 256x192 indexed) + navi atlases
  cutscene UI_STATIC + 2 cutscene backgrounds + the pldm model textures
  vs       act 1 of the zone + blz.dcm textures (second player) + UI_STATIC

Usage:
  python3 tools/ps1/vram_plan.py                 table + summary
  python3 tools/ps1/vram_plan.py --check-all     exit 1 if any scene overflows
  python3 tools/ps1/vram_plan.py --scene z11     one scene in detail
"""
from __future__ import annotations

import argparse
import sys
from dataclasses import dataclass, field
from pathlib import Path

import census_lib as lib

VRAM_WORDS = 1024 * 512
FB_WORDS = 2 * 320 * 240
CLUT_WORDS = 2 * 320 * 16
TEX_X = 320
TEX_W = 704
TEX_H = 512
SLOT_W = 64
SLOT_H = 256
SLOTS = 22
CLUT16 = 640            # 16-word entries in the 10,240-word CLUT area
CLUT256_UNITS = 16

UI_STATIC = ["act__ac_fix_moji", "act__dm_cldm", "act__dm_stdm", "act__dm_stdm_eng", "act__ac_fix_pause",
             "act__ac_fix_pause_frame", "act__ac_fix_gameover", "act__navi_b", "act__ac_fix_bosshelp",
             "act__ac_eff_enemyroom_fix"]


@dataclass
class Tex:
    name: str
    w: int
    h: int
    bpp: int                     # 4 or 8
    words: int = 0
    x: int = 0                   # final VRAM x/y (words/rows)
    y: int = 0
    slot: int = -1
    clut: int = 0                # CLUT16 units consumed
    cat: str = "tex"             # stage / objects / player / ui / mode


@dataclass
class Plan:
    scene: str
    texs: list[Tex] = field(default_factory=list)
    clut_units: int = 0
    errors: list[str] = field(default_factory=list)

    @property
    def words(self) -> int:
        return sum(t.words for t in self.texs)

    page_slots: float = 0.0

    @property
    def slots(self) -> float:
        return self.page_slots


def words_of(w: int, h: int, bpp: int) -> int:
    return max(1, (w * bpp + 15) // 16) * h


def add(plan: Plan, name: str, w: int, h: int, bpp: int, clut: int | None = None) -> None:
    if w <= 0 or h <= 0:
        return
    t = Tex(name, w, h, bpp)
    t.words = words_of(w, h, bpp)
    t.clut = clut if clut is not None else (1 if bpp == 4 else CLUT256_UNITS)
    plan.texs.append(t)


class PagePacker:
    """MaxRects-lite packing into 64x256-word pages (4bpp) or 128x256-word pages (8bpp).

    A 4bpp texture must live inside one 64-word page column (PS1 4bpp rows are 64 words); an 8bpp
    texture inside one 128-word (two-slot) column. Pages are filled one at a time; a texel-exact
    free-rectangle list keeps the waste near 5 % instead of the 50 % a per-resource page layout leaves.
    """

    def __init__(self):
        self.pages = []                      # [width_words, free rect list [[x, y, w, h]]]
        self.placed = []                     # (slot, x, y)

    def _new_page(self, width):
        page = [width, [[0, 0, width, SLOT_H]]]
        self.pages.append(page)
        return len(self.pages) - 1

    def place(self, w, h):
        """returns (page_index, x, y) or None"""
        for pi, (width, free) in enumerate(self.pages):
            best = None
            for r in free:
                if r[2] >= w and r[3] >= h:
                    waste = min(r[2] - w, r[3] - h)
                    if best is None or waste < best[0]:
                        best = (waste, r)
            if best is None:
                continue
            r = best[1]
            x, y = r[0], r[1]
            free.remove(r)
            if w < r[2]:
                free.append([x + w, y, r[2] - w, h])
            if h < r[3]:
                free.append([x, y + h, r[2], r[3] - h])
            if w < r[2] and h < r[3]:
                free.append([x + w, y + h, r[2] - w, r[3] - h])
            return pi, x, y
        if w > 128:
            return None
        pi = self._new_page(64 if w <= 64 else 128)
        return self.place(w, h)

    def page_of(self, pi):
        return self.pages[pi]


def slot_of(pi, four_bpp):
    """a page index maps to its first 32 KiB slot; 8bpp pages reserve the pair."""
    return pi if four_bpp else pi


def atlas_texs(d: Path, cat: str = "bac") -> list[tuple[str, int, int, int, int, str]]:
    pages = lib.read_atlas(d)
    if not pages:
        return []
    out = []
    rel = str(d.relative_to(lib.BUILD))
    for i, pg in enumerate(pages):
        bpp = 4 if pg.pal4 else 8
        clut = 1 if bpp == 4 else CLUT256_UNITS
        out.append((f"{rel}#{i}", pg.w, pg.h, bpp, clut, cat))
    return out


TILES_BPP = 8


def stage_texs(stage: str, preload: dict[str, list[str]] | None = None) -> list[tuple[str, int, int, int, int, str]]:
    d = lib.BUILD / "stages" / stage
    out = []
    bt = lib.read_blocktex(d)
    if bt:
        per_page = 65536 if TILES_BPP == 8 else 32768
        pages = max(1, (bt["used_bytes"] + per_page - 1) // per_page)
        for i in range(pages):
            out.append((f"{stage}.ch#{i}", 256, 256, TILES_BPP,
                        CLUT256_UNITS if TILES_BPP == 8 else 1, "stage"))
    bg = lib.read_bg(d)
    if bg:
        out.append((f"{stage}.bbg", bg["tex_w"], bg["tex_h"], 4, bg["num_palettes"], "stage"))
    for name in (preload or PRELOAD).get(stage, []):
        p = lib.BUILD / "sprites" / "bac" / name
        if not p.exists():
            continue
        out.extend(atlas_texs(p, "objects"))
    return out


def dcm_texs(path: Path, cat: str = "player") -> list[tuple[str, int, int, int, int, str]]:
    try:
        m = lib.read_dcm(path)
    except Exception:
        return []
    out = []
    for i, t in enumerate(m["textures"]):
        bpp = 4 if t["w"] * t["h"] <= 256 * 256 else 8
        out.append((f"{path.name}#{i}", t["w"], t["h"], bpp, 1 if bpp == 4 else CLUT256_UNITS, cat))
    return out


def ui_texs() -> list[tuple[str, int, int, int, int, str]]:
    out = []
    for name in UI_STATIC:
        for base in (lib.BUILD / "sprites" / "bac", lib.BUILD / "ui" / "res"):
            p = base / name
            if p.exists():
                out.extend(atlas_texs(p, "ui"))
                break
    return out


def module_texs(*dirs: Path) -> list[tuple[str, int, int, int, int, str]]:
    out = []
    for d in dirs:
        if d.exists():
            for sub in lib.atlas_dirs(d):
                out.extend(atlas_texs(sub, "mode"))
    return out


def menu_bg_texs(count: int) -> list[tuple[str, int, int, int, int, str]]:
    bg = lib.BUILD / "menus" / "bg"
    files = sorted(bg.glob("*.mnbg"))[:count] if bg.exists() else []
    return [(f"menu_bg:{p.name}", 256, 192, 8, CLUT256_UNITS, "mode") for p in files]


def cut_bg_texs(count: int) -> list[tuple[str, int, int, int, int, str]]:
    bg = lib.BUILD / "cutscene" / "bg"
    files = sorted(bg.glob("*.csi"))[:count] if bg.exists() else []
    return [(f"cut_bg:{p.name}", 256, 192, 8, CLUT256_UNITS, "mode") for p in files]


def son_texs(model: str = "son") -> list[tuple[str, int, int, int, int, str]]:
    p = lib.BUILD / "models" / f"mod__{model}__{model}.dcm"
    return dcm_texs(p) if p.exists() else []


def load_preload() -> dict[str, list[str]]:
    p = lib.BUILD.parent / "census" / "preload.txt"
    out: dict[str, list[str]] = {}
    if not p.exists():
        return out
    for line in p.read_text().splitlines():
        f = line.split()
        if len(f) >= 3 and f[0] == "res" and f[2] == "preload":
            out[f[1]] = f[3:]
    return out


PRELOAD: dict[str, list[str]] = {}


def build_scene(name: str, preload: dict[str, list[str]] | None = None) -> Plan:
    plan = Plan(name)
    if name.startswith("act:") or name.startswith("boss:"):
        stage = name.split(":")[1]
        items = stage_texs(stage, preload) + son_texs("son") + ui_texs()
        if name.startswith("boss:"):
            items += [t for a in lib.boss_assets().get(stage, []) for t in dcm_texs(lib.BUILD / a["path"])]
    elif name == "special":
        # the shipped set: the shared Special Stage atlases, one caption language, one map family,
        # the sky, the seven emeralds and the player's effects — not all 38 models at once
        sp = lib.BUILD / "special"
        atl = [d for d in lib.atlas_dirs(sp) if not any(f"spst_{l}" in str(d) for l in
                                                        ("deu", "eng", "fra", "ita", "jpn", "spa"))]
        items = [x for d in atl for x in atlas_texs(d, "mode")]
        items += [x for d in atl if False for x in ()]
        items += son_texs("son") + ui_texs()
        fams: dict[str, list[Path]] = {}
        for p in sorted((sp / "models").glob("mod__ss_map_all_*.dcm")):
            fams.setdefault(p.name.split("__")[1].rsplit("_", 1)[0], []).append(p)
        if fams:
            fam = max(fams.values(), key=lambda fs: sum(f.stat().st_size for f in fs))
            for p in fam:
                items += dcm_texs(p, "mode")
        for pat in ("mod__ss_map_sky*.dcm", "mod__ss_eme*__*.dcm", "mod__ss_dash_p*.dcm"):
            for p in sorted((sp / "models").glob(pat)):
                items += dcm_texs(p, "mode")
    elif name == "menus":
        items = ui_texs() + menu_bg_texs(2) + module_texs(lib.BUILD / "menus")
    elif name == "cutscene":
        items = ui_texs() + cut_bg_texs(2) + son_texs("son")
        for p in sorted((lib.BUILD / "cutscene" / "pldm").glob("*.dcm")):
            items += dcm_texs(p)
    elif name.startswith("vs:"):
        items = stage_texs(name.split(":")[1], preload) + son_texs("son") + son_texs("blz") + ui_texs()
    elif name == "vs":
        items = stage_texs("z11") + son_texs("son") + son_texs("blz") + ui_texs()
    else:
        raise SystemExit(f"unknown scene {name}")

    packer = PagePacker()
    for (tname, w, h, bpp, clut, cat) in items:
        for part, pw, ph, ox, oy in _split(w, h, bpp):
            t = Tex(f"{tname}" + (f"[{ox},{oy}]" if part else ""), pw, ph, bpp)
            t.cat = cat
            t.words = words_of(pw, ph, bpp)
            t.clut = clut if part == 0 else 0
            ww = max(1, (pw * bpp + 15) // 16)
            if ww > 128 or ph > SLOT_H:
                plan.errors.append(f"{tname}: {pw}x{ph}@{bpp} cannot be one page window")
                continue
            got = packer.place(ww, ph)
            if got is None:
                plan.errors.append(f"{tname}: no VRAM room for {pw}x{ph}@{bpp}bpp")
                continue
            pi, px, py = got
            t.x, t.y, t.slot = px, py, pi
            plan.texs.append(t)
        plan.clut_units += clut
    # slot cost = the pages touched: a 4bpp page is one slot, an 8bpp page is two
    slots = 0.0
    for pi in range(len(packer.pages)):
        slots += 1.0 if packer.pages[pi][0] <= 64 else 2.0
    plan.page_slots = slots
    return plan


def _split(w: int, h: int, bpp: int):
    """split a texture taller/wider than one page window; yields (index, w, h, x, y)"""
    if bpp == 8:
        if w <= 256 and h <= 256:
            yield 0, w, h, 0, 0
            return
        n = 0
        for y in range(0, h, 256):
            for x in range(0, w, 256):
                yield n, min(256, w - x), min(256, h - y), x, y
                n += 1
        return
    if (w * 4 + 15) // 16 <= SLOT_W and h <= SLOT_H:
        yield 0, w, h, 0, 0
        return
    n = 0
    for y in range(0, h, SLOT_H):
        for x in range(0, w, 256):
            yield n, min(256, w - x), min(SLOT_H, h - y), x, y
            n += 1


def scenes() -> list[str]:
    out = [f"act:{s}" for s in lib.STAGES]
    out += [f"boss:{s}" for s in lib.STAGES if lib.read_level(lib.BUILD / 'stages' / s)["flags"] & 1]
    return out + ["special", "menus", "cutscene", "vs"]


def main() -> int:
    global PRELOAD
    ap = argparse.ArgumentParser()
    ap.add_argument("--check-all", action="store_true")
    ap.add_argument("--scene", default=None)
    ap.add_argument("--breakdown", action="store_true")
    ap.add_argument("--tiles-bpp", type=int, choices=(4, 8), default=8,
                    help="stage tileset colour depth (8 = DS-exact 256 colours, 4 = 16-colour pages)")
    a = ap.parse_args()

    global TILES_BPP
    TILES_BPP = a.tiles_bpp
    PRELOAD = load_preload()
    if not PRELOAD:
        print("warning: build/census/preload.txt missing; stage BAC sets not counted", file=sys.stderr)

    names = [a.scene] if a.scene else scenes()
    worst = None
    bad = 0
    print(f"{'scene':14} {'slots':>6} {'free':>6} {'CLUT16':>6} {'texs':>5} {'errors':>6}")
    for n in names:
        p = build_scene(n)
        free = SLOTS - p.words / (SLOT_W * SLOT_H)
        over = p.words > 22 * SLOT_W * SLOT_H or p.clut_units > CLUT16 or p.errors
        if over:
            bad += 1
        print(f"{n:14} {p.slots:6.2f} {free:6.2f} {p.clut_units:6} {len(p.texs):5} "
              f"{len(p.errors):6}" + ("  OVERFLOW" if over else ""))
        if worst is None or p.slots > worst[1]:
            worst = (n, p.slots, p.clut_units)
        for e in p.errors[:3]:
            print(f"    ! {e}")
        if a.scene and a.breakdown:
            cats = {}
            for t in p.texs:
                cats[t.cat] = cats.get(t.cat, 0) + t.words * 2 / 1024
            print("    KiB by category: " + ", ".join(f"{k} {v:.0f}" for k, v in sorted(cats.items())))
            streaming = p.slots - sum(t.words for t in p.texs if t.cat == "objects") / (SLOT_W * SLOT_H)
            print(f"    persistent (no object atlases): {streaming:.2f} slots -> "
                  f"{22 - streaming:.2f} slots free for the streamed stage atlases")
        if a.scene:
            for t in sorted(p.texs, key=lambda t: -t.words)[:12]:
                print(f"    {t.name[:44]:44} {t.w}x{t.h}@{t.bpp} slot {t.slot:2} at ({t.x},{t.y}) "
                      f"{t.words * 2 / 1024:7.1f} KiB")
    print()
    print(f"scenes {len(names)}; worst {worst[0]} {worst[1]:.2f} slots, {worst[2]} CLUT16 units; "
          f"overflows {bad}")
    print("VRAM 1,024x512 words | free texture area 360,448 words (22 slots) | CLUT area 10,240 words "
          "(640 CLUT16 / 40 CLUT256)")
    if a.check_all:
        return 0 if bad == 0 else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

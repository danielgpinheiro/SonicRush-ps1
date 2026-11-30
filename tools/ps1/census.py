#!/usr/bin/env python3
"""P02/WP1: static per-stage and per-model census of the converted data.

Answers, for every stage: how big the map is, how many placed objects / rings / decorations it holds, how
many tiles the two layers address, how large the tileset really is, and how the background maps to PS1 VRAM.
For the models: joints, vertices, triangles, quads and textures of every .dcm the player and the bosses use.

Usage:
  python3 tools/ps1/census.py                 human tables to stdout
  python3 tools/ps1/census.py --json PATH     also write the raw numbers
"""
from __future__ import annotations

import argparse
import json
from collections import Counter

import census_lib as lib


def stage_rows() -> list[dict]:
    rows = []
    for s in lib.STAGES:
        d = lib.BUILD / "stages" / s
        lv = lib.read_level(d)
        bt = lib.read_blocktex(d)
        bg = lib.read_bg(d)
        row = {
            "stage": s, "zone": lv["zone"], "act": lv["act"], "boss": bool(lv["flags"] & 1),
            "w_blocks": lv["width_blocks"], "h_blocks": lv["height_blocks"],
            "blocks": lv["num_blocks"], "chars": lv["num_chars"],
            "objects": lv["num_objects"], "rings": lv["num_rings"], "decor": lv["num_decor"],
            "layer_a_words": lv["layer_a_words"], "layer_b_words": lv["layer_b_words"],
            "level_bytes": lv["bytes"],
            "tileset_bytes": bt["used_bytes"] if bt else 0,
            "tileset_ps1_8bpp": lib.ps1_bytes(256, 256, 8) if bt else 0,
            "bg_tex": (bg["tex_w"], bg["tex_h"]) if bg else None,
            "bg_palettes": bg["num_palettes"] if bg else 0,
            "bg_ps1_4bpp": lib.ps1_bytes(bg["tex_w"], bg["tex_h"], 4) if bg else 0,
        }
        rows.append(row)
    return rows


def model_rows() -> list[dict]:
    names = ["son", "blz"]
    out = []
    for n in names:
        p = lib.BUILD / "models" / f"mod__{n}__{n}.dcm"
        if p.exists():
            m = lib.read_dcm(p)
            m["file"] = str(p.relative_to(lib.BUILD))
            m["role"] = n
            out.append(m)
    for stage, assets in sorted(lib.boss_assets().items()):
        for a in assets:
            m = a["dcm"]
            m["file"] = a["path"]
            m["role"] = stage
            out.append(m)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=None)
    a = ap.parse_args()

    rows = stage_rows()
    models = model_rows()
    print(f"{'stage':5} {'boss':4} {'map':>9} {'obj':>4} {'ring':>5} {'decor':>5} {'tiles':>6} "
          f"{'setKiB':>7} {'bg':>9} {'bg4KiB':>7}")
    for r in rows:
        print(f"{r['stage']:5} {'boss' if r['boss'] else 'act ':4} "
              f"{r['w_blocks']:4}x{r['h_blocks']:<4} {r['objects']:4} {r['rings']:5} {r['decor']:5} "
              f"{r['blocks']:6} {r['tileset_bytes'] / 1024:7.1f} "
              f"{(str(r['bg_tex'][0]) + 'x' + str(r['bg_tex'][1])) if r['bg_tex'] else '-':>9} "
              f"{r['bg_ps1_4bpp'] / 1024:7.1f}")
    acts = [r for r in rows if not r["boss"]]
    print()
    print(f"stages {len(rows)} ({len(acts)} acts, {len(rows) - len(acts)} boss arenas); "
          f"max objects {max(r['objects'] for r in rows)} (act {max(r['objects'] for r in acts)}), "
          f"max decor {max(r['decor'] for r in rows)} (act {max(r['decor'] for r in acts)}), "
          f"max tileset {max(r['tileset_bytes'] for r in rows) / 1024:.1f} KiB, "
          f"max bg {max((r['bg_ps1_4bpp'] for r in rows), default=0) / 1024:.1f} KiB at 4bpp")
    planes = Counter((r["bg_tex"] or (0, 0)) for r in rows)
    print("bg sizes:", dict(planes))

    print()
    print(f"{'role':6} {'file':44} {'joints':>6} {'verts':>6} {'tris':>6} {'quads':>6} {'tex':>4} {'texKiB':>7}")
    worst = None
    for m in models:
        if m["role"] not in ("son", "blz") and not m["file"].startswith("models/mod__"):
            continue
        texk = sum(lib.ps1_bytes(t["w"], t["h"], 4) for t in m["textures"]) / 1024
        print(f"{m['role'][:6]:6} {m['file'][:44]:44} {m['joints']:6} {m['verts']:6} {m['tris']:6} "
              f"{m['quads']:6} {len(m['textures']):4} {texk:7.1f}")
        if worst is None or m["tris"] + 2 * m["quads"] > worst[1]:
            worst = (m["file"], m["tris"] + 2 * m["quads"])
    print(f"heaviest model: {worst[0]} -> {worst[1]} GTE triangles")

    if a.json:
        with open(a.json, "w") as f:
            json.dump({"stages": rows, "models": models}, f, indent=1)
        print(f"\nwrote {a.json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

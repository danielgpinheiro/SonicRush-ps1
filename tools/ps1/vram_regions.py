#!/usr/bin/env python3
"""P02/WP1+WP2: the streamed (per-region) VRAM requirement of every act.

The stage preload the Dreamcast port uses is "every atlas any placed object could load" (8 MB VRAM). On PS1
the 704 KiB texture area forces the DS's own scheme: the stage pack holds what the camera's neighbourhood
needs, and loads the rest from the disc per 256-pixel map region (level.bin's region grid). This tool prices
that scheme exactly:

 1. the oracle's 28 act replays give the camera path (P01 traces, cam_x/cam_y per tick);
 2. every camera sample becomes a 3x3 set of 256-pixel regions (the 768x768 window that contains the
    320x240 screen), deduplicated per stage;
 3. `test_coverage COV_SETS=1 OBJ_REGION9=...` reports, per set, the exact atlas list the object manager
    preloads for the placements inside those regions (`objects_region_select`, obj_manager.c);
 4. each set is packed with the persistent textures (tileset, background, player, UI) by vram_plan's packer
    and priced against the 22 slots / 640 CLUT16.

Usage:
  tools/ps1/oracle_run.sh --acts-only          # (re)create build/oracle/acts/*.trace
  python3 tools/ps1/vram_regions.py            # table
  python3 tools/ps1/vram_regions.py --check    # exit 1 if a set does not fit
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

import census_lib as lib
import vram_plan as vp

COV = lib.BUILD / "objects" / "test_coverage"
TRACES = lib.BUILD.parent / "oracle" / "acts"
SAMPLE = 30                  # every half second of game time


def camera_regions(stage: str, chara: int, cols: int, rows: int) -> list[tuple[int, ...]]:
    p = TRACES / f"{stage}_{chara}.trace"
    if not p.exists():
        return []
    sets = set()
    for n, line in enumerate(p.read_text().splitlines()):
        if line.startswith("#") or n % SAMPLE:
            continue
        f = line.split()
        if len(f) < 18:
            continue
        cx, cy = int(f[15]) >> 8, int(f[16]) >> 8        # 8.8 subpixel -> pixels
        gx, gy = cx // 256, cy // 256
        ids = []
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                x, y = gx + dx, gy + dy
                if 0 <= x < cols and 0 <= y < rows:
                    ids.append(y * cols + x)
        sets.add(tuple(sorted(ids)))
    return sorted(sets)


def preload_sets(stage: str, sets: list[tuple[int, ...]]) -> dict[int, list[str]]:
    env_sets = ";".join(" ".join(str(r) for r in s) for s in sets)
    out = subprocess.run([str(COV.relative_to(lib.ROOT)), "build/dreamcast/player", "build/dreamcast/objects",
                          "build/dreamcast/sprites/bac", "build/dreamcast/stages", stage],
                         cwd=str(lib.ROOT),
                         capture_output=True, text=True,
                         env=dict(os.environ, COV_RES="1", COV_SETS="1", OBJ_REGION9=env_sets))
    res = {}
    for line in out.stdout.splitlines():
        f = line.split()
        if len(f) >= 4 and f[0] == "res" and f[1] == stage and f[2].startswith("set"):
            res[int(f[2][3:])] = f[3:]
    return res


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--tiles-bpp", type=int, choices=(4, 8), default=8,
                    help="stage tileset depth passed to vram_plan (4 halves z31's 128 KiB tileset)")
    a = ap.parse_args()
    vp.TILES_BPP = a.tiles_bpp

    if not COV.exists():
        print("build the coverage harness first: make -C dreamcast/game/objects "
              "../../../build/dreamcast/objects/test_coverage", file=sys.stderr)
        return 2
    if not TRACES.exists():
        print("run tools/ps1/oracle_run.sh --acts-only first (camera traces)", file=sys.stderr)
        return 2

    bad = 0
    print(f"{'stage':6} {'sets':>4} {'worst':>6} {'free':>6} {'CLUT16':>6} {'atlases':>7}  verdict")
    for stage in lib.STAGES:
        lv = lib.read_level(lib.BUILD / "stages" / stage)
        sets = []
        for ch in (0, 1):
            sets += camera_regions(stage, ch, lv["region_cols"], lv["region_rows"])
        sets = sorted(set(sets))
        if not sets or not (lv["flags"] & 1) == 0:
            continue
        per = preload_sets(stage, sets)
        worst = (0.0, 0, 0)
        for i in sorted(per):
            pl = {stage: per[i]}
            plan = vp.build_scene(f"act:{stage}", preload=pl)
            if plan.slots > worst[0]:
                worst = (plan.slots, plan.clut_units, len(per[i]))
        over = worst[0] > 22 or worst[1] > 640
        bad += 1 if over else 0
        print(f"{stage:6} {len(sets):4} {worst[0]:6.2f} {22 - worst[0]:6.2f} {worst[1]:6} {worst[2]:7}  "
              + ("OVERFLOW" if over else "fits"))
    # the other modes: their resident sets are fixed, so the full-scene model is the shipped one
    print()
    print(f"{'mode':10} {'slots':>6} {'free':>6} {'CLUT16':>6}  verdict")
    modes = {}
    for name in ("special", "menus", "cutscene"):
        plan = vp.build_scene(name)
        over = plan.slots > 22 or plan.clut_units > 640
        bad += 1 if over else 0
        modes[name] = (plan.slots, plan.clut_units)
        print(f"{name:10} {plan.slots:6.2f} {22 - plan.slots:6.2f} {plan.clut_units:6}  "
              + ("OVERFLOW" if over else "fits"))
    for stage in lib.STAGES:
        lv = lib.read_level(lib.BUILD / "stages" / stage)
        if not (lv["flags"] & 1):
            continue
        plan = vp.build_scene(f"boss:{stage}")
        over = plan.slots > 22 or plan.clut_units > 640
        bad += 1 if over else 0
        print(f"{'boss:' + stage:10} {plan.slots:6.2f} {22 - plan.slots:6.2f} {plan.clut_units:6}  "
              + ("OVERFLOW" if over else "fits"))
    # Battle Play: the act's per-region set plus the second player's textures
    vs_bad = []
    for stage in lib.STAGES:
        lv = lib.read_level(lib.BUILD / "stages" / stage)
        if lv["flags"] & 1:
            continue
        sets = sorted(set(sum((camera_regions(stage, ch, lv["region_cols"], lv["region_rows"])
                               for ch in (0, 1)), [])))
        per = preload_sets(stage, sets)
        worst = 0.0
        for i in sorted(per):
            plan = vp.build_scene(f"vs:{stage}", preload={stage: per[i]})
            worst = max(worst, plan.slots)
        if worst > 22:
            vs_bad.append((stage, worst))
    print(f"{'vs':10} " + (f"worst {max((w for _, w in vs_bad), default=0):.2f}" if vs_bad else "all fits"))
    if vs_bad:
        bad += 1
        for st, w in vs_bad:
            print(f"  vs {st}: {w:.2f} slots OVERFLOW")
    print()
    print(f"scenes: 14 act streams, {len(lib.STAGES)} stages, 3 modes, 7 bosses, vs; overflows {bad}")
    return (0 if bad == 0 else 1) if a.check else 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""P02/WP1: the dynamic census the P01 oracle can price today, and the camera poses for the renderer.

Per act (28 certified replays, SRT2 traces):
  * max live object-pool tasks (objects + decorations share the 384-entry pool) and max model objects,
  * the per-frame 2D prim ceiling: 320x240 / 16x16 = 21x16 = 336 coalesced BG cells per layer, x2 layers,
    plus BG1, plus the traced player model's GTE triangles,
  * 20 evenly spaced camera poses written to tests/ps1/poses/<stage>_<chara>.txt for P05/P06's renderer
    measurements (the module suites for bosses/Special Stages do not expose a camera yet: their poses are
    written by P06's renderer, noted in the P02 report).

Usage:
  python3 tools/ps1/draw_census.py [--json PATH]
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import census_lib as lib

TRACES = lib.BUILD.parent / "oracle" / "acts"
POSES = lib.ROOT / "tests" / "ps1" / "poses"
POSES_PER_ACT = 20
CELL = 16
SCREEN_W, SCREEN_H = 320, 240


def rows() -> list[dict]:
    out = []
    for p in sorted(TRACES.glob("*_*.trace")):
        stage, ch = p.stem.split("_")
        ticks = 0
        tasks = models = 0
        last = None
        cam_x = cam_y = 0
        for line in p.read_text().splitlines():
            if line.startswith("#"):
                continue
            f = line.split()
            if len(f) < 20:
                continue
            ticks += 1
            tasks = max(tasks, int(f[19]))
            models = max(models, int(f[18]))
            last = f
        if last:
            cam_x, cam_y = int(last[15]) >> 8, int(last[16]) >> 8
        out.append({"stage": stage, "chara": int(ch), "ticks": ticks, "max_tasks": tasks,
                    "max_models": models, "end_x": cam_x, "end_y": cam_y})
    return out


def poses() -> int:
    POSES.mkdir(parents=True, exist_ok=True)
    n = 0
    for p in sorted(TRACES.glob("*_*.trace")):
        stage, ch = p.stem.split("_")
        lines = [l for l in p.read_text().splitlines() if not l.startswith("#")]
        if len(lines) < POSES_PER_ACT:
            continue
        step = len(lines) // POSES_PER_ACT
        out = [f"# {stage} chara {ch}: tick cam_x cam_y player_x player_y tasks",
               "# pixels are 8.8 fixed point; cam is the traced player's camera (P01 trace)"]
        for i in range(POSES_PER_ACT):
            f = lines[i * step].split()
            out.append(f"{i * step} {f[15]} {f[16]} {f[2]} {f[3]} {f[19]}")
        (POSES / f"{stage}_{ch}.txt").write_text("\n".join(out) + "\n")
        n += 1
    return n


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=None)
    a = ap.parse_args()
    if not TRACES.exists():
        print("run tools/ps1/oracle_run.sh --acts-only first")
        return 2
    r = rows()
    son = lib.read_dcm(lib.BUILD / "models" / "mod__son__son.dcm")
    blz = lib.read_dcm(lib.BUILD / "models" / "mod__blz__blz.dcm")
    tris = {"son": son["tris"] + 2 * son["quads"], "blz": blz["tris"] + 2 * blz["quads"]}
    cells = (SCREEN_W // CELL + 2) * (SCREEN_H // CELL + 2)      # +1 cell margin each side
    print(f"2D ceiling: {cells} coalesced 16x16 cells per layer -> {2 * cells} SPRT_16 for two layers")
    print(f"{'act':7} {'ticks':>6} {'tasks':>6} {'models':>7} {'GTE tris':>9}")
    worst = (0, 0)
    for x in r:
        t = tris["son" if x["chara"] == 0 else "blz"]
        print(f"{x['stage'] + '_' + str(x['chara']):7} {x['ticks']:6} {x['max_tasks']:6} "
              f"{x['max_models']:7} {t:9}")
        worst = (max(worst[0], x["max_tasks"]), max(worst[1], x["max_models"]))
    n = poses()
    print(f"\nworst pool: {worst[0]} tasks, {worst[1]} models (pool 384); "
          f"D8 pools ask Obj[128] + ObjDecor[192] = 320 -> "
          f"{'fits' if worst[0] <= 320 else 'OVER'}")
    print(f"poses: {n} files x {POSES_PER_ACT} in {POSES.relative_to(lib.ROOT)}")
    if a.json:
        Path(a.json).write_text(json.dumps({"acts": r, "gte_tris": tris}, indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

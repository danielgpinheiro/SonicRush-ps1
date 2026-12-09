#!/usr/bin/env python3
"""P15 step 4: one PS1 3D pack per cutscene scene (PlayerDemo 1..43, TransformDemo 0..4).

The host cutscene test (build/dreamcast/cutscene/test_cutscene, CS_LOADLOG=1) lists the .dcm / .dca / .dcv files
each scene loads (cs_model_load / cs_anim_load); each list becomes a boss-format RPAK (pack_boss.build_boss_pak with
key 'cs': MDLH..VISB + MTPG/MTPL, no BDAT) that the cutscene's cs_3d PS1 twin loads through the boss runtime.

    pack_cs3d.py OUTDIR [--stride N] [--only player1,transform0]

Writes OUTDIR/PD<NN>.PAK, OUTDIR/TR<N>.PAK. The packs hold converted game data: never commit them.
"""
import os
import subprocess
import sys
from collections import OrderedDict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pack_boss  # noqa: E402


def scene_sets() -> "OrderedDict[str, list[str]]":
    exe = ROOT / "build/dreamcast/cutscene/test_cutscene"
    env = dict(os.environ, CS_LOADLOG="1")
    out = subprocess.run([str(exe), "build/dreamcast/cutscene", "build/dreamcast/sprites/bac", "build/dreamcast/models"],
                         cwd=ROOT, env=env, capture_output=True, text=True)
    if "csdemo" not in out.stdout:
        raise SystemExit(f"pack_cs3d: the host test listed no scenes (exit {out.returncode}): {out.stderr[-400:]}")
    sets: "OrderedDict[str, list[str]]" = OrderedDict()
    cur = None
    for line in out.stdout.splitlines():
        t = line.split()
        if len(t) == 3 and t[0] == "csdemo":
            cur = t[1] + t[2]
            sets.setdefault(cur, [])
        elif len(t) == 3 and t[0] == "csload" and cur and t[2] not in sets[cur]:
            sets[cur].append(t[2])
    return sets


def pack_name(scene: str) -> str:
    if scene.startswith("player"):
        return f"PD{int(scene[6:]):02d}.PAK"
    return f"TR{int(scene[9:])}.PAK"


def main() -> None:
    a = sys.argv[1:]
    if not a:
        raise SystemExit(__doc__)
    outdir = Path(a[0])
    stride = int(a[a.index("--stride") + 1]) if "--stride" in a else 2
    only = set(a[a.index("--only") + 1].split(",")) if "--only" in a else None
    for scene, files in scene_sets().items():
        if scene.startswith("none") or (only and scene not in only):
            continue
        pack_boss.build_boss_pak("cs", outdir / pack_name(scene), stride=stride, files=files)


if __name__ == "__main__":
    main()

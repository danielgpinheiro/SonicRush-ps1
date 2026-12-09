#!/usr/bin/env python3
"""P15 step 4: one PS1 3D pack per cutscene scene (each PlayerDemo scene, TransformDemo 0..4).

The host cutscene test (build/dreamcast/cutscene/test_cutscene, CS_LOADLOG=1) names each scene's pack as the C code
asks for it (cs3d_scene: PD<NN>_<scene>.PAK, TR<N>.PAK) and lists the .dcm / .dca / .dcv files it then loads
(cs_model_load / cs_anim_load); a PlayerDemo's scenes play one after another, each released before the next loads,
so one pack holds one scene; each list becomes a boss-format RPAK (pack_boss.build_boss_pak with
key 'cs': MDLH..VISB + MTPG/MTPL, no BDAT) that the cutscene's cs_3d PS1 twin loads through the boss runtime.

    pack_cs3d.py OUTDIR [--stride N] [--only PD01_0.PAK,TR0.PAK]

Writes OUTDIR/PD<NN>_<S>.PAK, OUTDIR/TR<N>.PAK and their bundle OUTDIR/CS3D.BIN (the disc file). The packs hold converted game data: never commit them.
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
            cur = None   # the files that follow belong to the scene the demo names next (csscene)
        elif len(t) == 2 and t[0] == "csscene":
            cur = t[1]
            sets.setdefault(cur, [])
        elif len(t) == 3 and t[0] == "csload" and cur and t[2] not in sets[cur]:
            sets[cur].append(t[2])
    return sets


def main() -> None:
    a = sys.argv[1:]
    if not a:
        raise SystemExit(__doc__)
    outdir = Path(a[0])
    stride = int(a[a.index("--stride") + 1]) if "--stride" in a else 2
    only = set(a[a.index("--only") + 1].split(",")) if "--only" in a else None
    for scene, files in scene_sets().items():
        if only and scene not in only:
            continue
        pack_boss.build_boss_pak("cs", outdir / scene, stride=stride, files=files)
    write_bundle(outdir)


def write_bundle(outdir: Path) -> None:
    """CS3D.BIN: every pack in one disc file (FILES.TBL's resident table has 192 entries). Sector 0 is the index:
    "CS3D", u32 count, then per pack char name[16], u32 first sector, u32 size; each pack starts on a sector."""
    import struct
    packs = sorted(p for p in outdir.glob("*.PAK"))
    if 8 + 24 * len(packs) > 2048:
        raise SystemExit(f"pack_cs3d: {len(packs)} packs do not fit the one-sector index")
    index = bytearray(b"CS3D" + struct.pack("<I", len(packs)))
    body = bytearray()
    for p in packs:
        data = p.read_bytes()
        index += p.name.encode().ljust(16, b"\0") + struct.pack("<II", 1 + len(body) // 2048, len(data))
        body += data + b"\0" * (-len(data) % 2048)
    index += b"\0" * (2048 - len(index))
    (outdir / "CS3D.BIN").write_bytes(bytes(index) + bytes(body))


if __name__ == "__main__":
    main()

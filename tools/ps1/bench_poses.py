#!/usr/bin/env python3
"""Build POSES.BIN for the P05 stage benchmark: 3 stages x 20 P01 camera poses."""
import struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FILES = [("z11", 0), ("z21", 1), ("z41", 2)]
recs = []
for name, stage in FILES:
    lines = [l.split() for l in (ROOT / "tests" / "ps1" / "poses" / f"{name}_0.txt").read_text().splitlines()
             if l and not l.startswith("#")]
    for f in lines[:20]:
        recs.append(struct.pack("<BBHii", stage, 0, 0, int(f[1]), int(f[2])))
out = struct.pack("<IHH", 0x50425253, 1, len(recs)) + b"".join(recs)
Path(sys.argv[1]).write_bytes(out)
print(f"bench poses: {len(recs)} records, {len(out)} B")

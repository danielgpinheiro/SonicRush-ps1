#!/usr/bin/env python3
"""The long run before a release: the debug disc is left alone at its title for MINUTES of the console's time (95 by
default, some 10 minutes on this computer), on the windowless DuckStation with the SCPH-101 BIOS.

    soak.py [MINUTES]

It passes when the demos keep coming to the end, nothing was refused or dropped, and the memory and the stack that are
free in the second half are not less than in the first. Exit 0 = pass, 1 = fail, 2 = could not run.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tests/ps1/emu"), str(ROOT / "tests/ps1")]
import unittest  # noqa: E402

import emulib as emu  # noqa: E402


def main():
    minutes = float(sys.argv[1]) if len(sys.argv) > 1 else 95
    frames = int(minutes * 60 * 59.826)
    try:
        emu.tools()
        r = emu.scenario("soak_title", "card=0", frames)
    except unittest.SkipTest as e:
        print(f"soak: {e}")
        return 2
    bad = []
    if r.code:
        bad.append(f"the emulator ended with {r.code}")
    if not r.ram:
        bad.append("no memory at the end: the run did not reach its last frame")
    half = len(r.perf) // 2
    if half < 60:
        bad.append(f"only {len(r.perf)} [PERF] lines")
    else:
        for key, worst in (("peak", max), ("stackfree", min)):
            a, b = worst(p[key] for p in r.perf[4:half]), worst(p[key] for p in r.perf[half:])
            print(f"soak: {key}: first half {a}, second half {b}")
            if b > a if key == "peak" else b < a:
                bad.append(f"{key} goes on changing: {a}, then {b}")
    # a demo's act: its line in the log, and its place in it
    acts = [(i, m.group(1)) for i, l in enumerate(r.log) for m in [re.search(r"SRUSH core: (z\w\d/\w+) bound", l)] if m]
    print(f"soak: {minutes:g} minutes, {len(acts)} demos: {' '.join(sorted({a for _i, a in acts}))}")
    if len(acts) < minutes / 3:
        bad.append(f"only {len(acts)} demos")
    if acts and r.samples:
        moved = r.at("g_srCoreTick")
        last = [v for f, v in moved if f > frames - 60 * 180]
        if len(set(last)) < 30:
            bad.append("nothing moved in the last three minutes")
        for w in ("g_srChainOverflows", "g_srBlockMisses"):
            if r.at(w)[-1][1]:
                bad.append(f"{w} = {r.at(w)[-1][1]}")
    for m in r.find(r"(?i)crash|panic|exception|[1-9]\d* refused|stall|disc error"):
        bad.append(m.string[:160])
    for b in bad[:20]:
        print(f"soak: FAIL: {b}")
    print("soak: " + ("FAIL" if bad else "PASS"))
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main())

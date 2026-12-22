#!/usr/bin/env python3
"""Battle Play on the console against the host simulation, from a debug run's log.

usage: vs_parity.py RUN_LOG...
A race of SRDEBUG vs=zone,act,c1,c2,2 (both players the CPU) or of the menu's Vs CPU with player 1 standing (cpu 1) is
run again by build/dreamcast/vs/test_cpu -ps1 (make -C dreamcast/game/vs ../../../build/dreamcast/vs/test_cpu) with the
log's seed, and every "SRUSH vs <tick>" line must match: clock, both positions, rings and, where logged, the random
seed. The route files come from the disc folder of the last build (build/ps1/playmenudbg/iso).
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DC = os.path.join(ROOT, "build/dreamcast")
ISO = os.path.join(ROOT, "build/ps1/playmenudbg/iso")
LINE = re.compile(r"vs (\d+): clock (\d+) p1 (-?\d+),(-?\d+) r(-?\d+) p2 (-?\d+),(-?\d+) r(-?\d+)(?: rnd ([0-9a-f]{8}))?")


def check(path, sight=False):
    text = open(path, errors="replace").read()
    race = re.search(r"SRUSH vs: race z(\d)(\d) P1 (\w+) P2 (\w+) cpu (\d)", text)
    seed = re.search(r"SRUSH vs: CPU .*seed (\d+)", text)
    con = [m.groups() for m in LINE.finditer(text) if m[2] != "0"]
    if not race or not seed or not con:
        return f"{path}: no Vs CPU race in the log", False
    zone, act, c1, c2, cpu = race.groups()
    c2 = int(c2 == "Blaze")
    pre = int(con[0][0]) - int(con[0][1])
    # the clock stands once the race is decided: compare up to there
    con = [c for c in con if int(c[0]) - int(c[1]) == pre]
    last, clock = int(con[-1][0]), int(con[-1][1])
    rte = lambda c: os.path.join(ISO, f"Z{zone}{act}_{c}.RTP")
    cmd = ["vs/test_cpu", "stages", "player", "objects", "sprites/bac", f"z{zone}{act}", str(c2), rte(c2),
           "-seed", seed[1], "-ps1", str(pre), "-frames", str(clock + 1), "-every", "1"]
    if cpu == "2":
        # without its line (no room) player 1 follows by sight
        cmd += ["-p1sight"] if "P1 by sight" in text or sight else ["-p1", rte(1 - c2)]
    out = subprocess.run(cmd, cwd=DC, capture_output=True, text=True).stdout
    host = {m[0]: m for m in (x.groups() for x in LINE.finditer(out))}
    for c in con:
        h = host.get(c[0])
        n = 9 if c[8] else 8
        if h is None or c[:n] != h[:n]:
            return f"{path}: z{zone}{act} DIFFERS at tick {c[0]}: console {c[1:n]}, host {h and h[1:n]}", False
    return f"{path}: z{zone}{act} same as the host at {len(con)} points, to tick {last}", True


def main():
    ok = True
    for p in sys.argv[1:]:
        msg, good = check(p)
        print(msg)
        ok &= good
    return 0 if ok and len(sys.argv) > 1 else 1


if __name__ == "__main__":
    sys.exit(main())

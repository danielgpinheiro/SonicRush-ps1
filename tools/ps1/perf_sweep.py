#!/usr/bin/env python3
"""P19: the cost of every picture of a scene, from the debug disc on the windowless DuckStation.

    perf_sweep.py [-k TEXT] [--fast] [--same] [--worst N] [--json FILE] [--compare FILE] [--no-build]

The debug build keeps a record of the last 64 pictures (g_srFrameLog, ps1/demo.cpp); the emulator copies it once a second,
so every picture of a scene is counted. Lines are 63.56 us: 263 in a vertical blank. Scenes run with the interpreter, which
counts the instruction cache's misses (--fast: the recompiler, which does not: too good). One row a scene: pictures a
second and the worst second, without the loads between (their number is `waits` in the JSON); lines a picture, middle / 95 % /
worst; pictures that came late; the GPU's rest; the parts of the middle picture.

--same compares two builds: a late picture moves the inputs, so the same scene plays another run in a faster build. Here
the CPU runs 4 times as fast, no picture is late, every build plays the same run, and the row is the mean lines a picture
(times 4) with its parts.
"""
import argparse
import json
import os
import re
import statistics
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/ps1/emu"))
sys.path.insert(0, str(ROOT / "tests/ps1"))

REC = struct.Struct("<16H")
FIELDS = "frame late build tick draw d0 d1 d2 d3 d4 tail words prims vsyncs kind ticks".split()
SETTINGS = "CPU/ExecutionMode=Interpreter"
LOAD = 20       # vertical blanks: from here on a load behind a black screen (a restart takes 37 to 56), counted as a wait. The
                # slowest picture of play takes 4


def scenes():
    import test_emu_stages as st
    from emulib import tap
    out = {}
    for z, a, c in st.ACTS:
        out[st.name(z, a, c)] = (f"story={z},{a},{c} card=0", 4000, st.route(4000))
    for z, a, c in st.BOSSES:
        out[st.name(z, a, c)] = (f"story={z},2,{c} card=0 autopress=40", 12500 if z == 6 else 9500, "")
    press = "".join(tap(f, "Cross") for f in range(900, 2100, 40))
    out["extra"] = ("story=8,2,0 card=0", 5200, press + "2600:Up:1 2700:Up:0 2900:Down:1 3000:Down:0")
    for z, a, c in st.ACTS:
        if c == 0:
            out[f"cpu{z + 1}{a + 1}"] = (f"vs={z},{a},{z & 1},{1 - (z & 1)},1 card=0", 4500, "1200:Right:1")
            out[f"pads{z + 1}{a + 1}"] = (f"vs={z},{a},{z & 1},{1 - (z & 1)},0 card=0", 4500, "1200:Right:1 1200:2:Right:1")
    for n in range(7):
        out[f"special{n + 1}"] = (f"special={n},1 card=0", 6000, st.special_route())
    for c in (0, 1):
        out[f"transform{c}"] = (f"cutscene=4,{c},{c} card=0", 3000, "")
        out[f"demo{c + 1}"] = (f"cutscene=3,{c + 1},{c} card=0 autopress=60", 4000, "")
        out[f"ending{c}"] = (f"cutscene=6,0,{c} card=0 autopress=60", 6000, "")
    keys = [(1500, "L2"), (1500, "R2"), (1850, "Start"), (2550, "Cross"), (3100, "Right"), (3400, "Right"), (3700, "Left"),
            (4000, "Cross"), (5000, "Start"), (5300, "Circle"), (5500, "Cross"), (6900, "Circle")]
    out["menus"] = ("card=0 unlock=1", 7600, "".join(tap(f, b) for f, b in keys))
    return out


def kind_of(name):
    """(the scene's kind in g_srFrameLog, vertical blanks a picture should take)"""
    if name.startswith(("cpu", "pads")):
        return 3, 2
    for start, kind, want in (("special", 6, 1), ("transform", 5, 2), ("demo", 5, 2), ("ending", 5, 1), ("menus", 4, 1)):
        if name.startswith(start):
            return kind, want
    return (2, 2) if name == "extra" or name[2] == "3" else (1, 1)


def records(r):
    """every picture once, in order"""
    seen, last = {}, None
    for f, b in r.samples["g_srFrameLog"]:
        for rec in REC.iter_unpack(b):
            d = dict(zip(FIELDS, rec))
            if 0 < d["build"] < 3000:
                seen[d["frame"]] = (f, d)
    return [d for f, d in sorted(seen.values(), key=lambda x: x[1]["frame"])]


def row(r, kind, want):
    recs = [d for d in records(r) if d["kind"] == kind]
    recs = recs[60:]        # the first second still loads
    if len(recs) < 60:
        return None
    b = sorted(d["build"] for d in recs)
    v = [d["vsyncs"] for d in recs if d["vsyncs"] < LOAD]
    # pictures in each second of 60 vertical blanks
    secs, n, t = [], 0, 0
    for x in v:
        n, t = n + 1, t + x
        if t >= 60:
            secs.append(n * 60 / t)
            n = t = 0
    pct = lambda p: b[min(len(b) - 1, int(len(b) * p))]
    mid = {k: round(statistics.mean(d[k] for d in recs)) for k in ("tick", "d0", "d1", "d2", "d3", "d4", "words")}
    return {"pictures": len(recs), "waits": len(recs) - len(v), "fps": round(60 * len(v) / sum(v), 1), "worst_second": round(min(secs), 1),
            "p50": pct(.5), "p95": pct(.95), "p99": pct(.99), "max": b[-1], "late": sum(x > want for x in v),
            "tail": max(d["tail"] for d in recs), **mid}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-k", default="")
    ap.add_argument("--fast", action="store_true")
    ap.add_argument("--same", action="store_true")
    ap.add_argument("--worst", type=int, default=0, help="also print the N most expensive pictures of each scene")
    ap.add_argument("--json")
    ap.add_argument("--compare")
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--debug", default="", help="more SRDEBUG keys")
    ap.add_argument("--disc", help="a kept copy of build/ps1/playmenudbg (game.cue, game.bin, srush.elf) to measure instead")
    a = ap.parse_args()
    if a.no_build or a.disc:
        os.environ["REGRESS_NO_BUILD"] = "1"
    import emulib as emu
    if a.disc:
        emu.DEBUG = Path(a.disc).resolve()
    old = json.loads(Path(a.compare).read_text()) if a.compare else {}
    out = {}
    extra = "" if a.fast else SETTINGS
    if a.same:
        extra += " CPU/OverclockEnable=true CPU/OverclockNumerator=4 CPU/OverclockDenominator=1"
    print("scene       mean lines  (before)  | tick  stage objects player 3d ui" if a.same else
          "scene       fps  worst | lines p50  p95  p99  max | late  tail | tick   d0   d1   d2   d3   d4  words")
    for name, (debug, frames, inputs) in scenes().items():
        if not re.search(a.k, name):
            continue
        r = emu.scenario("perf_" + name.replace("/", "_"), f"{debug} {a.debug}", frames, inputs, watch="g_srFrameLog",
                         settings=extra + (" Pad2/Type=DigitalController" if name.startswith("pads") else ""))
        kind, want = kind_of(name)
        m = row(r, kind, want)
        if not m:
            print(f"{name:10s} no pictures (exit {r.code}): {r.log[-1:]}", flush=True)
            continue
        if a.same:
            recs = [d for d in records(r) if d["kind"] == kind][60:]
            m = {k: round(4 * statistics.mean(d[k] for d in recs), 1) for k in ("build", "tick", "d0", "d1", "d2", "d3", "d4")}
            m["pictures"] = len(recs)
            out[name] = m
            was = old.get(name)
            print(f"{name:10s} {m['build']:6.1f}  {'(%.1f)' % was['build'] if was else '':9s} | " +
                  "  ".join(f"{m[k]:5.1f}" + (f" ({m[k] - was[k]:+.1f})" if was else "") for k in ("tick", "d0", "d1", "d2", "d3", "d4")) +
                  f"  {m['pictures']}", flush=True)
            continue
        out[name] = m
        was = old.get(name)
        note = f"   was {was['fps']}, {was['p50']} / {was['p95']} / {was['max']}, late {was['late']}" if was else ""
        print(f"{name:10s} {m['fps']:4.1f}  {m['worst_second']:4.1f}  | {m['p50']:9d} {m['p95']:4d} {m['p99']:4d} {m['max']:4d} | {m['late']:4d} "
              f"{m['tail']:5d} | {m['tick']:4d} {m['d0']:4d} {m['d1']:4d} {m['d2']:4d} {m['d3']:4d} {m['d4']:4d} {m['words']:6d}{note}", flush=True)
        for d in sorted((d for d in records(r) if d["kind"] == kind), key=lambda d: -d["build"])[:a.worst]:
            print("          ", " ".join(f"{k}={d[k]}" for k in FIELDS))
    if a.json:
        Path(a.json).write_text(json.dumps(out, indent=1) + "\n")


if __name__ == "__main__":
    main()

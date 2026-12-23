#!/usr/bin/env python3
"""Proves the regression tests: puts each old bug back in a separate copy of the repository and checks that its test fails
with its own message, then that it passes again without the bug.

    tools/ps1/prove.py [REG_016 ...] [--tier host|build|emu]     (all entries of tests/ps1/rebreak.py by default)

The copy is a git worktree of HEAD, with the tests and tools as they are here, in the workspace's work/worktrees/, with a clone of build/ (no extra disk space);
nothing here is touched. It is removed at the end (--keep leaves it)."""
import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/ps1"))
from rebreak import BREAKS  # noqa: E402

WS = ROOT.parents[1]
BASE = WS / "work/worktrees/sonicrush-prove"      # laid out like the workspace, so that ../nugget and ../../emu are found
COPY = BASE / "ports/SonicRush-ps1"


def sh(*cmd, cwd=COPY, env=None):
    return subprocess.run([str(c) for c in cmd], cwd=cwd, capture_output=True, text=True, env=dict(os.environ, **(env or {})))


def make_copy():
    if not COPY.exists():
        COPY.parent.mkdir(parents=True, exist_ok=True)
        for src in [*WS.iterdir(), *(WS / "ports").iterdir()]:
            dst = BASE / src.relative_to(WS)
            if src.name not in ("ports", "work", ".git", ROOT.name) and not dst.is_symlink():
                dst.symlink_to(src.resolve())
        r = sh("git", "worktree", "add", "--detach", COPY, "HEAD", cwd=ROOT)
        if r.returncode:
            sys.exit(r.stderr)
    (COPY / "build").mkdir(exist_ok=True)
    for d in ("ps1", "dreamcast", "oracle"):
        if (ROOT / "build" / d).exists() and not (COPY / "build" / d).exists():
            sh("cp", "-cRp", ROOT / "build" / d, COPY / "build" / d)
    for d in ("extract/eur",):
        if (ROOT / d).exists() and not (COPY / d).exists():
            (COPY / d).symlink_to(ROOT / d)


def run_test(name, tier, only=""):
    """{test: (state, text)}"""
    out = COPY / "build/prove.json"
    out.unlink(missing_ok=True)
    r = sh("python3", "tools/ps1/regress.py", "full" if tier == "emu" else "fast", "--no-build", "-k", name, "--json", out,
           env={"REGRESS_NO_BUILD": "1", "REGRESS_SCENES": only})
    if not out.exists():
        return {name: ("ERROR", r.stdout[-400:] + r.stderr[-400:])}
    return {x["test"].rsplit(".", 1)[-1]: (x["state"], x["why"]) for x in json.loads(out.read_text())}


def build(kinds):
    for k in kinds:
        r = sh("tools/ps1/mkdisc.sh", k, env={"SRDEBUG": "#regress#" + "#" * 1971} if k.endswith("dbg") else {})
        if r.returncode:
            return (r.stdout + r.stderr)[-600:]
    return ""


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("only", nargs="*")
    ap.add_argument("--tier", choices=("host", "build", "emu"))
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    make_copy()
    # what an interrupted run left behind
    sh("git", "checkout", "--", "ps1", "dreamcast", "tools")
    for d in ("tests/ps1/", "tools/ps1/"):
        sh("rsync", "-a", f"{ROOT / d}/", COPY / d)
    bad = 0
    for b in BREAKS:
        test, tier, what = b["test"], b.get("tier", "host"), b["bug"]
        if (a.only and not any(o in test for o in a.only)) or (a.tier and a.tier != tier):
            continue
        t0 = time.monotonic()
        saved = {}
        note = ""
        for path, old, new in b.get("edits", []):
            p = COPY / path
            s = p.read_text()
            saved.setdefault(p, s.encode())
            if s.count(old) < 1:
                note = f"cannot put the bug back: {path} no longer has {old[:60]!r}"
                break
            p.write_text(s.replace(old, new))
        if not note and "data" in b:
            path, change = b["data"]
            p = COPY / path
            saved[p] = p.read_bytes()
            p.write_bytes(change(saved[p]))
        kinds = b.get("build", ["playmenudbg"] if tier == "emu" else ["playmenu"] if tier == "build" else [])
        if not note and kinds:
            note = build(kinds)
            if note and re.search(b.get("build_fails", "(?!)"), note):          # the build itself refuses the bug
                print(f"PROVEN   {test}: {what}: the build stops: {re.search(b['build_fails'], note).group(0)[:100]}", flush=True)
                note = "-"
        if not note:
            got = run_test(test, tier, b.get("only", ""))
            want = b.get("fails") or "REG[-_]" + re.search(r"REG_(\d+)", test).group(1)
            hit = [w for s, w in got.values() if s == "FAIL" and re.search(want, w)]
            if hit:
                print(f"PROVEN   {test}: {what}: {hit[0].splitlines()[0][:170]}", flush=True)
            else:
                note = f"the test does not see it: {[(s, w[:200]) for s, w in got.values()]}"
        if note and note != "-":
            bad += 1
            print(f"UNPROVEN {test}: {what}: {note}", flush=True)
        for p, s in saved.items():
            p.write_bytes(s)
        # without the bug again. The build and emulator tiers build for minutes: there the pass is the last full run's
        ok = run_test(test, tier) if tier == "host" else {}
        for t, (s, w) in ok.items():
            if s not in ("PASS", "KNOWN"):
                bad += 1
                print(f"UNPROVEN {t}: it does not pass without the bug: {s} {w[:300]}", flush=True)
        if a.only:
            print(f"         {time.monotonic() - t0:.0f} s")
    if not a.keep:
        sh("git", "worktree", "remove", "--force", COPY, cwd=ROOT)
        for d in (COPY.parent, BASE):
            for p in d.iterdir():
                if p.is_symlink():
                    p.unlink()
            d.rmdir()
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""The regression tests of this port (docs/ps1/REGRESSIONS.md).

    make -C ps1 test          = tools/ps1/regress.py fast     build, data and unit checks on this computer (about a minute)
    make -C ps1 test-full     = tools/ps1/regress.py full     the same, the host suites and every emulator scenario

    tools/ps1/regress.py fast|full [-k TEXT] [-j N] [--no-build] [--strict] [--json FILE]

-k: only tests whose name contains TEXT ("REG_031"). --no-build: test the discs that are there. --strict: a test that
cannot run (no emulator, no converted game data) counts as a failure. Exit 1 when something failed, 0 otherwise.
KNOWN = an open bug whose test fails as expected; when it passes, the run fails: the entry must be updated.
NOT RUN is never a pass: the summary lists each one with its reason."""
import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
T = ROOT / "tests/ps1"
sys.path[:0] = [str(T), str(T / "emu"), str(ROOT / "tools/ps1")]
HOST_SUITES = ["player", "objects", "camera", "cutscene", "ui", "save", "sound", "demo", "boss", "special", "menus"]


def flat(suite):
    for t in suite:
        if isinstance(t, unittest.TestSuite):
            yield from flat(t)
        else:
            yield t


def names(folder, pattern):
    return [t.id() for t in flat(unittest.TestLoader().discover(str(folder), pattern, str(folder)))]


class Result(unittest.TestResult):
    def __init__(self):
        super().__init__()
        self.rows, self.bad, self.t = [], {}, 0

    def startTest(self, test):
        super().startTest(test)
        self.t = time.monotonic()
        self.state = ("PASS", "")

    def note(self, state, err):
        text = "".join(str(err[1])).strip() if isinstance(err, tuple) else str(err)
        if state == "ERROR":
            text = f"{err[0].__name__}: {text}"
        if self.state[0] in ("FAIL", "ERROR"):
            text = self.state[1] + "\n" + text
        self.state = (state, text[:3000])

    def addFailure(self, test, err):
        self.note("FAIL", err)

    def addError(self, test, err):
        self.note("ERROR", err)

    def addSubTest(self, test, sub, err):
        if err:
            what = "FAIL" if issubclass(err[0], AssertionError) else "ERROR"
            self.note(what, (err[0], f"[{sub._message}] {err[1]}"))

    def addSkip(self, test, reason):
        if self.state[0] not in ("FAIL", "ERROR"):
            self.state = ("KNOWN" if reason.startswith("KNOWN FAILURE") else "NOT RUN", reason)

    def stopTest(self, test):
        row = {"test": test.id(), "state": self.state[0], "why": self.state[1], "s": round(time.monotonic() - self.t, 2)}
        print("@@" + json.dumps(row), flush=True)


def worker(ids):
    unittest.defaultTestLoader.loadTestsFromNames(ids).run(Result())


def run_group(ids):
    r = subprocess.run([sys.executable, __file__, "--worker", *ids], cwd=ROOT, capture_output=True, text=True)
    rows = [json.loads(l[2:]) for l in r.stdout.splitlines() if l.startswith("@@")]
    done = {x["test"] for x in rows}
    # a test that is not reported (setUpClass, an import fault, a crash) is a failure, never silence
    for i in ids:
        if i not in done:
            rows.append({"test": i, "state": "ERROR", "why": f"did not run to its end (exit {r.returncode}): {r.stderr[-800:]}", "s": 0})
    return rows


def command(name, cmd, env=None):
    t = time.monotonic()
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, env=dict(os.environ, **(env or {})))
    out = (r.stdout + r.stderr).strip()
    state = "PASS" if r.returncode == 0 else "NOT RUN" if r.returncode == 2 and "NOT RUN" in out else "FAIL"
    return {"test": name, "state": state, "why": "" if state == "PASS" else out[-1500:], "s": round(time.monotonic() - t, 2)}


def show(row, quiet):
    if row["state"] != "PASS" or not quiet:
        print(f"{row['state']:8} {row['s']:6.1f} s  {row['test']}", flush=True)
    if row["state"] in ("FAIL", "ERROR"):
        print("    " + row["why"].replace("\n", "\n    "), flush=True)


def main():
    if sys.argv[1:2] == ["--worker"]:
        return worker(sys.argv[2:])
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tier", choices=("fast", "full"))
    ap.add_argument("-k", default="")
    ap.add_argument("-j", type=int, default=max(2, (os.cpu_count() or 4) - 2))
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--strict", action="store_true")
    ap.add_argument("--json", default="")
    ap.add_argument("--list", action="store_true", help="only list the tests: tier, name")
    ap.add_argument("-v", action="store_true", help="also list the tests that pass")
    a = ap.parse_args()
    if a.list:
        for tier, folder, pat in (("fast", T, "test_*.py"), ("full", T / "emu", "test_emu_*.py")):
            print("\n".join(f"{tier} {i}" for i in names(folder, pat) if a.k in i and tier in (a.tier, "fast")))
        return 0
    t0 = time.monotonic()
    if a.strict:
        os.environ["REGRESS_STRICT"] = "1"
    rows = []
    data = (ROOT / "build/ps1/packs/MODELS.PAK").exists()

    def add(new):
        for r in new:
            rows.append(r)
            show(r, not a.v)

    if data and not a.no_build:
        # the discs first: the build checks must look at today's code
        env = {"SRDEBUG": "#regress#" + "#" * 1971}
        r = [command("build: the release disc", ["tools/ps1/mkdisc.sh", "playmenu"]),
             command("build: the debug disc", ["tools/ps1/mkdisc.sh", "playmenudbg"], env)]
        add(r)
        os.environ["REGRESS_NO_BUILD"] = "1"
        if any(x["state"] != "PASS" for x in r):
            return finish(a, rows, t0)
    ids = [i for i in names(T, "test_*.py") if a.k in i]
    groups = {}
    for i in ids:           # one process per class, and one per test for the two slow modules
        slow = re.match(r"test_reg_(model|draw)\.", i)
        groups.setdefault(i if slow else i.rsplit(".", 1)[0], []).append(i)
    order = sorted(groups.values(), key=lambda g: not re.match(r"test_reg_(model|draw)\.", g[0]))
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        jobs = [pool.submit(run_group, g) for g in order]
        for j in concurrent.futures.as_completed(jobs):
            add(j.result())
    if a.tier == "full":
        if not a.k:
            add([command("host suites (tools/ps1/host_tests.sh)", ["tools/ps1/host_tests.sh"]),
                 command("host suites with the sanitizers", ["tools/ps1/host_tests.sh", "--san"])])
            twin = ROOT / "build/oracle"
            add([command("28 acts against the oracle (tools/ps1/twin_run.sh)", ["tools/ps1/twin_run.sh"]) if twin.exists() else
                 {"test": "28 acts against the oracle", "state": "NOT RUN", "why": "build/oracle is missing (tools/ps1/oracle_run.sh)", "s": 0}])
        emu = [i for i in names(T / "emu", "test_emu_*.py") if a.k in i]
        if emu:
            # one process: the runs are shared between the tests, and only one emulator may run at a time
            p = subprocess.Popen([sys.executable, __file__, "--worker", *emu], cwd=ROOT, stdout=subprocess.PIPE, text=True)
            done = set()
            for line in p.stdout:
                if line.startswith("@@"):
                    row = json.loads(line[2:])
                    done.add(row["test"])
                    add([row])
            p.wait()
            add([{"test": i, "state": "ERROR", "why": f"did not run to its end (exit {p.returncode})", "s": 0} for i in emu if i not in done])
    return finish(a, rows, t0)


def finish(a, rows, t0):
    n = {s: [r for r in rows if r["state"] == s] for s in ("PASS", "FAIL", "ERROR", "KNOWN", "NOT RUN")}
    bad = n["FAIL"] + n["ERROR"] + (n["NOT RUN"] if a.strict else [])
    print(f"\nregress {a.tier}: {len(n['PASS'])} passed, {len(n['FAIL']) + len(n['ERROR'])} failed, {len(n['KNOWN'])} known failures "
          f"(open bugs), {len(n['NOT RUN'])} NOT RUN, {time.monotonic() - t0:.0f} s")
    for r in n["FAIL"] + n["ERROR"]:
        print(f"  {r['state']}: {r['test'].rsplit('.', 1)[-1]}: {r['why'].splitlines()[0][:200] if r['why'] else ''}")
    for r in n["NOT RUN"]:
        print(f"  NOT RUN: {r['test'].rsplit('.', 1)[-1]}: {r['why'].splitlines()[0][:160] if r['why'] else ''}")
    if a.json:
        Path(a.json).write_text(json.dumps(rows, indent=1) + "\n")
    if not rows:
        print("  no test matches")
        return 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

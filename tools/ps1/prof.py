#!/usr/bin/env python3
"""Name the functions in a sampling profile (SRDEBUG prof=1, ps1/prof.cpp).

usage: prof.py RUN_LOG ELF [rows [overlay sections with commas, .zonesovl by default]]
A 64-byte step that holds several functions is shared by the bytes each has in it.
"""
import collections
import re
import subprocess
import sys


def main():
    log, elf = sys.argv[1:3]
    rows = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    ovl = sys.argv[4] if len(sys.argv) > 4 else ".zonesovl"
    hist = collections.Counter()
    for line in open(log, errors="replace"):
        if "PROF " in line:
            for a, n in re.findall(r"\b([0-9a-f]+):(\d+)\b", line.split("PROF ", 1)[1]):
                hist[int(a, 16)] += int(n)
    syms = []
    out = subprocess.run(["mipsel-none-elf-objdump", "-t", "-C", elf], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r"([0-9a-f]{8}) .{5} F (\S+)\s+([0-9a-f]{8}) (?:\.hidden )?(.+)", line) or \
            re.match(r"([0-9a-f]{8}) .{7} (\S*text\S*|\.\w+ovl)\s+([0-9a-f]{8}) (?:\.hidden )?(.+)", line)
        # the overlays share their addresses
        if m and (not m[2].endswith("ovl") or m[2] in ovl.split(",")):
            syms.append((int(m[1], 16) & 0x1FFFFF, int(m[3], 16), m[4]))
    syms.sort()
    # assembly labels without a size: up to the next symbol
    nxt = [s[0] for s in syms[1:]] + [syms[-1][0] + 64]
    syms = [(a, s or min(n - a, 4096), name) for (a, s, name), n in zip(syms, nxt) if s or not name.startswith((".", "$"))]
    total = sum(hist.values()) or 1
    by = collections.Counter()
    for step, n in hist.items():
        lo, hi = step * 64, step * 64 + 64
        part = [(min(hi, a + s) - max(lo, a), name) for a, s, name in syms if a < hi and a + s > lo]
        size = sum(p for p, _ in part)
        if not size:
            by["(no symbol)"] += n
        for p, name in part:
            by[name] += n * p / size
    print(f"{total} samples")
    for name, n in by.most_common(rows):
        print(f"{100 * n / total:5.1f}%  {name}")


if __name__ == "__main__":
    main()

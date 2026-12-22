#!/usr/bin/env python3
"""P17: pack the Vs CPU racing lines for the PS1 (dreamcast/game/vs/vs_route.h, magic VSRP).

    pack_vsroute.py ROUTES_DIR OUT_DIR [--err PX] [--jobs N] [z11_0 ...]

Positions become knots with straight lines between them (at most --err px off, default 4), the pads runs of a small
table of values. The rounding is the reader's (vs_cpu.c cur_segment / P_pos), so the bound holds on the console."""
import struct
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

DT = [*range(1, 17), 18, 20, 24, 28, 32, 36, 40, 48, 56, 64, 80, 96, 128, 160, 200, 255]
KB, RB = 16, 32
RAW_HEAD, RAW_LINE = "<4sHBBBBHIII", "<IIIHHI"


def segment(p, a, b):
    """The reader's positions of points a..b, from the quantised ends."""
    dt = b - a
    out = []
    for c in (0, 1):
        q0, q1 = int(p[a, c]) & ~1, int(p[b, c]) & ~1
        n = (q1 - q0) * 4096
        slope = -(-n // dt) if n < 0 else n // dt      # C division
        out.append(q0 + ((slope * np.arange(dt + 1)) >> 12))
    return out


def knots(p, err):
    """[(point, DT index of the step to the next knot)], the last at the last point."""
    out, i, n = [], 0, len(p)
    while i < n - 1:
        best = 0
        for k, dt in enumerate(DT):
            if i + dt > n - 1:
                break
            x, y = segment(p, i, i + dt)
            e = max(np.abs(x - p[i:i + dt + 1, 0]).max(), np.abs(y - p[i:i + dt + 1, 1]).max())
            if e <= err:
                best = k
            elif e > err * 8 and dt > 16:
                break
        out.append((i, best))
        i += DT[best]
    out.append((n - 1, 0))
    return out


def pack(src: Path, err: int) -> bytes:
    b = src.read_bytes()
    magic, ver, zone, act, chara, flags, nl, npt, _key, _tool = struct.unpack_from(RAW_HEAD, b, 0)
    if magic != b"VSRT" or ver != 5:
        raise SystemExit(f"{src}: not a version 5 route")
    pts = np.frombuffer(b, dtype="<u2", offset=24 + nl * 20, count=npt * 3).reshape(-1, 3).astype(np.int64)
    xb = 14 if pts[:, 0].max() < 1 << 15 else 15
    if pts[:, 0].max() >= 1 << xb + 1 or pts[:, 1].max() >= 1 << 28 - xb:
        raise SystemExit(f"{src}: a position does not fit the knots")
    pads = sorted({int(v) for v in pts[:, 2]})
    if len(pads) > 256:
        raise SystemExit(f"{src}: {len(pads)} pad values")
    pidx = {v: i for i, v in enumerate(pads)}
    lines, kblocks, rblocks, kn, runs = b"", b"", [], [], bytearray()
    nkb = 0
    for li in range(nl):
        first, count, rest, sx, sy, t0 = struct.unpack_from(RAW_LINE, b, 24 + li * 20)
        p = pts[first:first + count]
        ks = knots(p, err)
        rs, prev, start = [], int(p[0, 2]), 0
        for i in range(1, count + 1):
            if i == count or int(p[i, 2]) != prev or i - start == 255:
                rs.append((start, prev, i - start))
                if i < count:
                    prev, start = int(p[i, 2]), i
        if max(count, rest, len(ks), len(rs)) > 0xffff:
            raise SystemExit(f"{src}: line {li} too long")
        lines += struct.pack("<3I8H", t0, len(kn), len(runs) // 2, count, rest, sx, sy, nkb, len(rblocks), len(ks), len(rs))
        for a in range(0, len(ks), KB):
            q = np.array([[int(v) & ~1 for v in p[k[0], :2]] for k in ks[a:a + KB + 1]])
            kblocks += struct.pack("<6H", ks[a][0], q[:, 0].min(), q[:, 1].min(), q[:, 0].max(), q[:, 1].max(), 0)
            nkb += 1
        for at, dti in ks:
            kn.append((int(p[at, 0]) >> 1) | (int(p[at, 1]) >> 1) << xb | dti << 27)
        for a in range(0, len(rs), RB):
            rblocks.append(rs[a][0])
        for _, pad, n in rs:
            runs += bytes((pidx[pad], n))
    out = struct.pack("<4sHBBBB5HII", b"VSRP", 1, zone, act, chara, flags, nl, len(pads), nkb, len(rblocks), xb,
                      len(kn), len(runs) // 2)
    out += lines + kblocks + struct.pack(f"<{len(kn)}I", *kn) + struct.pack(f"<{len(rblocks)}H", *rblocks)
    out += struct.pack(f"<{len(pads)}H", *pads) + bytes(runs)
    return out + bytes(-len(out) & 3)


def job(a):
    src, dst, err = a
    d = pack(src, err)
    dst.write_bytes(d)
    return f"{dst.name}: {src.stat().st_size:,} -> {len(d):,} B"


def cpu_tag(font: Path) -> bytes:
    """"CPU" in the DS name font (font8.bin: RFNT, code ranges, 8x8 tiles, 15 = ink) for the race bar: 8 bytes a letter,
    bit 7 = left. It rides at the end of each packed line, so a Vs CPU race reads it without another seek."""
    b = font.read_bytes()
    nr, nt = struct.unpack_from("<HH", b, 6)
    start = struct.unpack_from(f"<{nr}H", b, 12)
    base = struct.unpack_from(f"<{nr}i", b, 12 + 2 * nr)
    count = struct.unpack_from(f"<{nr}i", b, 12 + 6 * nr)
    out = bytearray()
    for c in b"CPU":
        r = max(i for i in range(min(nr, 57)) if start[i] <= c)
        g = base[r] + c - start[r] if c - start[r] < count[r] else 0
        t = b[12 + 10 * nr + g * 64:][:64]
        assert g < nt and any(p == 15 for p in t)
        out += bytes(sum(0x80 >> x for x in range(8) if t[y * 8 + x] == 15) for y in range(8))
    return b"VTAG" + bytes(out)


def main():
    if sys.argv[1:2] == ["--tag"]:
        Path(sys.argv[3]).write_bytes(cpu_tag(Path(sys.argv[2])))
        return
    args, err, names, jobs = sys.argv[1:], 4, [], 8
    dirs = []
    while args:
        a = args.pop(0)
        if a == "--err":
            err = int(args.pop(0))
        elif a == "--jobs":
            jobs = int(args.pop(0))
        elif len(dirs) < 2:
            dirs.append(Path(a))
        else:
            names.append(a)
    if len(dirs) != 2:
        raise SystemExit(__doc__)
    dirs[1].mkdir(parents=True, exist_ok=True)
    src = [dirs[0] / f"{n}.rte" for n in names] or sorted(dirs[0].glob("z*.rte"))
    if not src:
        raise SystemExit(f"pack_vsroute: no routes in {dirs[0]}")
    with ProcessPoolExecutor(jobs) as pool:
        for line in pool.map(job, [(s, dirs[1] / (s.stem.upper() + ".RTP"), err) for s in src]):
            print(line)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""P13: SYS_SS.SRB, the Special Stages' sound bank (SPU ADPCM, the size of the menus' banks).

The Dreamcast's ss.srb keeps whole instrument banks for the sequence archives 9 / 14 / 16 of the sys SDAT; the modules
play only a part of them (dreamcast/game/special: SSAR 9 seq 0, SSAR 14 seq 3, SSAR 16). This tool walks those
sequences' SSEQ code, marks the waves their notes reach, blanks the others and converts the rest: the bytes saved go
to the sample rates of what is heard.

    sp_bank.py OUT.SRB
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ps1"))
SRC = ROOT / "build/dreamcast/special/sound/ss.srb"
CAP = 256 * 1024
PLAYED = {9: [0], 14: [3], 16: None}      # None = every sequence of the archive


def varlen(d: bytes, p: int) -> tuple[int, int]:
    v = 0
    while True:
        c = d[p]
        p += 1
        v = v << 7 | (c & 0x7F)
        if not c & 0x80:
            return v, p


def notes(d: bytes, start: int) -> set[tuple[int, int]]:
    """{(program, key)} the sequence at d[start] plays; every branch is followed once."""
    out: set[tuple[int, int]] = set()
    todo, seen = [(start, 0, 0)], set()
    while todo:
        p, prog, tr = todo.pop()
        while (p, prog, tr) not in seen:
            seen.add((p, prog, tr))
            c = d[p]
            p += 1
            rnd = var = False
            if c == 0xA2:                 # "if": the next command may be skipped; taking it covers both
                c = d[p]
                p += 1
            if c in (0xA0, 0xA1):         # the last argument comes from a random range / a variable
                rnd, var = c == 0xA0, c == 0xA1
                c = d[p]
                p += 1

            def last(size: str) -> int | None:
                nonlocal p
                if rnd:
                    p += 4
                    return None
                if var:
                    p += 1
                    return None
                if size == "v":
                    v, p = varlen(d, p)
                    return v
                v = struct.unpack_from({"b": "<b", "h": "<h"}[size], d, p)[0]
                p += 1 if size == "b" else 2
                return v

            if c < 0x80:
                p += 1
                last("v")
                out.add((prog, c + tr))
            elif c == 0x80:
                last("v")
            elif c == 0x81:
                v = last("v")
                if v is None:
                    raise SystemExit("sp_bank: a random program")
                prog = v
            elif c in (0x93, 0x94, 0x95):
                if c == 0x93:
                    p += 1
                t = d[p] | d[p + 1] << 8 | d[p + 2] << 16
                p += 3
                todo.append((t, prog, tr))
                if c == 0x94:
                    break
            elif 0xB0 <= c <= 0xBF:
                p += 1
                last("h")
            elif 0xC0 <= c <= 0xDF:
                v = last("b")
                if c == 0xC3:
                    if v is None:
                        raise SystemExit("sp_bank: a random transpose")
                    tr = v
            elif 0xE0 <= c <= 0xEF:
                last("h")
            elif c == 0xFE:
                p += 2
            elif c == 0xFC:
                pass
            elif c in (0xFD, 0xFF):
                break
            else:
                raise SystemExit("sp_bank: SSEQ command 0x%02x" % c)
    return out


def note_waves(sbnk: bytes, base: tuple, prog: int, key: int) -> list[int]:
    count = struct.unpack_from("<I", sbnk, 0x38)[0]
    if prog >= count:
        return []
    rec = struct.unpack_from("<I", sbnk, 0x3C + 4 * prog)[0]
    kind, off = rec & 0xFF, rec >> 8
    if kind == 0:
        return []
    if kind == 16:
        lo, hi = sbnk[off], sbnk[off + 1]
        if not lo <= key <= hi:
            return []
        kind, off = struct.unpack_from("<H", sbnk, off + 2 + 12 * (key - lo))[0], off + 2 + 12 * (key - lo) + 2
    elif kind == 17:
        reg = sbnk[off:off + 8]
        r = next((i for i in range(8) if key <= reg[i]), None)
        if r is None:
            return []
        kind, off = struct.unpack_from("<H", sbnk, off + 8 + 12 * r)[0], off + 8 + 12 * r + 2
    if kind != 1:
        return []                         # PSG / noise: the driver's own waves
    swav, slot = struct.unpack_from("<HH", sbnk, off)
    return [base[slot] + swav]


def trim(raw: bytes) -> tuple[bytes, int]:
    f = struct.unpack_from("<14I", raw, 16)
    off_ssar, off_banks, n_waves, off_waves, psg = f[3], f[5], f[6], f[7], f[8]
    used = set(range(psg, n_waves))
    for arc, seqs in PLAYED.items():
        n, off_rec, off_seq, size = struct.unpack_from("<IIII", raw, off_ssar + 16 * arc)
        data = raw[off_seq:off_seq + size]
        for s in range(n) if seqs is None else seqs:
            off, bank = struct.unpack_from("<IH", raw, off_rec + 12 * s)
            if off == 0xFFFFFFFF:
                continue
            bo, bs, *rest = struct.unpack_from("<II4h", raw, off_banks + 24 * bank)
            for prog, key in notes(data, off):
                used.update(note_waves(raw[bo:bo + bs], tuple(rest), prog, key))
    out = bytearray(raw)
    for i in range(n_waves):
        if i not in used:                 # empty: the wave numbers stay
            struct.pack_into("<IIIHBB", out, off_waves + 16 * i, 0, 0, 0, 1500, 0, 0)
    return bytes(out), len(used)


def main() -> int:
    from rushconv import srb  # noqa: E402
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    dst = Path(sys.argv[1])
    data, used = trim(SRC.read_bytes())
    tmp = dst.with_suffix(".tmp")
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp.write_bytes(data)
    try:
        img = srb.convert(tmp, CAP)
    finally:
        tmp.unlink()
    dst.write_bytes(img)
    off, n = struct.unpack_from("<I", img, 44)[0], struct.unpack_from("<I", img, 40)[0]
    rates = [srb.TIMER_BASE / struct.unpack_from("<IIIH", img, off + 24 * i)[3] for i in range(n)]
    big = [r for i, r in enumerate(rates) if struct.unpack_from("<I", img, off + 24 * i + 16)[0] > 64 and r < 50000]
    print(f"sp_bank: {used} of {n} waves played, {len(img):,} B (cap {CAP:,}), {min(big):.0f}..{max(big):.0f} Hz")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""P05 bench pack: one CD read with the three stripped stage packs, BAC metadata and the BAC pages.

The bench may not issue a CD read after a VRAM upload (the CD DMA first dataReady never completes on the stock
PCSX-Redux after the previous transfer), so everything it needs is packed here and read once at boot.

Container BNCH v1:
    magic[4] 'BNCH', u16 version, u16 count, u32 size, count x {tag[8], u32 off, u32 len}
    Z11/Z21/Z41  stripped RPAK (INFO BLKS SPR1 LAYA LAYB BGMP VRAM CLUT CHR0 CHRE CHRO BGPL BGCH)
    BCMH/BCIM/BCPL  raw BAC.PAK metadata sections
    PGID  u16 count, u16 ids of the pages kept in BCPG
    BCPG  the kept 32 KiB pages, in PGID order
"""
import struct, sys
from pathlib import Path

STAGE_SECTIONS = {"INFO", "BLKS", "SPR1", "LAYA", "LAYB", "BGMP", "VRAM", "CLUT", "CHR0", "CHRE", "CHRO",
                  "BGPL", "BGCH"}
NAMES = ["act__ac_itm_ring", "act__ac_gmk_spring", "act__ac_gmk_dash_p", "act__ac_itm_box",
         "act__ac_gmk_goalring", "act__ac_gmk_marker", "act__ac_gmk_needle", "act__ac_gmk_special"]
MAX_IMAGES = 64


def fnv(s):
    h = 2166136261
    for c in s.upper().encode():
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h


def read_pak(p):
    d = p.read_bytes()
    if d[:4] != b"RPAK":
        raise SystemExit("%s: not RPAK" % p)
    n = struct.unpack_from("<H", d, 6)[0]
    secs = {}
    for i in range(n):
        e = d[32 + i * 16:48 + i * 16]
        tag = e[:4].decode()
        off, ln = struct.unpack_from("<II", e, 4)
        secs[tag] = d[off:off + ln]
    return secs


def strip_stage(secs):
    keep = [(t, secs[t]) for t in ("INFO", "BLKS", "SPR1", "LAYA", "LAYB", "BGPT", "BGMP", "VRAM", "CLUT",
                                   "CHR0", "CHRE", "CHRO", "BGPL", "BGCH") if t in secs and t in STAGE_SECTIONS | {"BGPT"}]
    hdr = 32 + len(keep) * 16
    body = bytearray()
    entries = []
    off = (hdr + 2047) & ~2047
    for t, data in keep:
        entries.append((t, off, len(data)))
        off += (len(data) + 2047) & ~2047
    out = bytearray(off)
    struct.pack_into("<4sHHII", out, 0, b"RPAK", 1, len(keep), off, 0)
    for i, (t, o, ln) in enumerate(entries):
        struct.pack_into("<4sII", out, 32 + i * 16, t.encode(), o, ln)
        out[o:o + ln] = dict(keep)[t]
    return bytes(out)


def main():
    args = [a for a in sys.argv[1:] if a != "--z11-only"]
    z11_only = "--z11-only" in sys.argv[1:]
    packs, bacp, out = Path(args[0]), Path(args[1]), Path(args[2])
    poses = Path(args[3]) if len(args) > 3 else None
    items = []
    for stage in (("Z11",) if z11_only else ("Z11", "Z21", "Z41")):
        items.append((stage, strip_stage(read_pak(packs / (stage + ".PAK")))))
    if poses:
        items.append(("POSES", poses.read_bytes()))
    b = bacp.read_bytes()
    n = struct.unpack_from("<H", b, 6)[0]
    secs = {}
    for i in range(n):
        e = b[32 + i * 16:48 + i * 16]
        tag = e[:4].decode()
        off, ln = struct.unpack_from("<II", e, 4)
        secs[tag] = b[off:off + ln]
    for t in ("BCMH", "BCIM", "BCPL"):
        items.append((t, secs[t]))
    bcmh, bcim = secs["BCMH"], secs["BCIM"]
    by_hash = {}
    for i in range(struct.unpack_from("<H", bcmh, 0)[0]):
        h, fi, ic = struct.unpack_from("<IHH", bcmh, 2 + i * 20)
        by_hash[h] = (fi, ic)
    pages = []
    for name in NAMES:
        fi, ic = by_hash[fnv(name)]
        for k in range(ic):
            im = bcim[2 + (fi + k) * 20:2 + (fi + k + 1) * 20]
            page, flags, pal, x, y, w, h, ox, oy, split, pad = struct.unpack("<BBHHHHHhhHH", im)
            if w and h and w <= 128 and h <= 128 and page not in pages:
                pages.append(page)
            if len(pages) >= 8:
                break
        if len(pages) >= 8:
            break
    pgid = struct.pack("<H", len(pages)) + struct.pack("<%dH" % len(pages), *pages)
    items.append(("PGID", pgid))
    items.append(("BCPG", b"".join(secs["BCPG"][p * 32768:(p + 1) * 32768] for p in pages)))
    hdr = 32 + len(items) * 16
    off = (hdr + 2047) & ~2047
    ents = []
    for t, data in items:
        ents.append((t, off, len(data)))
        off += (len(data) + 2047) & ~2047
    data = bytearray(off)
    struct.pack_into("<4sHHII", data, 0, b"BNCH", 1, len(items), off, 0)
    by = dict(items)
    for i, (t, o, ln) in enumerate(ents):
        struct.pack_into("<8sII", data, 32 + i * 16, t.encode(), o, ln)
        data[o:o + ln] = by[t]
    out.write_bytes(data)
    print("bench_pack: %d B, %d items, BAC pages %s" % (len(data), len(items), pages))


if __name__ == "__main__":
    main()

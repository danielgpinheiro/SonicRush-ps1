#!/usr/bin/env python3
"""A read-only archive for ps1/platform/vfs.cpp ("SRVF").

    python3 -I tools/ps1/pack_vfs.py OUT.PAK --dir build/dreamcast/cutscene cutscene [--exclude preview,test]

Layout: "SRVF", u32 count, u32 reserved, then count x {u32 fnv1a(key), u32 sector offset, u32 size} sorted by hash;
members start on a 2048-byte sector. key = <prefix>/<path relative to --dir> ("cutscene/bg/x.csi"), which is what a
Dreamcast module's "/cd/cutscene/bg/x.csi" becomes after vfs.cpp drops "/cd/".

PS1 colour fix-up (no runtime decoding): CSI1 pictures (and the CSI1 entries of a CSP pack) keep their 8-bit indices;
their DS BGR555 palette is the PS1 layout already, but the PS1 GPU draws a 0x0000 texel as transparent, so a palette
entry other than index 0 that is black gets the STP bit (0x8000), and index 0 stays 0 (transparent, as on the DS).
"""
import struct
import sys
from pathlib import Path


def fnv1a(s: str) -> int:
    h = 2166136261
    for c in s.encode():
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h


def fix_csi(b: bytearray, off: int) -> None:
    if b[off:off + 4] != b"CSI1":
        return
    npal = struct.unpack_from("<H", b, off + 12)[0]
    for i in range(1, npal):
        p = off + 16 + 2 * i
        if p + 2 > len(b):
            break
        c = struct.unpack_from("<H", b, p)[0]
        if (c & 0x7FFF) == 0:
            struct.pack_into("<H", b, p, 0x8000)


def convert(name: str, data: bytes) -> bytes:
    if name.endswith(".csi"):
        b = bytearray(data)
        fix_csi(b, 0)
        return bytes(b)
    if name.endswith(".csp") and len(data) >= 4:
        b = bytearray(data)
        n = struct.unpack_from("<I", b, 0)[0]
        for i in range(n):
            if 4 + 4 * i + 4 > len(b):
                break
            off = struct.unpack_from("<I", b, 4 + 4 * i)[0]
            if off:
                fix_csi(b, off)
        return bytes(b)
    return data


def main():
    a = sys.argv[1:]
    if len(a) < 4 or a[1] != "--dir":
        raise SystemExit(__doc__)
    out, src, prefix = Path(a[0]), Path(a[2]), a[3]
    excl = set()
    if len(a) >= 6 and a[4] == "--exclude":
        excl = set(a[5].split(","))
    files = []
    for p in sorted(src.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(src)
        if rel.parts[0] in excl or any(part.endswith(".dSYM") for part in rel.parts) or rel.parts[0].startswith("test"):
            continue
        files.append((f"{prefix}/{rel.as_posix()}", p))
    toc = []
    seen = {}
    for key, p in files:
        h = fnv1a(key)
        if h in seen:
            raise SystemExit(f"pack_vfs: hash collision {key} / {seen[h]}")
        seen[h] = key
        toc.append((h, key, p))
    toc.sort()
    head = 12 + 12 * len(toc)
    pos = (head + 2047) // 2048
    body = bytearray()
    entries = []
    for h, key, p in toc:
        data = convert(key, p.read_bytes())
        entries.append((h, pos + len(body) // 2048, len(data)))
        body += data
        body += b"\0" * ((-len(body)) % 2048)
    hdr = bytearray(b"SRVF" + struct.pack("<II", len(toc), 0))
    for h, sec, sz in entries:
        hdr += struct.pack("<III", h, sec, sz)
    hdr += b"\0" * ((-len(hdr)) % 2048)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bytes(hdr) + bytes(body))
    print(f"pack_vfs: {out.name}: {len(toc)} files, TOC {len(hdr)} B, {len(hdr) + len(body):,} B")


if __name__ == "__main__":
    main()

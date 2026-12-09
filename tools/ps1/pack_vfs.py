#!/usr/bin/env python3
"""A read-only archive for ps1/platform/vfs.cpp ("SRVF").

    python3 -I tools/ps1/pack_vfs.py OUT.PAK --dir build/dreamcast/cutscene cutscene [--exclude preview,test]
        [--sprites build/dreamcast/cutscene/sprites.txt build/dreamcast/sprites/bac cssp]

Layout: "SRVF", u32 count, u32 reserved, then count x {u32 fnv1a(key), u32 sector offset, u32 size} sorted by hash;
members start on a 2048-byte sector. key = <prefix>/<path relative to --dir> ("cutscene/bg/x.csi"), which is what a
Dreamcast module's "/cd/cutscene/bg/x.csi" becomes after vfs.cpp drops "/cd/".

PS1 colour fix-up (no runtime decoding): CSI1 pictures (and the CSI1 entries of a CSP pack) keep their 8-bit indices;
their DS BGR555 palette is the PS1 layout already, but the PS1 GPU draws a 0x0000 texel as transparent, so a palette
entry other than index 0 that is black gets the STP bit (0x8000), and index 0 stays 0 (transparent, as on the DS).
--sprites: every BAC id the list names goes in as <prefix>/<id>/frames.bin + palettes.bin + atlas<N>.pt4 (PS1 linear
4 bpp, untwiddled) or atlas<N>.pt8 (the ARGB1555 pages: a 256-entry PS1 CLUT then 8 bpp texels), the converters of
pack_menus.py.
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


def sprite_files(listfile: Path, bacroot: Path, prefix: str):
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import pack_menus as pm  # noqa: E402
    out = []
    for line in listfile.read_text().splitlines():
        sid = line.strip()
        if not sid or sid.startswith("#"):
            continue
        d = bacroot / sid
        fb = (d / "frames.bin").read_bytes()
        out.append((f"{prefix}/{sid}/frames.bin", fb))
        if (d / "palettes.bin").exists():
            out.append((f"{prefix}/{sid}/palettes.bin", (d / "palettes.bin").read_bytes()))
        npages = struct.unpack_from("<H", fb, 6)[0]
        for pi in range(npages):
            w, h = struct.unpack_from("<HH", fb, 16 + 4 * pi)
            pt4 = d / f"atlas{pi}.pt4"
            if pt4.exists():
                out.append((f"{prefix}/{sid}/atlas{pi}.pt4", pm.untwiddle_pt4_to_linear(pt4.read_bytes(), w, h)))
            else:
                out.append((f"{prefix}/{sid}/atlas{pi}.pt8",
                            pm.argb1555_to_pt8((d / f"atlas{pi}.argb1555").read_bytes(), w, h)))
    return out


def music_map(streams):
    """music/xa.txt for the PS1 cutscene player: '<wav base> <XA slug>' per line. The cutscenes name their music as
    the DC files (<music>/sNN.wav = SDAT sys sequence NN, <music>/<name>.wav for the endings); the PS1 plays the
    MUSIC.TBL track of the same sequence, slug '<sdat>__<name>' (bgm.c entry_path)."""
    out = []
    for line in streams.read_text().splitlines():
        t = line.split()
        if len(t) < 9 or line.startswith("#"):
            continue
        sdat, seq, wav, name = t[0], int(t[1]), t[2], t[8]
        slug = f"{sdat}__{name}"[:24]
        base = wav.rsplit("/", 1)[-1].rsplit(".", 1)[0]
        out.append(f"{base} {slug}")
        if sdat == "sys":
            out.append(f"s{seq:02d} {slug}")
        if sdat == "extra_end":
            out.append(f"extra_end {slug}")
    return ("\n".join(out) + "\n").encode()


def main():
    a = sys.argv[1:]
    if len(a) < 4 or a[1] != "--dir":
        raise SystemExit(__doc__)
    out, src, prefix = Path(a[0]), Path(a[2]), a[3]
    excl = set()
    extra = []
    i = 4
    while i < len(a):
        if a[i] == "--exclude":
            excl = set(a[i + 1].split(","))
            i += 2
        elif a[i] == "--music":
            extra.append(("music/xa.txt", music_map(Path(a[i + 1]))))
            i += 2
        elif a[i] == "--sprites":
            extra += sprite_files(Path(a[i + 1]), Path(a[i + 2]), a[i + 3])
            i += 4
        else:
            raise SystemExit(__doc__)
    files = []
    for p in sorted(src.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(src)
        if rel.parts[0] in excl or any(part.endswith(".dSYM") for part in rel.parts) or rel.parts[0].startswith("test"):
            continue
        files.append((f"{prefix}/{rel.as_posix()}", p))
    files += extra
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
        data = p if isinstance(p, bytes) else convert(key, p.read_bytes())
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

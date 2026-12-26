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


def csr_to_csr4(data: bytes) -> bytes:
    """The staff roll's credit maps (CSR1: 256 x 9600 at 8 bpp, empty rows dropped) as CSR4 for the PS1: the
    same header and palette, u16 row -> stored row (0xFFFF = empty), then the stored rows at 4 bpp (left pixel in the
    low nibble, the PS1's 4-bit texel order). The maps use palette indices 0..15 only, so nothing is lost; the
    runtime uploads the rows to a 4-bit texture as they are (half the RAM of CSR1: 432 KiB for the three)."""
    if data[:4] != b"CSR1":
        return data
    w, h = struct.unpack_from("<HH", data, 4)
    npal = struct.unpack_from("<H", data, 12)[0]
    hdr = (16 + 2 * npal + 3) & ~3
    rowoff = struct.unpack_from(f"<{h}i", data, hdr)
    rows = data[hdr + 4 * h:]
    head = bytearray(data[:hdr])
    head[0:4] = b"CSR4"
    fix_csi_like(head)
    rowmap = []
    body = bytearray()
    n = 0
    for r in rowoff:
        if r < 0:
            rowmap.append(0xFFFF)
            continue
        px = rows[r:r + w]
        if max(px) > 15:
            raise SystemExit("pack_vfs: a staff map row uses a colour past 15")
        for x in range(0, w, 2):
            body.append(px[x] | px[x + 1] << 4)
        rowmap.append(n)
        n += 1
    rm = struct.pack(f"<{h}H", *rowmap)
    rm += b"\0" * (-len(rm) % 4)
    return bytes(head) + rm + bytes(body)


def fix_csi_like(b: bytearray) -> None:
    npal = struct.unpack_from("<H", b, 12)[0]
    for i in range(1, npal):
        p = 16 + 2 * i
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
    if name.endswith(".csr"):
        return csr_to_csr4(data)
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
        pages = []
        for pi in range(npages):
            w, h = struct.unpack_from("<HH", fb, 16 + 4 * pi)
            pt4 = d / f"atlas{pi}.pt4"
            if pt4.exists():
                pages.append(("pt4", w, h, pm.untwiddle_pt4_to_linear(pt4.read_bytes(), w, h)))
            else:
                pages.append(("pt8", w, h, pm.argb1555_to_pt8((d / f"atlas{pi}.argb1555").read_bytes(), w, h)))
        if any(h > 256 for _, _, h, _ in pages):
            fb, pages = repack_tall(sid, fb, pages)
            out[-2 if (d / "palettes.bin").exists() else -1] = (f"{prefix}/{sid}/frames.bin", fb)
        for pi, (kind, w, h, data) in enumerate(pages):
            out.append((f"{prefix}/{sid}/atlas{pi}.{kind}", data))
    return out


def repack_tall(sid, fb, pages):
    """A PS1 VRAM rectangle is at most 256 rows (one texture page high): the images of a page taller than that
    (act__ac_sf: 128 x 1024) are shelf-packed into new pages of at most 512 x 256 (4 bpp) / 256 x 256 (8 bpp, the
    page's CLUT copied), and frames.bin's images point at them. Pixels are copied as they are; at most 4 pages."""
    fb = bytearray(fb)
    npages, nimages = struct.unpack_from("<HH", fb, 6)
    io = 16 + 4 * npages

    def unpack(kind, w, h, data):
        if kind == "pt4":
            px = bytearray(w * h)
            for i, b in enumerate(data):
                px[2 * i] = b & 15
                px[2 * i + 1] = b >> 4
            return None, px
        return data[:512], bytearray(data[512:])

    def pack(kind, w, h, clut, px):
        if kind == "pt4":
            return bytes(px[i] | px[i + 1] << 4 for i in range(0, w * h, 2))
        return bytes(clut) + bytes(px)

    new_pages = []          # (kind, w, h, clut, px)
    remap = {}              # old page -> new page for short pages
    for pi, (kind, w, h, data) in enumerate(pages):
        if h <= 256:
            remap[pi] = len(new_pages)
            clut, px = unpack(kind, w, h, data)
            new_pages.append([kind, w, h, clut, px])
    placed = {}             # (page, x, y, w, h) -> (new page, x, y)
    for pi, (kind, w, h, data) in enumerate(pages):
        if h <= 256:
            continue
        clut, src = unpack(kind, w, h, data)
        pw = 512 if kind == "pt4" else 256
        rects = []
        for i in range(nimages):
            page, _, x, y, iw, ih = struct.unpack_from("<BBHHHH", fb, io + 16 * i)
            if page == pi and iw and ih and (page, x, y, iw, ih) not in rects:
                rects.append((page, x, y, iw, ih))
        rects.sort(key=lambda r: (-r[4], -r[3]))
        cur = None
        cx = cy = shelf = 0
        for r in rects:
            _, x, y, iw, ih = r
            aw = (iw + 3) & ~3
            if cur is None or cx + aw > pw:
                cx, cy, shelf = 0, cy + shelf, 0
            if cur is None or cy + ih > 256:
                if len(new_pages) >= 4:
                    raise SystemExit(f"pack_vfs: {sid}: its tall page does not fit 4 PS1 pages")
                cur = len(new_pages)
                new_pages.append([kind, pw, 256, clut, bytearray(pw * 256)])
                cx = cy = shelf = 0
            dst = new_pages[cur][4]
            for row in range(ih):
                dst[(cy + row) * pw + cx:(cy + row) * pw + cx + iw] = src[(y + row) * w + x:(y + row) * w + x + iw]
            placed[r] = (cur, cx, cy)
            cx += aw
            shelf = max(shelf, ih)
    for i in range(nimages):
        page, pad, x, y, iw, ih = struct.unpack_from("<BBHHHH", fb, io + 16 * i)
        if (page, x, y, iw, ih) in placed:
            np_, nx, ny = placed[(page, x, y, iw, ih)]
        elif page in remap:
            np_, nx, ny = remap[page], x, y
        else:
            np_, nx, ny = 0, 0, 0
        struct.pack_into("<BBHH", fb, io + 16 * i, np_, pad, nx, ny)
    # the page table grows or shrinks: rebuild the header + page list, keep the rest
    rest = bytes(fb[io:])
    head = bytearray(fb[:16])
    struct.pack_into("<H", head, 6, len(new_pages))
    plist = b"".join(struct.pack("<HH", p[1], p[2]) for p in new_pages)
    fb = bytes(head) + plist + rest
    return fb, [(k, w, h, pack(k, w, h, c, px)) for k, w, h, c, px in new_pages]


# TalkDemo's own tables (csdata.bin) and languages (cs_talk.c cs_lang_suffix, td_msg's order)
TALK_LANGS = ("jpn", "eng", "fra", "deu", "ita", "spa")


def csdata_sections(b: bytes) -> dict:
    out = {}
    for i in range(struct.unpack_from("<H", b, 6)[0]):
        e = 8 + 20 * i
        off, size = struct.unpack_from("<II", b, e + 12)
        out[b[e:e + 12].split(b"\0")[0].decode()] = b[off:off + size]
    return out


def talk_tables(b: bytes) -> bytes:
    """csdata.bin with only the sections a TalkDemo reads: a talk in a boss fight has little room (core.cpp, bossTalk)"""
    sec = [(k, v) for k, v in csdata_sections(b).items() if k.startswith("td_") or k in ("sincos", "pd_bgm")]
    head, body = b[:6] + struct.pack("<H", len(sec)), b""
    at = (8 + 20 * len(sec) + 3) & ~3
    for k, v in sec:
        head += k.encode().ljust(12, b"\0") + struct.pack("<II", at + len(body), len(v))
        body += v + b"\0" * (-len(v) % 4)
    return head.ljust(at, b"\0") + body


def csp_entries(b: bytes) -> list:
    n = struct.unpack_from("<I", b, 0)[0]
    ofs = list(struct.unpack_from(f"<{n}I", b, 4)) + [len(b)]
    return [b[a:z] if a else b"" for a, z in zip(ofs, ofs[1:])]


def talk_bundle(script: bytes, first_msg: int, sec: dict, img: list, msg: list) -> bytes:
    """One conversation as one file, so the disc is read once, before it starts, and the music never stops between its
    pages (P18 R9; cs_talk.c talk_bundle_load). "CTK1", then u32: script offset, script size, images, messages, the
    first message's index in its language's file, bits a message pixel (1, 2 or 4); u8 colours[16]; images x {u32
    index in img.csp, offset, size}; then the script, the CSI1 images the pages name, and the messages' 128 x 56
    pixels (left pixel in the low bits, indices into colours[])."""
    def s32(name):
        return struct.unpack(f"<{len(sec[name]) // 4}i", sec[name])
    port, frame = s32("td_port"), s32("td_frame")
    pages = struct.unpack_from("<i", script, 16)[0]
    ids, nmsg = [], 0
    for p in range(pages):
        q = struct.unpack_from("<13i", script, 0x1C + 52 * p)
        want = []
        if q[2] and q[3] and q[2] < 13 and q[3] < 24:
            want.append(port[24 * q[2] + q[3]])
        if q[7] and q[7] < 16:
            want.append(frame[q[7]] if frame[q[7]] < 0 else frame[q[7]] & 0xFFFF)
        ids += [v for v in want if 0 <= v < len(img) and img[v] and v not in ids]
        nmsg += 1
    msgs = [] if first_msg < 0 else msg[first_msg:first_msg + nmsg]
    if any(m[4:8] != struct.pack("<HH", 128, 56) or m[12:14] != b"\0\0" for m in msgs):
        raise SystemExit("pack_vfs: a message is not 128 x 56 without a palette")
    cols = sorted(set(b"".join(m[16:] for m in msgs)))
    bpp = 1 if len(cols) <= 2 else 2 if len(cols) <= 4 else 4
    if len(cols) > 16:
        raise SystemExit("pack_vfs: a conversation's messages use more than 16 colours")
    head = 4 + 24 + 16 + 12 * len(ids)
    body, table = bytearray(script), []
    body += b"\0" * (-len(body) % 4)
    for v in ids:
        pic = bytearray(img[v])
        fix_csi(pic, 0)
        table.append((v, head + len(body), len(pic)))
        body += pic + b"\0" * (-len(pic) % 4)
    per = 8 // bpp
    rank = bytes(cols.index(c) if c in cols else 0 for c in range(256))
    for m in msgs:
        px = m[16:16 + 128 * 56].translate(rank)
        body += bytes(sum(px[i + k] << (k * bpp) for k in range(per)) for i in range(0, len(px), per))
    out = b"CTK1" + struct.pack("<6I", head, len(script), len(ids), len(msgs), max(first_msg, 0), bpp)
    out += bytes(cols).ljust(16, b"\0")
    for t in table:
        out += struct.pack("<3I", *t)
    return out + bytes(body)


def talk_bundles(src: Path, prefix: str) -> list:
    sec = csdata_sections((src / "csdata.bin").read_bytes())
    img = csp_entries((src / "talk/img.csp").read_bytes())
    first = struct.unpack(f"<{len(sec['td_msg']) // 4}i", sec["td_msg"])
    out = []
    for li, lang in enumerate(TALK_LANGS):
        msg = csp_entries((src / f"talk/msg_{lang}.csp").read_bytes())
        for i in range(1, 0x3A):
            name = sec["td_name"][32 * i:32 * i + 32].split(b"\0")[0].decode()
            f = src / f"talk/{name}_{lang}.btk"
            if name and f.exists():
                out.append((f"{prefix}/talk/{name}_{lang}.ctk",
                            talk_bundle(f.read_bytes(), first[0x3A * li + i], sec, img, msg)))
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
    # the DS streams (STRM: the staff rolls' Final_Roll / Extra_Roll): rushconv/audio.py gives them 'sys__<stem>'
    strm = streams.parent.parent / "strm"
    for wav in sorted(strm.glob("*/*.wav")):
        out.append(f"{wav.stem} {('sys__' + wav.stem)[:24]}")
    return ("\n".join(out) + "\n").encode()


def load_order(key: str) -> tuple:
    """The members as they lie on the disc: what every scene reads, the sprites, the pictures, the talks; the parts of one
    thing together. In the order of the hashes the drive jumped 6,000 to 20,000 sectors before every file (REG-173)."""
    kind = key.split("/")[1] if key.startswith("cutscene/") and key.count("/") > 1 else key.split("/")[0]
    small = {"cutscene": 0, "music": 0, "cssp": 1, "pldm": 2, "bg": 3, "sound": 4}.get(kind, 5)
    return (small, key.endswith(".btk"), key.rsplit("/", 1)[0], not key.endswith("frames.bin"), not key.endswith("palettes.bin"), key)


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
    if (src / "csdata.bin").exists() and (src / "talk/img.csp").exists():
        files += talk_bundles(src, prefix)
        files.append((f"{prefix}/cstalk.bin", talk_tables((src / "csdata.bin").read_bytes())))
    toc = []
    seen = {}
    for key, p in files:
        h = fnv1a(key)
        if h in seen:
            raise SystemExit(f"pack_vfs: hash collision {key} / {seen[h]}")
        seen[h] = key
        toc.append((h, key, p))
    head = 12 + 12 * len(toc)
    pos = (head + 2047) // 2048
    body = bytearray()
    entries = []
    for h, key, p in sorted(toc, key=lambda t: load_order(t[1])):
        data = p if isinstance(p, bytes) else convert(key, p.read_bytes())
        entries.append((h, pos + len(body) // 2048, len(data)))
        body += data
        body += b"\0" * ((-len(body)) % 2048)
    entries.sort()      # the table stays sorted by hash
    hdr = bytearray(b"SRVF" + struct.pack("<II", len(toc), 0))
    for h, sec, sz in entries:
        hdr += struct.pack("<III", h, sec, sz)
    hdr += b"\0" * ((-len(hdr)) % 2048)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bytes(hdr) + bytes(body))
    print(f"pack_vfs: {out.name}: {len(toc)} files, TOC {len(hdr)} B, {len(hdr) + len(body):,} B")


if __name__ == "__main__":
    main()

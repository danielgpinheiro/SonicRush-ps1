#!/usr/bin/env python3
"""Memory card images for the P16 tests (128 KiB raw).

  format IMAGE            an empty formatted card
  raw IMAGE               an unformatted card
  fill IMAGE COUNT        COUNT foreign one-block files (15 = full)
  show IMAGE              the directory, and Sonic Rush's generations (exit 1: no valid generation)
  save IMAGE OUT          the newest valid generation's 788 bytes of gSaveData
  corrupt IMAGE new|old|both   flip one data byte of a generation
  icon IMAGE OUT.png      the icon frame, 8x
"""
import struct
import sys
import zlib

FRAME, BLOCK, NAME = 128, 8192, b"BESLES-00000SRUSH"
GEN = (4 * FRAME, 36 * FRAME)


def cksum(f):
    c = 0
    for b in f[:127]:
        c ^= b
    return c


def fmt_card():
    card = bytearray(128 * 1024)

    def put(n, f):
        f[127] = cksum(f)
        card[n * FRAME:(n + 1) * FRAME] = f
    for n in (0, 63):
        f = bytearray(FRAME)
        f[0:2] = b"MC"
        put(n, f)
    for n in range(1, 16):
        f = bytearray(FRAME)
        struct.pack_into("<IIH", f, 0, 0xA0, 0, 0xFFFF)
        put(n, f)
    for n in range(16, 36):
        f = bytearray(FRAME)
        struct.pack_into("<I", f, 0, 0xFFFFFFFF)
        struct.pack_into("<H", f, 8, 0xFFFF)
        put(n, f)
    return card


def files(card):
    if card[:2] != b"MC":
        sys.exit("not a formatted card")
    for n in range(1, 16):
        f = card[n * FRAME:(n + 1) * FRAME]
        if f[0] == 0x51:
            yield n, bytes(f[10:30]).split(b"\0")[0], struct.unpack_from("<I", f, 4)[0], cksum(f) == f[127]


def gens(card):
    """[(side, offset, counter, language, vibration, data)] of the valid ones, newest first"""
    out = []
    for n, name, _, _ in files(card):
        if name != NAME:
            continue
        for side, off in enumerate(GEN):
            g = card[n * BLOCK + off:n * BLOCK + off + 820]
            magic, ver, size, counter, lang, rumble = struct.unpack_from("<4sHHIBB", g)
            crc, = struct.unpack_from("<I", g, 28)
            ok = magic == b"SRMC" and ver == 1 and size == 788 and zlib.crc32(g[:28] + g[32:]) == crc
            ok = ok and zlib.crc32(g[36:]) == struct.unpack_from("<I", g, 32)[0]
            print(f"  generation {'AB'[side]}: {'valid' if ok else 'blank' if not g[0] else 'DAMAGED'} counter {counter} "
                  f"language {lang} vibration {rumble} data crc {struct.unpack_from('<I', g, 32)[0]:08x}")
            if ok:
                out.append((side, n * BLOCK + off, counter, lang, rumble, bytes(g[32:])))
    return sorted(out, key=lambda g: -g[2])


def main(a):
    cmd, path = a[0], a[1]
    if cmd in ("format", "raw", "fill"):
        card = bytearray(128 * 1024) if cmd == "raw" else fmt_card()
        for k in range(int(a[2]) if cmd == "fill" else 0):
            f = bytearray(FRAME)
            struct.pack_into("<IIH", f, 0, 0x51, BLOCK, 0xFFFF)
            f[10:10 + 18] = b"BASLUS-99999FILL%02d" % k
            f[127] = cksum(f)
            card[(1 + k) * FRAME:(2 + k) * FRAME] = f
            card[(1 + k) * BLOCK:(1 + k) * BLOCK + 4] = b"SC\x11\x01"
        open(path, "wb").write(card)
        return 0
    card = bytearray(open(path, "rb").read())
    if cmd == "show":
        for n, name, size, ok in files(card):
            title = bytes(card[n * BLOCK + 4:n * BLOCK + 0x44]).split(b"\0\0")[0].decode("shift_jis", "replace")
            print(f"block {n}: {name.decode('latin1')} {size} B directory {'ok' if ok else 'BAD'} title {title}")
        return 0 if gens(card) else 1
    if cmd == "icon":
        from PIL import Image
        for n, name, _, _ in files(card):
            if name == NAME:
                clut = struct.unpack_from("<16H", card, n * BLOCK + 0x60)
                px = card[n * BLOCK + FRAME:n * BLOCK + 2 * FRAME]
                im = Image.new("RGB", (16, 16))
                for i in range(256):
                    c = clut[px[i >> 1] >> (4 * (i & 1)) & 15]
                    im.putpixel((i & 15, i >> 4), tuple((c >> s & 31) * 255 // 31 for s in (0, 5, 10)))
                im.resize((128, 128), 0).save(a[2])
        return 0
    g = gens(card)
    if not g:
        return 1
    if cmd == "save":
        open(a[2], "wb").write(g[0][5])
    elif cmd == "corrupt":
        for k in {"new": g[:1], "old": g[1:2], "both": g}[a[2]]:
            card[k[1] + 200] ^= 0x40
        open(path, "wb").write(card)
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))

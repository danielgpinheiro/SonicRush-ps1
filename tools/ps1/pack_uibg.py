#!/usr/bin/env python3
"""UIBG.BIN: the title-card and results backgrounds (DC ui/ui_bg.c) for the PS1.

    python3 -I tools/ps1/pack_uibg.py build/ps1/packs/UIBG.BIN

The DS draws them on BG layers; the Dreamcast keeps them as UI sprite resources `ui/res/tcbg_<n>` (n = act_com
file: zone + 6 normal, zone + 0x10 boss; 0x0e / 0x18 for zone > 8) and `ui/res/cldm_<chara>`. Each is one 256x256
PVR-twiddled 4bpp page (`atlas0.pt4`) and one 16-colour palette.

On the PS1 there is no spare 256x256 page in a full zone (14 sprite pages), so they are not resident: the UI module
loads one when the title card or the results start (ps1/render/ps1_spr.cpp ps1UiBgLoad) into the time-shared UI page
(768, 0) that the stage block cache lends while the card or the tally covers the stage, and the CLUT into sprite
CLUT slot 119 (tcbg) / 118 (cldm).

Layout: entry i = 16 sectors (32 KiB) = 256 rows x 64 halfwords of linear 4bpp texels (rows 0..254 used), with the
16-colour PS1 CLUTs of palettes 0 and 1 in the first 64 bytes of row 255. Order: ENTRY_IDS below. The sprite packs carry the matching
frames.bin (VFS0) and STBL image records (page 14, clut 118/119); pack_zone_spr.py adds them.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from pack_zone_spr import load_bac_images  # noqa: E402

ENTRY_IDS = [f"tcbg_{n}" for n in list(range(6, 15)) + list(range(16, 25))] + ["cldm_0", "cldm_1"]
UI_PAGE = 14          # ps1_spr.cpp kPageX[14] = 768, kPageY[14] = 0 (borrowed block-cache cells)
# palette k of an entry -> sprite CLUT slot (rows 499..504, 20 a row): tcbg 119 / 117, cldm 118 / 116
CLUT_SLOTS = {"tcbg": (119, 117), "cldm": (118, 116)}


def entry_clut(eid: str, pal: int = 0) -> int:
    return CLUT_SLOTS[eid[:4]][pal]


def image_palettes(rdir: Path) -> list[int]:
    """palette index of each image (palettes.bin DCPL image_pal), 0 when absent"""
    pb = (rdir / "palettes.bin").read_bytes() if (rdir / "palettes.bin").exists() else b""
    if pb[:4] != b"DCPL":
        return []
    _m, _v, npg, nimg, nanm, npal = struct.unpack_from("<4sHHHHH", pb, 0)
    o = 16 + ((npg + 3) & ~3) + 34 * npal
    return [v if v != 0xFFFF else 0 for v in struct.unpack_from(f"<{nimg}H", pb, o)]


def image_rects(fb: bytes):
    npg, nimg = struct.unpack_from("<HH", fb, 6)
    off = 16 + 4 * npg
    return [struct.unpack_from("<HHHHH", fb, off + 16 * i) for i in range(nimg)]


def build_entry(rdir: Path) -> bytes:
    fb, imgs, _pals, _anim = load_bac_images(rdir)
    rects = image_rects(fb)
    pals = image_palettes(rdir) or [0] * len(rects)
    page = bytearray(256 * 128)
    cluts: dict[int, list[int]] = {}
    for (pg, ix, iy, w, h), im, pk in zip(rects, imgs, pals):
        if pg != 0 or w == 0 or h == 0:
            continue
        if iy + h > 255:
            raise SystemExit(f"pack_uibg: {rdir.name} image reaches row {iy + h} (row 255 holds the CLUT)")
        if pk > 1:
            raise SystemExit(f"pack_uibg: {rdir.name} uses palette {pk} (2 per entry)")
        if cluts.setdefault(pk, im["clut"]) != im["clut"]:
            raise SystemExit(f"pack_uibg: {rdir.name} palette {pk} differs between images")
        for row in range(h):
            for col in range(w):
                x, y = ix + col, iy + row
                v = im["indices"][row * w + col] & 15
                b = y * 128 + (x >> 1)
                page[b] |= (v << 4) if (x & 1) else v
    for pk in (0, 1):
        page[255 * 128 + 32 * pk:255 * 128 + 32 * pk + 32] = struct.pack("<16H", *cluts.get(pk, [0] * 16))
    return bytes(page)


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    root = Path(__file__).resolve().parents[2]
    res = root / "build/dreamcast/ui/res"
    out = bytearray()
    for eid in ENTRY_IDS:
        rdir = res / eid
        if not (rdir / "frames.bin").exists():
            raise SystemExit(f"pack_uibg: {rdir} missing (run the Dreamcast UI converter)")
        out += build_entry(rdir)
    p = Path(sys.argv[1])
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(bytes(out))
    print(f"pack_uibg: {len(ENTRY_IDS)} entries, {len(out):,} B")


if __name__ == "__main__":
    main()

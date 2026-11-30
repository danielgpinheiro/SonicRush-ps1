"""rushconv: the Sonic Rush PS1 asset converter (bring-your-own-ROM).

Usage:
    python3 tools/ps1/rushconv/cli.py all   [--rom extract/eur] [--out build/ps1/packs]
    python3 tools/ps1/rushconv/cli.py one   z11 [--out build/ps1/packs]
    python3 tools/ps1/rushconv/cli.py check [--rom extract/eur] [--out build/ps1/packs]

The converter is deterministic and offline: it reads only the extracted DS
ROM tree (`tools/ps1/extract_rom.py`), never the ROM itself, and never writes
anything derived from the ROM into git.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))

from rushconv import pak, stage  # noqa: E402

MANIFEST = "manifest.json"


def _rom_sha1(rom: Path) -> str | None:
    stamp = Path(rom) / "extract.json"
    if not stamp.exists():
        return None
    try:
        return json.loads(stamp.read_text()).get("rom_sha1")
    except (OSError, ValueError):
        return None


def write_manifest(out: Path, rom: Path, packs: list[dict], seconds: float) -> dict:
    man = {"magic": "RPAK-MANIFEST", "version": 1, "rom_sha1": _rom_sha1(rom),
           "packs": packs, "seconds": round(seconds, 2)}
    (out / MANIFEST).write_text(json.dumps(man, indent=1) + "\n")
    return man


def cmd_all(args) -> int:
    rom, out = Path(args.rom), Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    packs = []
    for slot in stage.available(rom):
        sid = slot[3]
        data = stage.convert(sid, rom)
        (out / (sid + ".PAK")).write_bytes(data)
        record = stage.describe(sid, rom)
        if record["sha256"] != hashlib.sha256(data).hexdigest():
            raise SystemExit("%s: converter is not deterministic" % sid)
        packs.append(record)
        print("%-3s %7d B  blocks %4d  objs %4d  rings %4d  decor %4d"
              % (sid, record["bytes"], record["num_blocks"], record["counts"]["objects"],
                 record["counts"]["rings"], record["counts"]["decorations"]))
    man = write_manifest(out, rom, packs, time.time() - t0)
    print("rushconv: %d packs, %.1f s, manifest %s" % (len(packs), man["seconds"], out / MANIFEST))
    return 0


def cmd_one(args) -> int:
    rom, out = Path(args.rom), Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    sid = args.stage
    data = stage.convert(sid, rom)
    (out / (sid + ".PAK")).write_bytes(data)
    record = stage.describe(sid, rom)
    print(json.dumps(record, indent=1))
    return 0


def _check_palette(tag: str, pal: bytes) -> None:
    if len(pal) != 512:
        raise ValueError("%s: palette is %d bytes, expected 512" % (tag, len(pal)))
    values = struct.unpack("<256H", pal)
    if values[0] != 0:
        raise ValueError("%s: palette index 0 is not transparent (0x%04x)" % (tag, values[0]))
    for i, value in enumerate(values[1:], 1):
        if not value & 0x8000:
            raise ValueError("%s: palette index %d is not opaque (STP=0)" % (tag, i))


def _check_vram(tag: str, table: bytes) -> list[tuple]:
    if not table or len(table) % stage.VRAM_ENTRY:
        raise ValueError("%s: VRAM table is not a whole number of entries" % tag)
    rects = []
    for off in range(0, len(table), stage.VRAM_ENTRY):
        name, x, y, w, h, bpp, kind, _reserved = struct.unpack_from(stage.VRAM_FMT, table, off)
        name = name.decode("latin-1")
        if x + w > 1024 or y + h > 512 or w == 0 or h == 0:
            raise ValueError("%s: VRAM rect %s is out of bounds" % (tag, name))
        if bpp not in (4, 8, 16):
            raise ValueError("%s: VRAM rect %s has bpp %d" % (tag, name, bpp))
        rects.append((name, x, y, w, h, bpp, kind))
    for i, a in enumerate(rects):
        for b in rects[i + 1:]:
            if a[1] < b[1] + b[3] and b[1] < a[1] + a[3] and a[2] < b[2] + b[4] and b[2] < a[2] + a[4]:
                raise ValueError("%s: VRAM rect %s overlaps %s" % (tag, a[0], b[0]))
    return rects


def _check_prefix(tag: str, table: bytes, counts: list[int]) -> None:
    if len(table) != 4 * (len(counts) + 1):
        raise ValueError("%s: prefix table has the wrong size" % tag)
    values = struct.unpack("<%dI" % (len(counts) + 1), table)
    if values[0] != 0 or values[-1] != sum(counts):
        raise ValueError("%s: prefix table does not start at 0 / end at the count" % tag)
    if any(b < a for a, b in zip(values, values[1:])):
        raise ValueError("%s: prefix table is not monotonic" % tag)


def check_pack(sid: str, rom: Path, image: bytes) -> dict:
    p = pak.parse(image)
    tags = [s["tag"] for s in p["sections"]]
    required = ["INFO", "CLUT", "BLKS", "LAYA", "LAYB", "COLH", "COLA", "COLX", "SPLT", "OBJS",
                "OBJR", "RNGS", "RNGR", "DECO", "DECR", "VRAM", "CHR0"]
    if tags != required:
        raise ValueError("%s: section order %s is not %s" % (sid, tags, required))
    sec = p["by_tag"]
    m = stage.load_map(rom, sid)
    e = stage.load_eve(rom, sid)
    stage_slot, zone, act, _ = stage.slot_for(sid)
    info = struct.unpack(stage.INFO_FMT, sec["INFO"]["data"])
    if info[0:3] != (stage_slot, zone, act):
        raise ValueError("%s: INFO slot bytes do not match the stage id" % sid)
    w, h, nblocks, nchars, cols, rows = info[4:10]
    nobj, nring, ndecor, map_w, map_h = info[12:17]
    if (w, h) != stage.layer_words(m["a"])[:2]:
        raise ValueError("%s: INFO map size is wrong" % sid)
    if nblocks != len(m["bk"]) // 128 or nblocks * 128 != len(sec["BLKS"]["data"]):
        raise ValueError("%s: block count does not match the block set" % sid)
    if nchars != 1024 or len(sec["CHR0"]["data"]) != 65536:
        raise ValueError("%s: char page is not 1024 chars x 64 bytes" % sid)
    if map_w != w * 64 or map_h != h * 64:
        raise ValueError("%s: INFO pixel size is wrong" % sid)
    if sec["LAYA"]["data"] != m["a"] or sec["LAYB"]["data"] != m["b"]:
        raise ValueError("%s: layer maps are not identity copies" % sid)
    for tag, raw in (("COLH", m["df"]), ("COLA", m["di"]), ("COLX", m["at"]), ("SPLT", m["ca"])):
        if sec[tag]["data"] != raw:
            raise ValueError("%s: %s is not identical to the DS file" % (sid, tag))
    _check_palette(sid, sec["CLUT"]["data"])
    rects = _check_vram(sid, sec["VRAM"]["data"])
    if [r[0] for r in rects] != ["CHR0", "CLUT"]:
        raise ValueError("%s: upload table does not name CHR and PAL" % sid)
    if rects[0][5] != 8 or rects[0][3] != 128 or rects[0][4] != 256:
        raise ValueError("%s: CHR is not a 256x256 8bpp page" % sid)
    if rects[1][5] != 8 or rects[1][3] != 256 or rects[1][6] != stage.VRAM_KIND_CLUT:
        raise ValueError("%s: PAL is not a 256-entry CLUT" % sid)

    placements = stage._entries(e, sid)
    if (cols, rows) != (placements["cols"], placements["rows"]):
        raise ValueError("%s: INFO region grid is wrong" % sid)
    if (nobj, nring, ndecor) != (len(placements["objects"]), len(placements["rings"]),
                                 len(placements["decor"])):
        raise ValueError("%s: INFO placement counts are wrong" % sid)
    if len(sec["OBJS"]["data"]) != 12 * nobj or len(sec["RNGS"]["data"]) != 4 * nring:
        raise ValueError("%s: placement section sizes are wrong" % sid)
    if len(sec["DECO"]["data"]) != 8 * ndecor:
        raise ValueError("%s: decoration section size is wrong" % sid)
    _check_prefix(sid + " OBJR", sec["OBJR"]["data"], _counts(placements["objects"], cols * rows))
    _check_prefix(sid + " RNGR", sec["RNGR"]["data"], _counts(placements["rings"], cols * rows))
    _check_prefix(sid + " DECR", sec["DECR"]["data"], _counts(placements["decor"], cols * rows))
    # Placements must decode back to the same absolute positions.
    objs = [struct.unpack_from("<HHHHbbBB", sec["OBJS"]["data"], i * 12) for i in range(nobj)]
    expect = [(x, y, typ, fl, p0, p1, p2, p3)
              for _r, x, y, typ, fl, p0, p1, p2, p3 in placements["objects"]]
    if objs != expect:
        raise ValueError("%s: object placements do not round-trip" % sid)
    return {"id": sid, "bytes": len(image), "sections": len(tags)}


def _counts(items: list, nreg: int) -> list[int]:
    counts = [0] * nreg
    for item in items:
        counts[item[0]] += 1
    return counts


def cmd_check(args) -> int:
    rom, out = Path(args.rom), Path(args.out)
    man_path = out / MANIFEST
    if not man_path.exists():
        raise SystemExit("check: %s is missing; run `cli.py all` first" % man_path)
    man = json.loads(man_path.read_text())
    if man.get("magic") != "RPAK-MANIFEST" or man.get("version") != 1:
        raise SystemExit("check: unexpected manifest format")
    errors = 0
    checked = 0
    for record in man["packs"]:
        sid = record["id"]
        path = out / (sid + ".PAK")
        try:
            image = path.read_bytes()
            if hashlib.sha256(image).hexdigest() != record["sha256"]:
                raise ValueError("sha256 differs from the manifest")
            if image != stage.convert(sid, rom):
                raise ValueError("a rebuild in memory produced different bytes")
            check_pack(sid, rom, image)
        except (OSError, ValueError) as exc:
            errors += 1
            print("FAIL %-4s %s" % (sid, exc))
        else:
            checked += 1
            print("ok   %-4s %7d B" % (sid, len(image)))
    present = sorted(p.stem for p in out.glob("*.PAK"))
    extras = sorted(set(present) - {r["id"] for r in man["packs"]})
    if extras:
        print("note: %d pack(s) not in the manifest: %s" % (len(extras), ", ".join(extras)))
    print("rushconv check: %d packs verified, %d failed" % (checked, errors))
    return 1 if errors else 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Sonic Rush PS1 asset converter")
    ap.add_argument("--rom", default=str(ROOT / "extract" / "eur"),
                    help="extracted ROM tree (tools/ps1/extract_rom.py)")
    ap.add_argument("--out", default=str(ROOT / "build" / "ps1" / "packs"))
    sub = ap.add_subparsers(dest="command", required=True)
    sub.add_parser("all", help="convert every stage with map data")
    one = sub.add_parser("one", help="convert one stage")
    one.add_argument("stage")
    sub.add_parser("check", help="verify determinism, identity and VRAM rules")
    args = ap.parse_args(argv)
    if args.command == "all":
        return cmd_all(args)
    if args.command == "one":
        return cmd_one(args)
    return cmd_check(args)


if __name__ == "__main__":
    sys.exit(main())

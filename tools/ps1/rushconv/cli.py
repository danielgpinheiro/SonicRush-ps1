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

from rushconv import audio, bac, bg, model, pak, srb, stage  # noqa: E402

MANIFEST = "manifest.json"


def _rom_sha1(rom: Path) -> str | None:
    stamp = Path(rom) / "extract.json"
    if not stamp.exists():
        return None
    try:
        return json.loads(stamp.read_text()).get("rom_sha1")
    except (OSError, ValueError):
        return None


def write_manifest(out: Path, rom: Path, packs: list[dict], seconds: float,
def write_manifest(out: Path, rom: Path, packs: list[dict],
                   assets: dict | None = None) -> dict:
    man = {"magic": "RPAK-MANIFEST", "version": 1, "rom_sha1": _rom_sha1(rom),
           "packs": packs}
    if assets:
        man["assets"] = assets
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
    bac_result = bac.convert(ROOT / "build" / "dreamcast" / "sprites")
    bac_image = pak.build(bac_result["sections"])
    (out / "BAC.PAK").write_bytes(bac_image)
    bac_record = {"bytes": len(bac_image), "sha256": hashlib.sha256(bac_image).hexdigest(),
                  "bacs": len(bac_result["bacs"]), "pages": bac_result["pages"],
                  "palettes": bac_result["palettes"], "images": bac_result["images"],
                  "anims": bac_result["anims"], "frames": bac_result["frames"],
                  "events": bac_result["events"], "aliases": bac_result["aliases"]}
    if bac_record["sha256"] != hashlib.sha256(pak.build(bac_result["sections"])).hexdigest():
        raise SystemExit("BAC.pak: converter is not deterministic")
    print("BAC %d BACs, %d pages, %d images, %d frames, %d events, %d B"
          % (bac_record["bacs"], bac_record["pages"], bac_record["images"], bac_record["frames"],
             bac_record["events"], bac_record["bytes"]))
    assets = {"BAC.PAK": bac_record}
    mod = model.build_models()
    mod_image = pak.build(mod["sections"])
    (out / "MODELS.PAK").write_bytes(mod_image)
    assets["MODELS.PAK"] = {
        "bytes": len(mod_image), "sha256": hashlib.sha256(mod_image).hexdigest(),
        "models": mod["models"], "joints": mod["joints"], "palettes": mod["palettes"],
        "cluts": mod["cluts"],
        "materials": mod["materials"], "textures": mod["textures"], "pages": mod["pages"],
        "limbs": mod["limbs"], "vertices": mod["vertices"], "faces": mod["faces"]}
    print("MODELS %d models, %d joints, %d limbs, %d vertices, %d faces, %d pages, %d B"
          % (mod["models"], mod["joints"], mod["limbs"], mod["vertices"], mod["faces"],
             mod["pages"], len(mod_image)))
    anim = model.build_anims()
    anim_image = pak.build(anim["sections"])
    (out / "ANIMS.PAK").write_bytes(anim_image)
    assets["ANIMS.PAK"] = {
        "bytes": len(anim_image), "sha256": hashlib.sha256(anim_image).hexdigest(),
        "anims": anim["anims"], "samples": anim["bytes"], "kinds": anim["kinds"]}
    print("ANIMS %d animations, %d sample bytes, %d B" % (anim["anims"], anim["bytes"], len(anim_image)))
    music = audio.build()
    assets["MUSIC"] = music
    print("MUSIC %d streams, %d sectors, %d loops, %d B" % (music["files"], music["sectors"],
                                                            music["loops"], music["bytes"]))
    sfx = srb.build()
    assets["SRB"] = sfx
    print("SRB %d banks, %d waves, %d B" % (sfx["banks"], sfx.get("waves", 0),
                                            sum(v["bytes"] for k, v in sfx.items()
                                                if isinstance(v, dict))))
    man = write_manifest(out, rom, packs, time.time() - t0, assets)
    man = write_manifest(out, rom, packs, assets)
    print("rushconv: %d packs, %.1f s, manifest %s" % (len(packs), time.time() - t0, out / MANIFEST))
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


def _check_bg_palette(tag: str, pal: bytes) -> None:
    if len(pal) != 512:
        raise ValueError("%s: background palette is %d bytes, expected 512" % (tag, len(pal)))
    values = struct.unpack("<256H", pal)
    for i, value in enumerate(values):
        if i % 16 == 0:
            if value != 0:
                raise ValueError("%s: bank %d index 0 is not transparent" % (tag, i // 16))
        elif not value & 0x8000:
            raise ValueError("%s: bank %d index %d is not opaque" % (tag, i // 16, i % 16))


def check_pack(sid: str, rom: Path, image: bytes) -> dict:
    p = pak.parse(image)
    tags = [s["tag"] for s in p["sections"]]
    core = ["INFO", "BLKS", "SPR1", "LAYA", "LAYB", "COLH", "COLA", "COLX", "SPLT", "OBJS",
            "OBJR", "RNGS", "RNGR", "DECO", "DECR"]
    has_bg = "BGPT" in tags
    if tags[:len(core)] != core:
        raise ValueError("%s: section order does not start with %s" % (sid, core))
    pos = len(core)
    if has_bg:
        middle = ["BGPT", "BGMP"] + (["BGAP"] if "BGAP" in tags else [])
        if tags[pos:pos + len(middle)] != middle:
            raise ValueError("%s: background section order is wrong" % sid)
        pos += len(middle)
        if tags[pos:] != ["VRAM", "CLUT", "CHR0", "CHRE", "CHRO", "BGPL", "BGCH"]:
            raise ValueError("%s: upload section order is wrong: %s" % (sid, tags[pos:]))
    elif tags[pos:] != ["VRAM", "CLUT", "CHR0", "CHRE", "CHRO"]:
        raise ValueError("%s: upload section order is wrong: %s" % (sid, tags[pos:]))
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
    if len(sec["SPR1"]["data"]) != nblocks * 2 or len(sec["CHRE"]["data"]) != 128 \
            or len(sec["CHRO"]["data"]) != 128:
        raise ValueError("%s: supertile or opacity section size is wrong" % sid)
    blocks = sec["BLKS"]["data"]
    for b in range(nblocks):
        flags = struct.unpack_from("<H", sec["SPR1"]["data"], b * 2)[0]
        words = struct.unpack_from("<64H", blocks, b * 128)
        for bit in range(16):
            if not flags & (1 << bit):
                continue
            i = ((bit // 4) * 2) * 8 + (bit % 4) * 2
            ws = (words[i], words[i + 1], words[i + 8], words[i + 9])
            low = [w & 0x3FF for w in ws]
            base = low[0]
            if len({w >> 10 for w in ws}) != 1 or base & 1 or base % 64 >= 32 \
                    or low[1] != base + 1 or low[2] != base + 32 or low[3] != base + 33:
                raise ValueError("%s: block %d SPR1 bit %d is not a 2x2 quad" % (sid, b, bit))
    if map_w != w * 64 or map_h != h * 64:
        raise ValueError("%s: INFO pixel size is wrong" % sid)
    if sec["LAYA"]["data"] != m["a"] or sec["LAYB"]["data"] != m["b"]:
        raise ValueError("%s: layer maps are not identity copies" % sid)
    for tag, raw in (("COLH", m["df"]), ("COLA", m["di"]), ("COLX", m["at"]), ("SPLT", m["ca"])):
        if sec[tag]["data"] != raw:
            raise ValueError("%s: %s is not identical to the DS file" % (sid, tag))
    _check_palette(sid, sec["CLUT"]["data"])
    rects = _check_vram(sid, sec["VRAM"]["data"])
    want_rects = ["CHR0", "CLUT"] + (["BGCH", "BGPL"] if has_bg else [])
    if [r[0] for r in rects] != want_rects:
        raise ValueError("%s: upload table names %s, expected %s" % (sid, [r[0] for r in rects], want_rects))
    if rects[0][5] != 8 or rects[0][3] != 128 or rects[0][4] != 256:
        raise ValueError("%s: CHR0 is not a 256x256 8bpp page" % sid)
    if rects[1][5] != 8 or rects[1][3] != 256 or rects[1][6] != stage.VRAM_KIND_CLUT:
        raise ValueError("%s: CLUT is not a 256-entry CLUT" % sid)
    if has_bg:
        if rects[2][5] != 4 or rects[2][3] != 64 or rects[2][4] != 256:
            raise ValueError("%s: BGCH is not a 256x256 4bpp page" % sid)
        if rects[3][5] != 4 or rects[3][3] != 256 or rects[3][6] != stage.VRAM_KIND_CLUT:
            raise ValueError("%s: BGPL is not a 256-entry 4bpp CLUT block" % sid)
        e_bg = stage.load_eve(rom, sid)
        if e_bg["bbg"] is None:
            raise ValueError("%s: has background sections but no BBG" % sid)
        b = bg.parse(e_bg["bbg"])
        if sec["BGMP"]["data"] != struct.pack("<HH", b["width"], b["height"]) + b["screen"]:
            raise ValueError("%s: BGMP is not the decoded tilemap" % sid)
        if sec["BGCH"]["data"] != bg.ps1_page(b["chars"]):
            raise ValueError("%s: BGCH is not the 4bpp char page" % sid)
        _check_bg_palette(sid + " BGPL", sec["BGPL"]["data"])
        if struct.unpack("<I", sec["BGPT"]["data"])[0] != bg.backdrop(b["palette"]):
            raise ValueError("%s: BGPT is not palette entry 0" % sid)
        extras = [raw for _name, raw in e_bg["extra_bbg"]]
        if extras:
            data = sec["BGAP"]["data"]
            if struct.unpack_from("<H", data, 0)[0] != len(extras) or len(data) != 2 + 512 * len(extras):
                raise ValueError("%s: BGAP count is wrong" % sid)
            for i, raw in enumerate(extras):
                expect = bg.ps1_palette(bg.parse(raw)["palette"])
                if data[2 + i * 512:2 + (i + 1) * 512] != expect:
                    raise ValueError("%s: BGAP palette %d differs" % (sid, i))
        elif "BGAP" in sec:
            raise ValueError("%s: BGAP present without alternate palettes" % sid)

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


def _check_bac(image: bytes, record: dict) -> dict:
    p = pak.parse(image)
    tags = [s["tag"] for s in p["sections"]]
    required = ["BCMH", "BCAL", "BCIM", "BCPL", "BCAN", "BCFR", "BCEV", "BCPH", "BCPG"]
    if tags != required:
        raise ValueError("BAC: section order %s is not %s" % (tags, required))
    sec = p["by_tag"]
    bcmh = sec["BCMH"]["data"]
    n_bacs = struct.unpack_from("<H", bcmh, 0)[0]
    if len(bcmh) != 2 + 20 * n_bacs or n_bacs != record["bacs"]:
        raise ValueError("BAC: BCMH count/size mismatch")
    spans = []
    for i in range(n_bacs):
        h, fi, ni, fa, na, ff, nf, fe, ne = struct.unpack_from("<IHHHHHHHH", bcmh, 2 + i * 20)
        spans.append((h, fi, ni, fa, na, ff, nf, fe, ne))
    bcal = sec["BCAL"]["data"]
    n_alias = struct.unpack_from("<I", bcal, 0)[0]
    if len(bcal) != 4 + 8 * n_alias or n_alias != record["aliases"]:
        raise ValueError("BAC: BCAL count/size mismatch")
    for i in range(n_alias):
        _h, idx, _pad = struct.unpack_from("<IHH", bcal, 4 + i * 8)
        if idx >= n_bacs:
            raise ValueError("BAC: alias %d names BAC %d" % (i, idx))
    bcim = sec["BCIM"]["data"]
    n_images = struct.unpack_from("<H", bcim, 0)[0]
    if len(bcim) != 2 + 20 * n_images or n_images != record["images"]:
        raise ValueError("BAC: BCIM count/size mismatch")
    pages = struct.unpack_from("<H", sec["BCPH"]["data"], 0)[0]
    if pages != record["pages"] or len(sec["BCPG"]["data"]) != pages * bac.PAGE_BYTES:
        raise ValueError("BAC: page pool size mismatch")
    for i in range(n_images):
        page, flags, pal, x, y, w, h, ox, oy, split, _pad = struct.unpack_from("<BBHHHHHhhHH", bcim, 2 + i * 20)
        if page >= pages or x & 1 or x + w > bac.PAGE or y + h > bac.PAGE:
            raise ValueError("BAC: image %d rect/page is invalid" % i)
        if split != bac.NONE:
            if split >= n_images or bcim[2 + split * 20] != page:
                raise ValueError("BAC: image %d split target is invalid" % i)
    bcpl = sec["BCPL"]["data"]
    n_pal = struct.unpack_from("<H", bcpl, 0)[0]
    if len(bcpl) != 2 + 32 * n_pal or n_pal != record["palettes"]:
        raise ValueError("BAC: BCPL count/size mismatch")
    for pal in range(n_pal):
        values = struct.unpack_from("<16H", bcpl, 2 + pal * 32)
        if values[0] != 0:
            raise ValueError("BAC: palette %d entry 0 is not transparent" % pal)
        if any(not v & 0x8000 for v in values[1:]):
            raise ValueError("BAC: palette %d has a non-opaque entry" % pal)
    bcan = sec["BCAN"]["data"]
    n_anims = struct.unpack_from("<H", bcan, 0)[0]
    if len(bcan) != 2 + 10 * n_anims or n_anims != record["anims"]:
        raise ValueError("BAC: BCAN count/size mismatch")
    for i in range(n_anims):
        first, count, loop, nxt, fmt, _pad = struct.unpack_from("<HHhhBB", bcan, 2 + i * 10)
        if not (loop == -1 or 0 <= loop < count) or not (nxt == -1 or nxt < n_anims):
            raise ValueError("BAC: animation %d loop/next is invalid" % i)
    bcfr = sec["BCFR"]["data"]
    n_frames = struct.unpack_from("<H", bcfr, 0)[0]
    if len(bcfr) != 2 + 16 * n_frames or n_frames != record["frames"]:
        raise ValueError("BAC: BCFR count/size mismatch")
    bcev = sec["BCEV"]["data"]
    n_events = struct.unpack_from("<H", bcev, 0)[0]
    if len(bcev) != 2 + 12 * n_events or n_events != record["events"]:
        raise ValueError("BAC: BCEV count/size mismatch")
    for i in range(n_frames):
        img, duration, first_event, count, _pad, l, t, r, b = struct.unpack_from("<HHHBBhhhh", bcfr, 2 + i * 16)
        if not (img == bac.NONE or img < n_images) or duration == 0:
            raise ValueError("BAC: frame %d image/duration is invalid" % i)
        if first_event + count > n_events:
            raise ValueError("BAC: frame %d event range is invalid" % i)
    # spans: contiguous and inside the arrays
    for h, fi, ni, fa, na, ff, nf, fe, ne in spans:
        if fi + ni > n_images or fa + na > n_anims or ff + nf > n_frames or fe + ne > n_events:
            raise ValueError("BAC: a BAC's spans run past its arrays")
    import zlib
    crcs = sec["BCPH"]["data"][2:]
    for page in range(pages):
        body = sec["BCPG"]["data"][page * bac.PAGE_BYTES:(page + 1) * bac.PAGE_BYTES]
        if (zlib.crc32(body) & 0xFFFFFFFF) != struct.unpack_from("<I", crcs, page * 4)[0]:
            raise ValueError("BAC: page %d CRC mismatch" % page)
    return {"bacs": n_bacs, "pages": pages, "images": n_images, "palettes": n_pal,
            "anims": n_anims, "frames": n_frames, "events": n_events, "aliases": n_alias}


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
    assets = man.get("assets", {})
    for name, check, rebuild in (("MODELS.PAK", _check_models, model.build_models),
                                  ("ANIMS.PAK", _check_anims, model.build_anims)):
        if name not in assets:
            continue
        try:
            image = (out / name).read_bytes()
            record = assets[name]
            if hashlib.sha256(image).hexdigest() != record["sha256"]:
                raise ValueError("sha256 differs from the manifest")
            rebuilt = rebuild()
            if pak.build(rebuilt["sections"]) != image:
                raise ValueError("a rebuild in memory produced different bytes")
            info = check(image, record)
            print("ok   %-6s %7d B  %s" % (name[:4], len(image), info))
        except (OSError, ValueError) as exc:
            errors += 1
            print("FAIL %-6s %s" % (name[:4], exc))
    if "SRB" in assets:
        try:
            info = srb.check(assets["SRB"])
            print("ok   SRB   %7d B  %d banks, %d waves" % (info["bytes"], info["banks"], info["waves"]))
        except (OSError, ValueError) as exc:
            errors += 1
            print("FAIL SRB   %s" % exc)
    if "MUSIC" in assets:
        try:
            info = audio.check(assets["MUSIC"])
            print("ok   MUSIC %7d B  %d streams, %d loops" % (info["table"], info["files"], info["loops"]))
        except (OSError, ValueError) as exc:
            errors += 1
            print("FAIL MUSIC %s" % exc)
    if "BAC.PAK" in assets:
        try:
            image = (out / "BAC.PAK").read_bytes()
            record = assets["BAC.PAK"]
            if hashlib.sha256(image).hexdigest() != record["sha256"]:
                raise ValueError("sha256 differs from the manifest")
            rebuilt = bac.convert(ROOT / "build" / "dreamcast" / "sprites")
            if pak.build(rebuilt["sections"]) != image:
                raise ValueError("a rebuild in memory produced different bytes")
            info = _check_bac(image, record)
            print("ok   BAC  %7d B  %d BACs, %d pages, %d images, %d frames, %d events"
                  % (len(image), info["bacs"], info["pages"], info["images"], info["frames"], info["events"]))
        except (OSError, ValueError) as exc:
            errors += 1
            print("FAIL BAC  %s" % exc)
    extras = sorted(set(present) - {r["id"] for r in man["packs"]} - {"BAC", "MODELS", "ANIMS"})
    if extras:
        print("note: %d pack(s) not in the manifest: %s" % (len(extras), ", ".join(extras)))
    print("rushconv check: %d packs verified, %d failed" % (checked, errors))
    return 1 if errors else 0


def _check_models(image: bytes, record: dict) -> str:
    sections = pak.parse(image)["by_tag"]
    for tag in ("MDLH", "MJNT", "MPAL", "MMAT", "MTEX", "MLIM", "MVTX", "MFAC", "MTPG", "MTPL"):
        if tag not in sections:
            raise ValueError("missing section %s" % tag)
    headers = sections["MDLH"]["data"]
    if len(headers) != 64 * record["models"] or len(headers) % 64:
        raise ValueError("MDLH is not %d x 64 bytes" % record["models"])
    total_j = len(sections["MJNT"]["data"]) // 64
    total_p = len(sections["MPAL"]["data"]) // 8
    total_m = len(sections["MMAT"]["data"]) // 28
    total_t = len(sections["MTEX"]["data"]) // 12
    total_l = len(sections["MLIM"]["data"]) // 16
    total_v = len(sections["MVTX"]["data"]) // 20
    total_f = len(sections["MFAC"]["data"]) // 8
    pages = len(sections["MTPG"]["data"]) // model.PAGE_BYTES
    cluts = len(sections["MTPL"]["data"]) // 32
    if (total_j, total_p, total_m, total_t, total_l, total_v, total_f) != (
            record["joints"], record["palettes"], record["materials"], record["textures"],
            record["limbs"], record["vertices"], record["faces"]):
        raise ValueError("section counts differ from the manifest")
    if pages != record["pages"] or cluts != record["cluts"]:
        raise ValueError("texture pages differ from the manifest")
    verts = sections["MVTX"]["data"]
    faces = sections["MFAC"]["data"]
    limbs = sections["MLIM"]["data"]
    texes = sections["MTEX"]["data"]
    for i in range(record["models"]):
        (h, name, shift, joints, palettes, materials, textures, nlimbs, nverts, nfaces,
         fj, fp, fm, ft, fl, fv, ff) = struct.unpack_from(model.MODEL_FMT, headers, i * 64)
        if not 0 <= shift <= 14 or name[0:1] == b"\0":
            raise ValueError("model %d has a bad name or shift" % i)
        if fj + joints > total_j or fp + palettes > total_p or fm + materials > total_m:
            raise ValueError("model %d table runs past its section" % i)
        if ft + textures > total_t or fl + nlimbs > total_l or fv + nverts > total_v:
            raise ValueError("model %d table runs past its section" % i)
        if ff + nfaces > total_f:
            raise ValueError("model %d faces run past MFAC" % i)
        for t in range(textures):
            page, flags, pal, x, y, w, h = struct.unpack_from(model.TEX_FMT, texes, (ft + t) * 12)
            if page >= pages or pal >= cluts or x + w > 256 or y + h > 256 or not w * h:
                raise ValueError("model %d texture %d is out of bounds" % (i, t))
        for l in range(nlimbs):
            (palette, first_v, nv, first_f, nf, material, vis, default, flags,
             _pad) = struct.unpack_from(model.LIMB_FMT, limbs, (fl + l) * 16)
            if nv > 64 or first_v + nv > nverts or first_f + nf > nfaces:
                raise ValueError("model %d limb %d is out of bounds" % (i, l))
            if palette >= palettes or material >= materials:
                raise ValueError("model %d limb %d names a missing table entry" % (i, l))
            for f in range(nf):
                kind, _p, _p2, a, b, c, d = struct.unpack_from(model.FACE_FMT, faces, (ff + first_f + f) * 8)
                if kind not in (3, 4) or max(a, b, c) >= nv or (kind == 4 and d >= nv):
                    raise ValueError("model %d limb %d face %d is malformed" % (i, l, f))
        for v in range(nverts):
            _x, _y, _z, pal, _nx, _ny, _nz, _pad, _u, _w = struct.unpack_from(
                model.VTX_FMT, verts, (fv + v) * 20)
            if pal >= palettes:
                raise ValueError("model %d vertex %d has a bad palette" % (i, v))
    return "%d models, %d pages, %d palettes" % (record["models"], pages, cluts)


def _check_anims(image: bytes, record: dict) -> str:
    sections = pak.parse(image)["by_tag"]
    header = sections["ANMH"]["data"]
    blob = sections["ANMB"]["data"]
    if len(header) != 32 * record["anims"]:
        raise ValueError("ANMH is not %d x 32 bytes" % record["anims"])
    kinds = {1: 0, 2: 0, 3: 0, 4: 0, 5: 0}
    for i in range(record["anims"]):
        name, kind, frames, nodes, pad, ofs, size = struct.unpack_from(model.ANIM_FMT, header, i * 32)
        if kind not in kinds or name[0:1] == b"\0" or frames == 0 or nodes == 0:
            raise ValueError("animation %d header is malformed" % i)
        if size == 0 or ofs + size > len(blob):
            raise ValueError("animation %d data is out of bounds" % i)
        kinds[kind] += 1
    if {str(k): v for k, v in kinds.items()} != record["kinds"]:
        raise ValueError("animation kinds differ from the manifest")
    if len(blob) != record["samples"]:
        raise ValueError("ANMB size differs from the manifest")
    return "%d animations, %d sample bytes" % (record["anims"], len(blob))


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
    sub.add_parser("audio", help="convert and verify the XA music streams")
    args = ap.parse_args(argv)
    if args.command == "all":
        return cmd_all(args)
    if args.command == "one":
        return cmd_one(args)
    if args.command == "audio":
        print(json.dumps(audio.build(), indent=1))
        print(json.dumps(audio.check(), indent=1))
        return 0
    return cmd_check(args)


if __name__ == "__main__":
    sys.exit(main())

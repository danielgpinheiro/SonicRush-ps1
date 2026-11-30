"""PS1 XA music streams (P04-C): AICA-rendered music -> CD-XA, deterministic.

The Dreamcast build already rendered every SSEQ to AICA ADPCM WAVs
(`build/dreamcast/audio/music/<sdat>/<name>.wav`).  This module decodes each
one to PCM with the same renderer (`sseqrender aicadec`), encodes 37.8 kHz
stereo 4-bit XA with psxavenc, and makes the output reproducible: psxavenc
leaves 24 uninitialised bytes at the end of every 2,336-byte sector, which are
zeroed here.

MUSIC.TBL:

    0   'MUSIC-TBL' + version 1 (12 bytes, NUL padded)
    12  u32 record count
    16  records, 40 bytes each:
        u32 slug hash, char slug[24], u8 file, u8 channel, u16 reserved,
        u32 sectors, u32 loop sector (0xFFFFFFFF = no loop)

Files are `xa/<slug>.XA`; the CD builder places them as Mode2 Form2 sectors
and patches `file` (1..) / `channel` (0..31) into the subheaders.
"""

from __future__ import annotations

import hashlib
import json
import os
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
AUDIO = REPO / "build" / "dreamcast" / "audio"
OUT = REPO / "build" / "ps1" / "audio"
RENDERER = AUDIO / "bin" / "sseqrender"
PSXAVENC = REPO.parent.parent / "third_party" / "psxavenc" / "build" / "psxavenc"
SECTOR = 2336
PAD = 24
SAMPLES_PER_SECTOR = 2016          # 18 sound groups x 112 nibbles per channel
SRC_RATE = 32728
XA_RATE = 37800
MAGIC = b"MUSIC-TBL v1"
HEADER = 16
RECORD = 40
HEADER_FMT = "<12sI"
RECORD_FMT = "<I24sBBHII"


def _manifest() -> dict:
    return json.loads((AUDIO / "manifest.json").read_text())


def _loop_table(man: dict) -> dict:
    """output path -> (loop_start, loop_end, rate) for the rendered music."""
    out = {}
    for e in man["entries"]:
        if e.get("kind") != "music" or not e.get("output"):
            continue
        out[Path(e["output"]).as_posix()] = (e.get("loop_start"), e.get("loop_end"),
                                             e.get("rate") or SRC_RATE, bool(e.get("loop")))
    return out


def _slug(path: Path) -> str:
    return path.parent.name + "__" + path.stem


def _zero_padding(data: bytes) -> bytes:
    if len(data) % SECTOR:
        raise ValueError("XA image is not a whole number of sectors")
    buf = bytearray(data)
    for off in range(0, len(buf), SECTOR):
        buf[off + SECTOR - PAD:off + SECTOR] = b"\0" * PAD
    return bytes(buf)


def encode(path: Path, tmp: Path) -> bytes:
    if not RENDERER.exists() or not PSXAVENC.exists():
        raise SystemExit("music: sseqrender or psxavenc is missing")
    tmp.mkdir(parents=True, exist_ok=True)
    slug = _slug(path)
    pcm = tmp / (slug + ".pcm.wav")
    xa = tmp / (slug + ".xa")
    subprocess.run([str(RENDERER), "aicadec", str(path), str(pcm)], check=True,
                   capture_output=True)
    subprocess.run([str(PSXAVENC), "-q", "-t", "xa", "-f", str(XA_RATE), "-c", "2",
                    "-b", "4", "-C", "0", str(pcm), str(xa)], check=True, capture_output=True)
    data = _zero_padding(xa.read_bytes())
    pcm.unlink(missing_ok=True)
    xa.unlink(missing_ok=True)
    return data


def build(force: bool = False) -> dict:
    files = sorted((AUDIO / "music").rglob("*.wav"))
    if not files:
        raise SystemExit("music: no rendered WAVs under %s" % (AUDIO / "music"))
    loops = _loop_table(_manifest())
    xa_dir = OUT / "xa"
    xa_dir.mkdir(parents=True, exist_ok=True)
    tmp = OUT / "tmp"
    missing = [(i, path, xa_dir / (_slug(path) + ".XA")) for i, path in enumerate(files)
               if force or not (xa_dir / (_slug(path) + ".XA")).exists()]
    if missing:
        with ThreadPoolExecutor(max_workers=6) as pool:
            list(pool.map(lambda item: item[2].write_bytes(encode(item[1], tmp)), missing))
    records = []
    total = 0
    for i, path in enumerate(files):
        slug = _slug(path)
        dest = xa_dir / (slug + ".XA")
        rel = path.relative_to(AUDIO).as_posix()
        loop_start, _loop_end, rate, looped = loops.get(rel, (None, None, SRC_RATE, False))
        data = dest.read_bytes()
        if len(data) % SECTOR:
            raise ValueError("%s: not a whole number of XA sectors" % dest.name)
        sectors = len(data) // SECTOR
        if looped and loop_start is not None:
            sample = round(loop_start * XA_RATE / rate)
            loop_sector = min(sectors - 1, sample // SAMPLES_PER_SECTOR)
        else:
            loop_sector = 0xFFFFFFFF
        file_no = 1 + i // 32
        channel = i % 32
        records.append((int.from_bytes(hashlib.sha1(slug.encode()).digest()[:4], "little"),
                        slug.encode()[:24].ljust(24, b"\0"), file_no, channel, 0,
                        sectors, loop_sector))
        total += sectors
    header = struct.pack(HEADER_FMT, MAGIC.ljust(12, b"\0"), len(records))
    table = header + b"".join(struct.pack(RECORD_FMT, *r) for r in records)
    (OUT / "MUSIC.TBL").write_bytes(table)
    if tmp.exists():
        for leftover in tmp.iterdir():
            leftover.unlink()
        tmp.rmdir()
    return {"files": len(records), "sectors": total,
            "bytes": total * SECTOR, "table": len(table),
            "loops": sum(1 for r in records if r[6] != 0xFFFFFFFF)}


def check(expected: dict | None = None) -> dict:
    xa_dir = OUT / "xa"
    table = OUT / "MUSIC.TBL"
    if not table.exists():
        raise SystemExit("music: MUSIC.TBL is missing; run `cli.py audio`")
    data = table.read_bytes()
    magic, count = struct.unpack_from(HEADER_FMT, data, 0)
    if magic.rstrip(b"\0") != MAGIC or len(data) != HEADER + RECORD * count:
        raise ValueError("MUSIC.TBL header or size is wrong")
    files = sorted(xa_dir.glob("*.XA"))
    if len(files) != count:
        raise ValueError("%d XA files, table says %d" % (len(files), count))
    loops = 0
    for i in range(count):
        digest, slug, file_no, channel, _r, sectors, loop_sector = struct.unpack_from(
            RECORD_FMT, data, HEADER + i * RECORD)
        path = xa_dir / (slug.split(b"\0")[0].decode() + ".XA")
        body = path.read_bytes()
        if len(body) != sectors * SECTOR or file_no < 1 or channel > 31:
            raise ValueError("%s: size or file/channel is wrong" % path.name)
        if digest != int.from_bytes(hashlib.sha1(slug.split(b"\0")[0]).digest()[:4], "little"):
            raise ValueError("%s: name hash differs" % path.name)
        if loop_sector != 0xFFFFFFFF and loop_sector >= sectors:
            raise ValueError("%s: loop sector is out of bounds" % path.name)
        loops += loop_sector != 0xFFFFFFFF
    info = {"files": count, "sectors": sum(p.stat().st_size for p in files) // SECTOR,
            "bytes": sum(p.stat().st_size for p in files), "table": len(data), "loops": loops}
    if expected:
        for key in ("files", "sectors", "bytes", "loops"):
            if info[key] != expected.get(key):
                raise ValueError("music: %s differs from the manifest (%r != %r)"
                                 % (key, info[key], expected.get(key)))
    return info

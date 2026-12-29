"""PS1 XA music (P04-C): 8-channel interleaved CD-XA, zero-seek dual layers.

Source: `build/dreamcast/audio/disc_music/streams.txt` (musictab.py), the
canonical 89 BGM rows.  A `.wav` is one stream; a `.lyr` holds two layer
streams (Water Palace underwater, Dead Line anti-gravity) in 32 KiB blocks of
AICA ADPCM, which are split, decoded to PCM and encoded as channels 0 and 1 of
one interleaved file.

Physical sector r*8 + k carries row r of channel k (the Mania/RSDKv5 layout):
at 2x CD speed a channel gets 18.75 sectors/s, exactly 37,800 stereo frames/s.
Tracks are bin-packed per channel; the dual-layer pair is fixed at channel 0/1
from row 0 so `CdlSetfilter(file, 0|1)` switches at the same musical position.

MUSIC.TBL v2:

    0   'MUSIC-TBL\\0' (10 bytes) + u16 version (2) + u16 interleave (8)
    16  u32 file count, u32 total rows
    24  u32 rows per file (file_count entries)
    ..  records, 48 bytes each:
        u32 slug hash, char slug[24], u8 file, u8 channel, u16 flags,
        u32 start row, u32 audio rows, u32 loop start row, u32 loop end row
        (0xFFFFFFFF = no loop).  Rows are channel rows, track-relative loop
        rows are added to start row.

Files are `xa/MUSICnn.XA`; the disc builder places them as Mode2 Form2 sectors.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
AUDIO = REPO / "build" / "dreamcast" / "audio"
DISC = AUDIO / "disc_music"
STRM = AUDIO / "strm"
OUT = REPO / "build" / "ps1" / "audio"
RENDERER = AUDIO / "bin" / "sseqrender"
PSXAVENC = Path(os.environ.get("PSXAVENC") or REPO.parent.parent / "third_party" / "psxavenc" / "build" / "psxavenc")
SECTOR = 2336
PAD = 24
ROW = 2016                       # stereo frames per XA sector
INTERLEAVE = 8
XA_RATE = 37800
CODING = 0x01                    # stereo, 4-bit, 37.8 kHz
SILENT = 0x64
MAGIC = b"MUSIC-TBL\0\0"
VERSION = 2
HEADER = 24
RECORD = 48
HEADER_FMT = "<12sHHII"
RECORD_FMT = "<I24sBBHIIII"
FILE_FMT = "<I"
assert struct.calcsize(HEADER_FMT) == HEADER and struct.calcsize(RECORD_FMT) == RECORD


@dataclass
class Stream:
    slug: str
    aliases: list[str] = field(default_factory=list)
    file: str = ""
    layer: int = -1              # -1: plain wav, 0/1: .lyr layer
    rate: int = 32728
    loop_start: int = 0
    loop_end: int = 0
    rows: int = 0
    sectors: list[bytes] = field(default_factory=list)
    channel: int = 0
    start_row: int = 0
    file_no: int = 0
    alias_loops: list[tuple[int, int]] = field(default_factory=list)


def _hash(name: str) -> int:
    return int.from_bytes(hashlib.sha1(name.encode()).digest()[:4], "little")


def _parse_riff(data: bytes) -> tuple[dict, bytes]:
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("not a RIFF WAVE")
    i, fmt, pcm = 12, None, b""
    while i + 8 <= len(data):
        tag, size = data[i:i + 4], struct.unpack_from("<I", data, i + 4)[0]
        body = data[i + 8:i + 8 + size]
        if tag == b"fmt ":
            fmt = struct.unpack_from("<HHIIHH", body, 0)
        elif tag == b"data":
            pcm = body
            break
        i += 8 + size + (size & 1)
    if fmt is None:
        raise ValueError("WAVE has no fmt chunk")
    return {"tag": fmt[0], "channels": fmt[1], "rate": fmt[2], "align": fmt[4],
            "bits": fmt[5]}, pcm


def _wav(fmt: dict, pcm: bytes) -> bytes:
    tag, ch, rate, _byte_rate, align, bits = fmt
    body = struct.pack("<HHIIHH", tag, ch, rate, rate * align, align, bits) + pcm
    return (b"RIFF" + struct.pack("<I", 4 + 8 + 16 + 8 + len(pcm)) + b"WAVE"
            + b"fmt " + struct.pack("<I", 16) + struct.pack("<HHIIHH", *fmt)
            + b"data" + struct.pack("<I", len(pcm)) + pcm)


def _pcm16(path: Path) -> tuple[bytes, int]:
    fmt, pcm = _parse_riff(path.read_bytes())
    if fmt["tag"] != 1 or fmt["align"] != 4:
        raise ValueError("%s: decoded audio is not PCM16 stereo" % path.name)
    return pcm, fmt["rate"]


def _decode(src: Path, dst: Path) -> None:
    subprocess.run([str(RENDERER), "aicadec", str(src), str(dst)], check=True,
                   capture_output=True)


def _decode_lyr(path: Path, layer: int, dst: Path) -> tuple[int, int]:
    """Split one layer out of a 32 KiB-interleaved .lyr and decode it."""
    data = path.read_bytes()
    magic, version, nl, rate, le, ls, _le2, block, hdr, nblk = struct.unpack_from(
        "<4s9I", data, 0)
    if magic != b"SRLY" or version != 1 or nl != 2 or layer not in (0, 1):
        raise ValueError("%s: unsupported layer file" % path.name)
    if hdr != 2048 or block != 32768:
        raise ValueError("%s: unexpected layer geometry" % path.name)
    out = bytearray()
    for k in range(nblk):
        off = hdr + k * 2 * block + layer * block
        out += data[off:off + block]
    out = out[:le]
    aica = dst.with_suffix(".aica.wav")
    aica.write_bytes(_wav((0x20, 2, rate, 0, 1, 4), bytes(out)))
    _decode(aica, dst)
    aica.unlink()
    return le, ls


def _rows(frames: int) -> int:
    return (frames + ROW - 1) // ROW


def _encode(src_pcm: Path, dest: Path) -> bytes:
    subprocess.run([str(PSXAVENC), "-q", "-t", "xa", "-f", str(XA_RATE), "-c", "2",
                    "-b", "4", "-C", "0", str(src_pcm), str(dest)], check=True,
                   capture_output=True)
    raw = bytearray(dest.read_bytes())
    if len(raw) % SECTOR:
        raise ValueError("XA image is not sector aligned")
    for off in range(0, len(raw), SECTOR):
        raw[off + SECTOR - PAD:off + SECTOR] = b"\0" * PAD
        raw[off + 2] &= 0x7F          # clear EOF: the driver seeks instead
        raw[off + 6] &= 0x7F
    dest.unlink()
    return bytes(raw)


def _streams() -> tuple[list[Stream], dict[str, Stream]]:
    rows = [line.split() for line in (DISC / "streams.txt").read_text().splitlines()
            if line.strip() and not line.startswith("#")]
    by_file: dict[tuple[str, int], Stream] = {}
    out: list[Stream] = []
    for row in rows:
        if len(row) != 9:
            continue
        sdat, seq, rel, ls, le, layer, _player, _ram, name = row
        ls, le, layer = int(ls), int(le), int(layer)
        if rel == "-":
            continue
        src = DISC / rel
        if not src.exists():
            raise ValueError("missing stream %s" % rel)
        key = (rel, layer if src.suffix == ".lyr" else -1)
        stream = by_file.get(key)
        if stream is None:
            slug = sdat + "__" + name
            stream = Stream(slug=slug[:24], file=rel, layer=(layer if src.suffix == ".lyr" else -1),
                            loop_start=ls, loop_end=le)
            by_file[key] = stream
            out.append(stream)
        stream.aliases.append(sdat + "__" + name)
        stream.alias_loops.append((ls, le))
    strm = sorted(STRM.glob("*/*.wav"))
    for path in strm:
        name = "sys__" + path.stem
        stream = Stream(slug=name[:24], file=str(path), loop_start=0, loop_end=0)
        # the staff rolls' streams (no SDAT row): their own record, so the cutscene player finds them by slug
        stream.aliases.append(name)
        stream.alias_loops.append((0, 0))
        out.append(stream)
    return out, by_file


def _prepare_slot(stream: Stream, tmp: Path) -> None:
    src = Path(stream.file)
    if not src.is_absolute():
        src = DISC / src
    pcm = tmp / (stream.slug + ".pcm.wav")
    if stream.layer >= 0:
        frames, _ = _decode_lyr(src, stream.layer, pcm)
    else:
        _decode(src, pcm)
        frames = len(_pcm16(pcm)[0]) // 4
    body, rate = _pcm16(pcm)
    stream.rate = rate
    limit = min(stream.loop_end or frames, frames)
    body = body[:limit * 4]
    pcm.write_bytes(_wav((1, 2, rate, 0, 4, 16), body))
    xa = tmp / (stream.slug + ".xa")
    data = _encode(pcm, xa)
    stream.sectors = [bytearray(data[i:i + SECTOR]) for i in range(0, len(data), SECTOR)]
    stream.rows = len(stream.sectors)
    pcm.unlink(missing_ok=True)


def _silent(file_no: int, channel: int) -> bytes:
    sub = bytes([file_no, channel, SILENT, CODING]) * 2
    return (sub + b"\0" * (SECTOR - 8))


def _patch(sector: bytearray, file_no: int, channel: int) -> bytes:
    sector[0], sector[1] = file_no, channel
    sector[4], sector[5] = file_no, channel
    return bytes(sector)


def _loop_rows(stream: Stream) -> tuple[int, int]:
    if not stream.loop_end:
        return 0xFFFFFFFF, 0xFFFFFFFF
    ls = round(stream.loop_start * XA_RATE / stream.rate)
    le = round(stream.loop_end * XA_RATE / stream.rate)
    start = min(_rows(ls), stream.rows - 1)
    return start, stream.rows


def build(force: bool = False) -> dict:
    if not (DISC / "streams.txt").exists():
        raise SystemExit("music: %s is missing" % (DISC / "streams.txt"))
    streams, _ = _streams()
    pairs = [s for s in streams if s.layer >= 0]
    singles = [s for s in streams if s.layer < 0]
    tmp = OUT / "tmp"
    tmp.mkdir(parents=True, exist_ok=True)
    to_prepare = [s for s in streams if force or not s.sectors]
    if to_prepare:
        with ThreadPoolExecutor(max_workers=6) as pool:
            list(pool.map(lambda s: _prepare_slot(s, tmp), to_prepare))

    groups: list[list[Stream | None]] = []
    # Dual-layer files: channels 0/1 from row 0, six free channels for singles.
    by_pair: dict[str, list[Stream]] = {}
    for s in pairs:
        by_pair.setdefault(s.file, []).append(s)
    for pair in by_pair.values():
        pair.sort(key=lambda s: s.layer)
        channels: list[Stream | None] = [None] * INTERLEAVE
        channels[0], channels[1] = pair[0], pair[1]
        groups.append(channels)
    remaining = sorted(singles, key=lambda s: (-s.rows, s.slug))
    # Bin-pack singles: existing pair groups' channels 2..7 first, then new groups.
    totals: list[list[int]] = []
    for group in groups:
        totals.append([0] * INTERLEAVE)
    for stream in remaining:
        best = None
        for gi, group in enumerate(groups):
            allowed = (range(2, INTERLEAVE)
                       if group[0] is not None and group[0].layer >= 0 else range(INTERLEAVE))
            for ch in allowed:
                if group[ch] is None and (best is None or totals[gi][ch] < best[0]):
                    best = (totals[gi][ch], gi, ch)
        if best is None:
            groups.append([None] * INTERLEAVE)
            totals.append([0] * INTERLEAVE)
            best = (0, len(groups) - 1, 0)
        _, gi, ch = best
        groups[gi][ch] = stream
        totals[gi][ch] += stream.rows

    for gi, group in enumerate(groups):
        # pair channels must be equal length; pad the shorter one's total
        if group[0] is not None and group[0].layer >= 0:
            pair_rows = max(totals[gi][0], totals[gi][1])
            totals[gi][0] = totals[gi][1] = pair_rows
        file_rows = max(totals[gi])
        file_no = gi + 1
        out = bytearray()
        # sequential track layout per channel in list order
        cursor = [0] * INTERLEAVE
        channel_streams: list[list[Stream]] = [[] for _ in range(INTERLEAVE)]
        for ch, stream in enumerate(group):
            if stream is not None:
                channel_streams[ch].append(stream)
        for ch, items in enumerate(channel_streams):
            cursor[ch] = 0
            for stream in items:
                stream.channel = ch
                stream.file_no = file_no
                stream.start_row = cursor[ch]
                cursor[ch] += stream.rows
        rows = max(cursor) if any(cursor) else 0
        if group[0] is not None and group[0].layer >= 0:
            rows = max(rows, cursor[0], cursor[1])
        for row in range(rows):
            for ch in range(INTERLEAVE):
                sector = None
                for stream in channel_streams[ch]:
                    if stream.start_row <= row < stream.start_row + stream.rows:
                        sector = stream.sectors[row - stream.start_row]
                        break
                if sector is None:
                    out += _silent(file_no, ch)
                else:
                    out += _patch(bytearray(sector), file_no, ch)
        (OUT / ("MUSIC%02d.XA" % file_no)).write_bytes(bytes(out))
        groups[gi] = channel_streams  # type: ignore[assignment]

    # aliases: one record per streams.txt row, same file/channel/start
    alias_records = []
    for stream in streams:
        for alias, (als, ale) in zip(stream.aliases, stream.alias_loops):
            ls, le = _loop_rows(stream)
            if als and ale:
                ls = min(_rows(round(als * XA_RATE / stream.rate)), stream.rows - 1)
                le = stream.rows
            alias_records.append((_hash(alias), alias.encode()[:24].ljust(24, b"\0"),
                                  stream.file_no, stream.channel, 0,
                                  stream.start_row, stream.rows, ls, le))
    files = [max((s.start_row + s.rows for items in group for s in items), default=0)
             for group in groups]
    table = struct.pack(HEADER_FMT, MAGIC, VERSION, INTERLEAVE, len(groups), sum(files))
    table += b"".join(struct.pack(FILE_FMT, n) for n in files)
    table += b"".join(struct.pack(RECORD_FMT, *r) for r in alias_records)
    (OUT / "MUSIC.TBL").write_bytes(table)
    for leftover in tmp.iterdir():
        leftover.unlink()
    tmp.rmdir()
    total = sum(p.stat().st_size for p in OUT.glob("MUSIC*.XA"))
    return {"files": len(groups), "records": len(alias_records), "rows": sum(files),
            "sectors": total // SECTOR, "bytes": total, "table": len(table),
            "loops": sum(1 for r in alias_records if r[7] != 0xFFFFFFFF)}


def check(expected: dict | None = None) -> dict:
    table_path = OUT / "MUSIC.TBL"
    if not table_path.exists():
        raise SystemExit("music: MUSIC.TBL is missing; run `cli.py all`")
    data = table_path.read_bytes()
    magic, version, interleave, files, total_rows = struct.unpack_from(HEADER_FMT, data, 0)
    if magic.rstrip(b"\0") != b"MUSIC-TBL" or version != VERSION or interleave != INTERLEAVE:
        raise ValueError("MUSIC.TBL header is wrong")
    rows_at = HEADER
    rows = list(struct.unpack_from("<%dI" % files, data, rows_at))
    pos = rows_at + 4 * files
    count = (len(data) - pos) // RECORD
    if pos + count * RECORD != len(data):
        raise ValueError("MUSIC.TBL records are not 48 bytes")
    images = [OUT / ("MUSIC%02d.XA" % (i + 1)) for i in range(files)]
    if any(not p.exists() for p in images):
        raise ValueError("a MUSICnn.XA image is missing")
    sizes = [p.stat().st_size for p in images]
    if any(size != rows[i] * INTERLEAVE * SECTOR for i, size in enumerate(sizes)):
        raise ValueError("a MUSICnn.XA row count differs from the table")
    loops = 0
    for i in range(count):
        digest, slug, file_no, channel, flags, start, audio, ls, le = struct.unpack_from(
            RECORD_FMT, data, pos + i * RECORD)
        name = slug.split(b"\0")[0].decode()
        if digest != _hash(name) or not 1 <= file_no <= files or channel >= INTERLEAVE:
            raise ValueError("record %d is malformed" % i)
        if start + audio > rows[file_no - 1]:
            raise ValueError("record %d runs past its file" % i)
        if (ls != 0xFFFFFFFF and le != 0xFFFFFFFF) and (ls >= audio or le > audio):
            raise ValueError("record %d loop is out of bounds" % i)
        loops += ls != 0xFFFFFFFF
        sec = images[file_no - 1].read_bytes()[((start) * INTERLEAVE + channel) * SECTOR:
                                               ((start) * INTERLEAVE + channel + 1) * SECTOR]
        if sec[0] != file_no or sec[1] != channel:
            raise ValueError("record %d sector filter is wrong" % i)
    info = {"files": files, "records": count, "rows": sum(rows),
            "sectors": sum(sizes) // SECTOR, "bytes": sum(sizes), "table": len(data),
            "loops": loops}
    if expected:
        for key in ("files", "records", "rows", "sectors", "bytes", "loops"):
            if info[key] != expected.get(key):
                raise ValueError("music: %s differs from the manifest (%r != %r)"
                                 % (key, info[key], expected.get(key)))
    return info

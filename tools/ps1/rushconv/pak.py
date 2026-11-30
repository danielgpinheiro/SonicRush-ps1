"""RPAK v1: contiguous, sector-aligned scene packs with per-section CRC-32.

Layout (little-endian):

    0   'RPAK'
    4   u16 version (1)
    6   u16 section count
    8   u32 total size
    12  u32 pack CRC-32 (the whole file with this field zeroed)
    16  4 x u32 reserved (0)
    32  directory: count x { tag[4], u32 offset, u32 size, u32 crc32 }

Every section starts on a 2,048-byte sector boundary, so the loader can read
one section with a single CdlReadN call.  The builder is deterministic: the
same sections give the same bytes.
"""

from __future__ import annotations

import struct
import zlib

MAGIC = b"RPAK"
VERSION = 1
SECTOR = 2048
HEADER = 32
DIR_ENTRY = 16


def _align(value: int, align: int = SECTOR) -> int:
    return (value + align - 1) // align * align


def _tag_bytes(tag: str) -> bytes:
    raw = tag.encode("ascii")
    if len(raw) != 4:
        raise ValueError("section tag must be 4 ASCII bytes: %r" % (tag,))
    return raw


def build(sections: list[tuple[str, bytes]], flags: int = 0) -> bytes:
    """Pack (tag, payload) sections; the order given is the order written."""
    if len(sections) > 120:
        raise ValueError("RPAK holds at most 120 sections")
    tags = [t for t, _ in sections]
    if len(set(tags)) != len(tags):
        raise ValueError("duplicate section tag")
    header_size = HEADER + DIR_ENTRY * len(sections)
    offsets = []
    cursor = _align(header_size)
    for _, payload in sections:
        offsets.append(cursor)
        cursor = _align(cursor + len(payload))
    total = cursor
    buf = bytearray(total)
    directory = bytearray()
    for (tag, payload), offset in zip(sections, offsets):
        raw = _tag_bytes(tag)
        directory += struct.pack("<4sIII", raw, offset, len(payload), zlib.crc32(payload) & 0xFFFFFFFF)
        buf[offset:offset + len(payload)] = payload
    struct.pack_into("<4sHHIIIIII", buf, 0, MAGIC, VERSION, len(sections), total, 0, flags, 0, 0, 0)
    buf[HEADER:HEADER + len(directory)] = directory
    pack_crc = zlib.crc32(bytes(buf)) & 0xFFFFFFFF
    struct.pack_into("<I", buf, 12, pack_crc)
    return bytes(buf)


def parse(data: bytes) -> dict:
    """Validate an RPAK image; returns its directory and section payloads."""
    if len(data) < HEADER or data[:4] != MAGIC:
        raise ValueError("not an RPAK file")
    magic, version, count, total, pack_crc, flags, r0, r1, r2 = struct.unpack_from("<4sHHIIIIII", data, 0)
    if version != VERSION:
        raise ValueError("RPAK version %d unsupported" % version)
    if total != len(data):
        raise ValueError("RPAK size field %d != file size %d" % (total, len(data)))
    if count > 120:
        raise ValueError("RPAK section count out of range")
    zeroed = bytearray(data)
    struct.pack_into("<I", zeroed, 12, 0)
    if (zlib.crc32(bytes(zeroed)) & 0xFFFFFFFF) != pack_crc:
        raise ValueError("RPAK pack CRC mismatch")
    entries = []
    for i in range(count):
        tag, offset, size, crc = struct.unpack_from("<4sIII", data, HEADER + i * DIR_ENTRY)
        if offset % SECTOR:
            raise ValueError("section %.4s is not sector aligned" % tag)
        if offset < _align(HEADER + DIR_ENTRY * count) or offset + size > len(data):
            raise ValueError("section %.4s is out of bounds" % tag)
        payload = bytes(data[offset:offset + size])
        if (zlib.crc32(payload) & 0xFFFFFFFF) != crc:
            raise ValueError("section %.4s CRC mismatch" % tag)
        entries.append({"tag": tag.decode("latin-1"), "offset": offset, "size": size,
                        "crc32": crc, "data": payload})
    tags = [e["tag"] for e in entries]
    if len(set(tags)) != len(tags):
        raise ValueError("duplicate section tag in RPAK")
    return {"version": version, "flags": flags, "sections": entries,
            "by_tag": {e["tag"]: e for e in entries}}


def read(path) -> dict:
    with open(path, "rb") as fh:
        return parse(fh.read())

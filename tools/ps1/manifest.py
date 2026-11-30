#!/usr/bin/env python3
"""P00: the supported EUR `ASCP` ROM's NitroFS manifest — hashes only, never ROM bytes.

The ROM's identity is pinned (title, game code, size, full SHA-1). It is parsed with the
decompilation's own reader, `tools/ndslib/rom.py` (`Rom.load`), and every *named* NitroFS file is
written in file-ID order as:

    fid|path|size|sha256

File IDs 0 and 1 carry no FNT name (the ARM9 overlay backing data, `<unnamed:N>` in the parser); the
ROM's whole-file SHA-1 covers them, so they are not entries here. The expected totals are asserted,
so a parser regression cannot silently produce a shorter manifest.

The output defaults to `tools/ps1/rom_manifest.txt` beside this script and is written atomically.

Usage: tools/ps1/manifest.py ROM [--output PATH]
"""

from __future__ import annotations

import argparse
import hashlib
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]  # tools/ps1/manifest.py -> repository root
sys.path.insert(0, str(ROOT / "tools"))

from ndslib.rom import Rom  # noqa: E402  (the path must be set first)

TITLE = "SONIC RUSH"
GAME_CODE = "ASCP"
SIZE = 67_108_864
SHA1 = "52e5024efcf7617a820fa23789b37e5168c3c4fc"
NAMED_FILES = 2_245
NAMED_BYTES = 61_197_519
UNNAMED = "<unnamed:"  # FileEntry.path the parser gives a FAT entry with no FNT name
DEFAULT_OUTPUT = Path(__file__).resolve().parent / "rom_manifest.txt"


class RomError(Exception):
    """The ROM is missing, unreadable or not the supported dump."""


def read_rom(path: str | Path) -> tuple[bytes, dict]:
    """The whole ROM and its identity, without parsing the file system."""
    p = Path(path)
    try:
        data = p.read_bytes()
    except OSError as exc:
        raise RomError(f"{p}: {exc.strerror or exc}") from exc
    header = data[:16]
    return data, {
        "size": len(data),
        "sha1": hashlib.sha1(data).hexdigest(),
        "title": header[0:12].rstrip(b"\0").decode("ascii", "replace"),
        "game_code": header[12:16].decode("ascii", "replace"),
    }


def pin_problems(identity: dict) -> list[str]:
    """Every way `identity` differs from the pinned dump (empty: it is the supported ROM)."""
    problems = []
    if identity["title"] != TITLE:
        problems.append(f"title {identity['title']!r} != {TITLE!r}")
    if identity["game_code"] != GAME_CODE:
        problems.append(f"game code {identity['game_code']!r} != {GAME_CODE!r}")
    if identity["size"] != SIZE:
        problems.append(f"size {identity['size']:,} != {SIZE:,} bytes")
    if identity["sha1"] != SHA1:
        problems.append(f"SHA-1 {identity['sha1']} != {SHA1}")
    return problems


def verify_rom(path: str | Path) -> tuple[bytes, dict]:
    """`read_rom` after the pin check: raise `RomError` unless this is the supported dump."""
    data, identity = read_rom(path)
    problems = pin_problems(identity)
    if problems:
        raise RomError(f"{path}: not the supported ROM: " + "; ".join(problems))
    return data, identity


def load_verified_rom(path: str | Path) -> Rom:
    """`Rom.load` after the pin check, for callers that need the file system."""
    verify_rom(path)
    return Rom.load(path)


def named_files(rom: Rom) -> list:
    """The FNT-named entries, in file-ID order."""
    return sorted((f for f in rom.files if not f.path.startswith(UNNAMED)), key=lambda f: f.id)


def entries(rom: Rom) -> list[tuple[int, str, int, str]]:
    """`(fid, path, size, sha256)` for every named file, in file-ID order."""
    data = rom.data
    out = []
    for f in named_files(rom):
        out.append((f.id, f.path, f.size, hashlib.sha256(data[f.start:f.end]).hexdigest()))
    return out


def render(entries_: list[tuple[int, str, int, str]]) -> str:
    return "".join(f"{fid}|{path}|{size}|{digest}\n" for fid, path, size, digest in entries_)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Write the pinned ROM's NitroFS hash manifest.")
    ap.add_argument("rom", help="the user's EUR ASCP ROM")
    ap.add_argument("--output", default=str(DEFAULT_OUTPUT), help="manifest path (default: beside this script)")
    args = ap.parse_args(argv)

    try:
        rom = load_verified_rom(args.rom)
    except RomError as exc:
        print(f"manifest: {exc}", file=sys.stderr)
        return 2

    rows = entries(rom)
    total = sum(size for _, _, size, _ in rows)
    if len(rows) != NAMED_FILES or total != NAMED_BYTES:
        print(
            f"manifest: {args.rom}: parsed {len(rows):,} named files / {total:,} bytes,"
            f" expected {NAMED_FILES:,} / {NAMED_BYTES:,} — refusing to write a partial manifest",
            file=sys.stderr,
        )
        return 2

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".tmp")
    tmp.write_text(render(rows), encoding="utf-8")
    os.replace(tmp, out)
    print(
        f"manifest: {len(rows):,} files, {total:,} bytes, ROM SHA-1 {SHA1}\n"
        f"manifest: wrote {out}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())

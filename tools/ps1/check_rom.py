#!/usr/bin/env python3
"""P00: compare a ROM to the tracked NitroFS hash manifest (`tools/ps1/rom_manifest.txt`).

The ROM must first be the supported dump (title, game code, size, full SHA-1 — see `manifest.py`);
then every named file of the manifest is compared by path, size and SHA-256.

Prints `2,245 / 2,245 files verified (0 missing, 0 mismatched)` and exits 0 only on a full match.
Exits 2 for a missing or wrong-identity ROM, a missing or malformed manifest, a ROM file with no
manifest entry (missing), or an entry that differs or no longer exists in the ROM (mismatched).

Usage: tools/ps1/check_rom.sh ROM [--manifest PATH]
"""

from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

import manifest

HEX = set("0123456789abcdef")
DETAIL_LIMIT = 20


class ManifestError(Exception):
    """The tracked manifest is absent or malformed."""


def parse_manifest(path: str | Path) -> dict[int, tuple[str, int, str]]:
    p = Path(path)
    try:
        lines = p.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise ManifestError(f"{p}: {exc.strerror or exc}") from exc
    out: dict[int, tuple[str, int, str]] = {}
    for n, line in enumerate(lines, 1):
        fields = line.split("|")
        if len(fields) != 4:
            raise ManifestError(f"{p}:{n}: expected fid|path|size|sha256, got {len(fields)} fields")
        fid, name, size, digest = fields
        if not fid.isdigit() or not size.isdigit():
            raise ManifestError(f"{p}:{n}: fid and size must be decimal numbers")
        if len(digest) != 64 or not set(digest) <= HEX:
            raise ManifestError(f"{p}:{n}: sha256 must be 64 lowercase hex digits")
        if int(fid) in out:
            raise ManifestError(f"{p}:{n}: duplicate file ID {fid}")
        out[int(fid)] = (name, int(size), digest)
    if not out:
        raise ManifestError(f"{p}: no entries")
    return out


def compare(rom, expected: dict[int, tuple[str, int, str]]) -> tuple[int, list[str], list[str], list[str]]:
    """`(verified, missing, mismatched, extra)` for the ROM's named files against the manifest."""
    verified = 0
    missing: list[str] = []
    mismatched: list[str] = []
    names = {}
    for f in manifest.named_files(rom):
        names[f.id] = f.path
        want = expected.get(f.id)
        if want is None:
            missing.append(f"{f.id}: {f.path} ({f.size:,} B) has no manifest entry")
            continue
        name, size, digest = want
        got = hashlib.sha256(rom.data[f.start:f.end]).hexdigest()
        if name != f.path:
            mismatched.append(f"{f.id}: manifest path {name!r} != ROM path {f.path!r}")
        elif size != f.size:
            mismatched.append(f"{f.id}: {f.path}: manifest size {size:,} != ROM size {f.size:,}")
        elif digest != got:
            mismatched.append(f"{f.id}: {f.path}: SHA-256 {got} != manifest {digest}")
        else:
            verified += 1
    extra = [f"{fid}: {name!r} is in the manifest but not in the ROM" for fid, (name, _, _) in
             sorted(expected.items()) if fid not in names]
    return verified, missing, mismatched, extra


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Verify a ROM against the tracked NitroFS hash manifest.")
    ap.add_argument("rom", help="the user's EUR ASCP ROM")
    ap.add_argument("--manifest", default=str(manifest.DEFAULT_OUTPUT), help="manifest path")
    args = ap.parse_args(argv)

    try:
        expected = parse_manifest(args.manifest)
    except ManifestError as exc:
        print(f"check_rom: {exc}", file=sys.stderr)
        return 2
    try:
        rom = manifest.load_verified_rom(args.rom)
    except manifest.RomError as exc:
        print(f"check_rom: {exc}", file=sys.stderr)
        return 2
    except (IndexError, ValueError) as exc:  # the parser rejecting a damaged ROM
        print(f"check_rom: {args.rom}: not a readable NitroFS image: {exc}", file=sys.stderr)
        return 2

    total = len(expected)
    verified, missing, mismatched, extra = compare(rom, expected)

    if verified == total and not missing and not mismatched and not extra:
        print(f"{total:,} / {total:,} files verified (0 missing, 0 mismatched)")
        return 0

    print(
        f"check_rom: {verified:,} / {total:,} files verified"
        f" ({len(missing)} missing, {len(mismatched)} mismatched, {len(extra)} extra)",
        file=sys.stderr,
    )
    for label, rows in (("missing", missing), ("mismatched", mismatched), ("extra", extra)):
        for row in rows[:DETAIL_LIMIT]:
            print(f"  {label}: {row}", file=sys.stderr)
        if len(rows) > DETAIL_LIMIT:
            print(f"  {label}: … {len(rows) - DETAIL_LIMIT} more", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())

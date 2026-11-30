#!/usr/bin/env python3
"""P00: refuse a commit that would put the user's ROM, or data made from it, into Git.

Two checks over the files a commit stages (added, copied, modified, renamed — not the whole tree):

* a path ending case-insensitively in `.nds`, `.narc`, `.sdat`, `.nsbmd` or `.bac` is rejected
  outright (the ROM itself and the DS asset containers the converters read);
* blob content carrying a contiguous run of the supported ROM is rejected, runs of one or two
  repeated byte values excluded — the same rule and 16-byte threshold as
  `ports/TMC-ps1/tools/ps1/rom_holes.py` for a **binary** blob (where converted game data lives),
  and 64 bytes for a **text** blob (no NUL byte, at most 2 % non-printable): hex dumps, symbol tables
  and source text legitimately repeat short sequences that also occur in the ROM's header, FAT and
  string areas, so only bulk text is evidence of ROM data in them.

The ROM is indexed by its N-byte words at N-byte steps (N = the threshold). Any run of N bytes
contains exactly one such window, so probing the staged data at every offset once finds it; a hit is
then extended both ways. The first ROM offset stored for a word wins (a second occurrence would need
an N-byte collision).

It fails closed — exit 2, nothing accepted — when the ROM is missing or is not the supported dump,
because the content check could not run at all.

Usage: tools/ps1/check_no_rom_data.py --staged --rom ROM
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
from pathlib import Path

import manifest

THRESHOLD = 16
TEXT_THRESHOLD = 64
FORBIDDEN = (".nds", ".narc", ".sdat", ".nsbmd", ".bac")
REPORT_LIMIT = 20
PRINTABLE = bytes(range(0x20, 0x7F)) + b"\t\n\r\x0c"
TEXT_NON_PRINTABLE = 1 / 50  # a text blob carries at most 2 % non-printable bytes


class GitError(Exception):
    """Git could not be asked about the staged tree."""


def git(repo: Path, *args: str, stdin: bytes | None = None) -> bytes:
    try:
        proc = subprocess.run(["git", *args], cwd=repo, input=stdin, capture_output=True, check=False)
    except OSError as exc:
        raise GitError(f"cannot run git: {exc}") from exc
    if proc.returncode != 0:
        message = proc.stderr.decode("utf-8", "replace").strip()
        raise GitError(f"git {' '.join(args)}: {message or 'failed'}")
    return proc.stdout


def repository_root() -> Path:
    out = git(Path.cwd(), "rev-parse", "--show-toplevel")
    return Path(os.fsdecode(out.strip()))


def staged_entries(repo: Path) -> list[tuple[str, str]]:
    """`(blob_sha, path)` for every file this commit stages, submodules skipped."""
    changed = git(repo, "diff", "--cached", "--name-only", "-z", "--diff-filter=ACMR")
    wanted = {os.fsdecode(p) for p in changed.split(b"\0") if p}
    if not wanted:
        return []
    out = git(repo, "ls-files", "--stage", "-z")
    entries = []
    for record in out.split(b"\0"):
        if not record:
            continue
        meta, _, path = record.partition(b"\t")
        fields = meta.split(b" ")
        if len(fields) != 3:
            raise GitError(f"unreadable index record {record!r}")
        mode, sha, stage = fields
        if stage != b"0" or mode == b"160000":
            continue
        name = os.fsdecode(path)
        if name in wanted:
            entries.append((sha.decode("ascii"), name))
    return entries


def read_blobs(repo: Path, shas: list[str]) -> dict[str, bytes]:
    """The staged content of each unique blob, in one `git cat-file --batch` call."""
    wanted = sorted(set(shas))
    if not wanted:
        return {}
    out = git(repo, "cat-file", "--batch", stdin="".join(s + "\n" for s in wanted).encode("ascii"))
    blobs: dict[str, bytes] = {}
    pos = 0
    for sha in wanted:
        end = out.index(b"\n", pos)
        header = out[pos:end].split()
        if len(header) != 3:
            raise GitError(f"cat-file: {out[pos:end]!r} is not a blob header")
        name, kind, size = header[0].decode("ascii"), header[1], int(header[2])
        if kind != b"blob":
            raise GitError(f"cat-file: {name} is a {kind.decode('ascii')}, not a blob")
        start = end + 1
        blobs[sha] = out[start:start + size]
        pos = start + size + 1  # the batch protocol's trailing newline
    return blobs


def forbidden(path: str) -> bool:
    return path.lower().endswith(FORBIDDEN)


def is_text(blob: bytes) -> bool:
    """No NUL byte and at most 2 % non-printable: source, config, docs, hex dumps."""
    if b"\0" in blob:
        return False
    return len(blob.translate(None, PRINTABLE)) <= len(blob) * TEXT_NON_PRINTABLE


def index_rom(rom: bytes, threshold: int = THRESHOLD) -> dict[bytes, int]:
    """`threshold`-byte ROM words at `threshold`-byte steps; 1- and 2-byte-value words left out."""
    index: dict[bytes, int] = {}
    for offset in range(0, len(rom) - threshold + 1, threshold):
        word = rom[offset:offset + threshold]
        if len(set(word)) <= 2:
            continue
        index.setdefault(word, offset)
    return index


def rom_runs(rom: bytes, data: bytes, index: dict[bytes, int],
             threshold: int = THRESHOLD) -> list[tuple[int, int, int]]:
    """`(data_offset, rom_offset, length)` of every ROM run of >= `threshold` bytes inside `data`."""
    runs = []
    limit = len(data) - threshold + 1
    offset = 0
    while offset < limit:
        rom_offset = index.get(data[offset:offset + threshold])
        if rom_offset is None:
            offset += 1
            continue
        start, back = offset, rom_offset
        while start > 0 and back > 0 and data[start - 1] == rom[back - 1]:
            start -= 1
            back -= 1
        end, forward = offset + threshold, rom_offset + threshold
        while end < len(data) and forward < len(rom) and data[end] == rom[forward]:
            end += 1
            forward += 1
        if end - start >= threshold and len(set(data[start:end])) > 2:
            runs.append((start, back, end - start))
        offset = end
    return runs


def scan(repo: Path, rom: bytes) -> tuple[int, list[str]]:
    """`(staged files scanned, violations)`."""
    entries = staged_entries(repo)
    blobs = read_blobs(repo, [sha for sha, _ in entries])
    violations: list[str] = []
    indexes: dict[int, dict[bytes, int]] = {}
    cached: dict[str, list[tuple[int, int, int]]] = {}
    for sha, path in entries:
        if forbidden(path):
            violations.append(f"{path}: forbidden extension (ROM or DS asset container)")
            continue
        blob = blobs[sha]
        threshold = TEXT_THRESHOLD if is_text(blob) else THRESHOLD
        runs = cached.get(sha)
        if runs is None:
            index = indexes.get(threshold)
            if index is None:
                index = indexes[threshold] = index_rom(rom, threshold)
            runs = rom_runs(rom, blob, index, threshold)
            cached[sha] = runs
        for start, rom_offset, length in runs:
            violations.append(
                f"{path}: {length}-byte run of ROM {rom_offset:#010x} at {start:#010x}"
            )
    return len(entries), violations


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Reject staged ROM data (P00 pre-commit guard).")
    ap.add_argument("--staged", action="store_true", required=True,
                    help="scan the staged blobs of the current repository")
    ap.add_argument("--rom", required=True, help="the supported EUR ASCP ROM")
    args = ap.parse_args(argv)

    try:
        rom, identity = manifest.verify_rom(args.rom)
    except manifest.RomError as exc:
        print(f"check_no_rom_data: FAIL (closed): {exc}", file=sys.stderr)
        return 2

    try:
        repo = repository_root()
        count, violations = scan(repo, rom)
    except GitError as exc:
        print(f"check_no_rom_data: FAIL (closed): {exc}", file=sys.stderr)
        return 2

    if violations:
        print(f"check_no_rom_data: REJECTED — {len(violations)} problem(s) in {count} staged file(s):",
              file=sys.stderr)
        for row in violations[:REPORT_LIMIT]:
            print(f"  {row}", file=sys.stderr)
        if len(violations) > REPORT_LIMIT:
            print(f"  … {len(violations) - REPORT_LIMIT} more", file=sys.stderr)
        print(f"check_no_rom_data: {identity['sha1']} must never enter Git; "
              "convert it offline into the gitignored build tree instead.", file=sys.stderr)
        return 1

    print(f"check_no_rom_data: {count} staged file(s), no ROM data (ROM SHA-1 {identity['sha1']})")
    return 0


if __name__ == "__main__":
    sys.exit(main())

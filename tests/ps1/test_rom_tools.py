#!/usr/bin/env python3
"""P00: the ROM manifest reader and the no-ROM-data commit guard, on synthetic bytes only.

No real ROM bytes appear here: a 0x40-byte synthetic image supplies the header identity and one
16-byte run, and each case drives either the guard's entry point in process or the tracked
`.githooks/pre-commit` inside a throwaway `ports/SonicRush-ps1` + `ports/SonicRush_ROM` layout.

Run from the repository root: `python3 -m unittest discover -s tests/ps1 -v`.
"""

from __future__ import annotations

import contextlib
import hashlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
TOOLS = REPO / "tools" / "ps1"
sys.path.insert(0, str(TOOLS))

import check_no_rom_data as guard  # noqa: E402
import manifest  # noqa: E402

TITLE = b"SONIC RUSH\0\0"
GAME_CODE = b"ASCP"
RUN = bytes(range(0xA0, 0xB0))  # 16 distinct, non-ASCII bytes: the binary-blob case
TEXT_RUN = bytes(range(0x20, 0x60))  # 64 printable ASCII bytes: the text-blob case
PAD = b"\0" * 8
ROM = bytearray(b"\xff" * 0x80)
ROM[0x00:0x0C] = TITLE
ROM[0x0C:0x10] = GAME_CODE
ROM[0x10:0x20] = RUN
ROM[0x40:0x80] = TEXT_RUN
ROM = bytes(ROM)
ROM_SHA1 = hashlib.sha1(ROM).hexdigest()

GIT = ["git", "-c", "user.name=test", "-c", "user.email=test@example.com", "-c", "commit.gpgsign=false"]


@contextlib.contextmanager
def pinned(size: int = len(ROM), sha1: str = ROM_SHA1):
    with mock.patch.object(manifest, "SIZE", size), mock.patch.object(manifest, "SHA1", sha1):
        yield


@contextlib.contextmanager
def guard_run(rom: Path):
    """Run the guard's entry point with cwd at the repository it should inspect."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = guard.main(["--staged", "--rom", str(rom)])
    yield code, out.getvalue(), err.getvalue()


class SyntheticRomTest(unittest.TestCase):
    """The manifest parser and the index/run matcher, without Git."""

    def test_index_and_16_byte_run(self):
        index = guard.index_rom(ROM)
        runs = guard.rom_runs(ROM, PAD + RUN + PAD, index)
        self.assertEqual(runs, [(len(PAD), 0x10, 16)])

    def test_15_byte_run_not_found(self):
        index = guard.index_rom(ROM)
        self.assertEqual(guard.rom_runs(ROM, PAD + RUN[:15] + PAD, index), [])

    def test_64_byte_text_run(self):
        index = guard.index_rom(ROM, guard.TEXT_THRESHOLD)
        runs = guard.rom_runs(ROM, b"\n" + TEXT_RUN + b"\n", index, guard.TEXT_THRESHOLD)
        self.assertEqual(runs, [(1, 0x40, 64)])
        self.assertEqual(guard.rom_runs(ROM, TEXT_RUN[:63], index, guard.TEXT_THRESHOLD), [])

    def test_repetitive_word_left_out_of_index(self):
        index = guard.index_rom(ROM)
        self.assertNotIn(b"\xff" * 16, index)
        self.assertIn(RUN, index)

    def test_text_detection(self):
        self.assertTrue(guard.is_text(b"hex 0123456789abcdef\n" * 4))
        self.assertFalse(guard.is_text(PAD + RUN))
        self.assertFalse(guard.is_text(b"\x80" * 64))

    def test_pin_problems(self):
        _, identity = manifest.read_rom(self.rom_path())
        with pinned():
            self.assertEqual(manifest.pin_problems(identity), [])
            self.assertTrue(manifest.pin_problems({**identity, "sha1": "0" * 40}))
            self.assertTrue(manifest.pin_problems({**identity, "size": 1}))
            self.assertTrue(manifest.pin_problems({**identity, "title": "OTHER"}))
            self.assertTrue(manifest.pin_problems({**identity, "game_code": "XXXX"}))

    # -- helpers ---------------------------------------------------------
    def rom_path(self) -> Path:
        path = self._rom
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(ROM)
        return path

    def setUp(self):
        self._tmp = tempfile.mkdtemp(prefix="sr-p00-rom-")
        self.addCleanup(shutil.rmtree, self._tmp, True)
        self._rom = Path(self._tmp) / "SonicRush_ROM"


class GuardTest(unittest.TestCase):
    """The guard's entry point against a staged throwaway repository."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="sr-p00-guard-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.rom = self.tmp / "ports" / "SonicRush_ROM"
        self.rom.parent.mkdir(parents=True)
        self.rom.write_bytes(ROM)
        self.repo = self.tmp / "ports" / "SonicRush-ps1"
        (self.repo / "tools" / "ps1").mkdir(parents=True)
        self.git("init", "-q")

    # -- helpers ---------------------------------------------------------
    def git(self, *args: str, check: bool = True) -> subprocess.CompletedProcess:
        return subprocess.run(GIT + list(args), cwd=self.repo, capture_output=True, text=True, check=check)

    def stage(self, path: str, data: bytes) -> None:
        target = self.repo / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        self.git("add", "--", path)

    def run_guard(self, rom: Path | None = None) -> tuple[int, str, str]:
        with pinned(), contextlib.chdir(self.repo), guard_run(rom or self.rom) as result:
            return result

    # -- cases -----------------------------------------------------------
    def test_nothing_staged_passes(self):
        code, out, err = self.run_guard()
        self.assertEqual(code, 0, err)
        self.assertIn("0 staged file(s), no ROM data", out)

    def test_forbidden_extension_rejected(self):
        for path in ("assets/pack.narc", "assets/SOUND.BAC"):
            self.stage(path, b"anything")
            code, _, err = self.run_guard()
            self.assertEqual(code, 1, err)
            self.assertIn("forbidden extension", err)

    def test_16_byte_rom_run_rejected(self):
        self.stage("assets/blob.bin", PAD + RUN + PAD)
        code, _, err = self.run_guard()
        self.assertEqual(code, 1, err)
        self.assertIn("16-byte run of ROM 0x00000010", err)

    def test_15_byte_rom_run_allowed(self):
        self.stage("assets/short.bin", PAD + RUN[:15] + PAD)
        code, out, err = self.run_guard()
        self.assertEqual(code, 0, err)
        self.assertIn("1 staged file(s)", out)

    def test_64_byte_text_run_rejected(self):
        self.stage("notes/pasted.txt", b"prefix\n" + TEXT_RUN + b"\n")
        code, _, err = self.run_guard()
        self.assertEqual(code, 1, err)
        self.assertIn("64-byte run of ROM 0x00000040", err)

    def test_63_byte_text_run_allowed(self):
        self.stage("notes/short.txt", b"prefix\n" + TEXT_RUN[:63] + b"\n")
        code, _, err = self.run_guard()
        self.assertEqual(code, 0, err)

    def test_hash_only_text_allowed(self):
        rows = "".join(f"{fid}|/file/{fid}.bin|16|{hashlib.sha256(bytes([fid])).hexdigest()}\n"
                       for fid in range(4))
        self.stage("tools/ps1/manifest-notes.txt", rows.encode())
        code, _, err = self.run_guard()
        self.assertEqual(code, 0, err)

    def test_missing_rom_fails_closed(self):
        self.stage("assets/blob.bin", PAD + RUN + PAD)
        with pinned(), contextlib.chdir(self.repo), guard_run(self.tmp / "nope.nds") as (code, _, err):
            pass
        self.assertEqual(code, 2)
        self.assertIn("FAIL (closed)", err)

    def test_wrong_rom_fails_closed(self):
        wrong = bytearray(ROM)
        wrong[-1] ^= 0xFF
        self.rom.write_bytes(bytes(wrong))
        self.stage("assets/blob.bin", PAD + RUN + PAD)
        code, _, err = self.run_guard()
        self.assertEqual(code, 2)
        self.assertIn("SHA-1", err)


class HookTest(unittest.TestCase):
    """The tracked `.githooks/pre-commit` really blocks and then allows a commit."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="sr-p00-hook-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.rom = self.tmp / "ports" / "SonicRush_ROM"
        self.rom.parent.mkdir(parents=True)
        self.rom.write_bytes(ROM)
        self.repo = self.tmp / "ports" / "SonicRush-ps1"
        (self.repo / "tools" / "ps1").mkdir(parents=True)
        self.install_guard()
        self.git("init", "-q")
        self.git("config", "core.hooksPath", ".githooks")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "init")  # the hook must pass on the guard files themselves
        self.initial = self.git("rev-parse", "HEAD").stdout.strip()

    def install_guard(self) -> None:
        """The real guard, with the pins of the synthetic ROM and the real hook script."""
        text = (TOOLS / "manifest.py").read_text(encoding="utf-8")
        text = text.replace("SIZE = 67_108_864", f"SIZE = {len(ROM)}")
        text = text.replace(manifest.SHA1, ROM_SHA1)
        self.assertNotIn("SIZE = 67_108_864", text)
        self.assertNotIn(manifest.SHA1, text)
        (self.repo / "tools" / "ps1" / "manifest.py").write_text(text, encoding="utf-8")
        shutil.copy2(TOOLS / "check_no_rom_data.py", self.repo / "tools" / "ps1" / "check_no_rom_data.py")
        shutil.copytree(REPO / "tools" / "ndslib", self.repo / "tools" / "ndslib")
        (self.repo / ".githooks").mkdir(exist_ok=True)
        hook = REPO / ".githooks" / "pre-commit"
        shutil.copy2(hook, self.repo / ".githooks" / "pre-commit")
        (self.repo / ".githooks" / "pre-commit").chmod(0o755)
        (self.repo / "README.md").write_text("synthetic P00 hook fixture\n", encoding="utf-8")

    def git(self, *args: str, check: bool = True) -> subprocess.CompletedProcess:
        return subprocess.run(GIT + list(args), cwd=self.repo, capture_output=True, text=True, check=check)

    def stage(self, path: str, data: bytes) -> None:
        target = self.repo / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        self.git("add", "--", path)

    def commit(self) -> subprocess.CompletedProcess:
        return self.git("commit", "-q", "-m", "case", check=False)

    def test_hook_blocks_then_allows(self):
        self.stage("assets/pack.narc", b"anything")
        blocked = self.commit()
        self.assertNotEqual(blocked.returncode, 0)
        self.assertIn("forbidden extension", blocked.stderr)
        self.assertEqual(self.git("rev-parse", "HEAD").stdout.strip(), self.initial)

        self.git("reset", "-q")
        self.stage("assets/blob.bin", PAD + RUN + PAD)
        blocked = self.commit()
        self.assertNotEqual(blocked.returncode, 0)
        self.assertIn("16-byte run of ROM", blocked.stderr)
        self.assertEqual(self.git("rev-parse", "HEAD").stdout.strip(), self.initial)

        self.git("reset", "-q")
        (self.repo / "assets" / "blob.bin").unlink()
        self.stage("assets/short.bin", PAD + RUN[:15] + PAD)
        allowed = self.commit()
        self.assertEqual(allowed.returncode, 0, allowed.stderr)
        self.assertNotEqual(self.git("rev-parse", "HEAD").stdout.strip(), self.initial)


class RealRepositoryTest(unittest.TestCase):
    """The fixtures never touch the real checkout's index."""

    def snapshot(self) -> tuple[str, bytes]:
        status = subprocess.run(["git", "status", "--porcelain=v1", "-z"], cwd=REPO,
                                capture_output=True, check=True).stdout
        # `.git` is a file in a worktree and in the workspace runner's copy: Git knows where the index is.
        where = subprocess.run(["git", "rev-parse", "--git-path", "index"], cwd=REPO, capture_output=True, text=True,
                               check=True).stdout.strip()
        index = (REPO / where).read_bytes()
        return status, index

    def test_index_unchanged_by_a_guard_cycle(self):
        before = self.snapshot()
        tmp = Path(tempfile.mkdtemp(prefix="sr-p00-real-"))
        try:
            rom = tmp / "ports" / "SonicRush_ROM"
            rom.parent.mkdir(parents=True)
            rom.write_bytes(ROM)
            repo = tmp / "ports" / "SonicRush-ps1"
            repo.mkdir(parents=True)
            subprocess.run(GIT + ["init", "-q"], cwd=repo, check=True)
            for path, data in (("a/pack.narc", b"anything"), ("a/blob.bin", PAD + RUN + PAD)):
                target = repo / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            subprocess.run(GIT + ["add", "-A"], cwd=repo, check=True)
            with pinned(), contextlib.chdir(repo), guard_run(rom) as (code, _, err):
                pass
            self.assertEqual(code, 1, err)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        self.assertEqual(before, self.snapshot())


if __name__ == "__main__":
    unittest.main()

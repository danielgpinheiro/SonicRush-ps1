"""Helpers of the regression tests (docs/ps1/REGRESSIONS.md). Each test carries the ID of its entry:

    @reg(9, "story lost after a stage")            a failure reads "REG-009 failed: story lost after a stage: ..."
    @known_failure(114, "boss 7 without talks")    an open bug: must fail on its assertion; a pass is reported as an error

A test whose input is missing (no build, no converted data, no emulator) is SKIPPED with "NOT RUN", never passed."""
import functools
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools/ps1"), str(ROOT / "tools/ps1/rushconv")]
RELEASE = ROOT / "build/ps1/playmenu"      # the full release disc (make -C ps1 dist copies it)
DEBUG = ROOT / "build/ps1/playmenudbg"     # the same disc with the debug overlay
SLOT = 0x801C0000
SLOT_BYTES = 256 * 1024


def reg(n, symptom):
    def deco(f):
        @functools.wraps(f)
        def run(self, *a, **k):
            try:
                return f(self, *a, **k)
            except AssertionError as e:
                raise AssertionError(f"REG-{n:03d} failed: {symptom}: {e}") from None
        run.reg, run.symptom = n, symptom
        return run
    return deco


def known_failure(n, symptom):
    def deco(f):
        @functools.wraps(f)
        def run(self, *a, **k):
            try:
                f(self, *a, **k)
            except AssertionError as e:
                raise unittest.SkipTest(f"KNOWN FAILURE REG-{n:03d}: {symptom}: {str(e).splitlines()[0][:200]}") from None
            raise AssertionError(f"REG-{n:03d} passes now ({symptom}): if the bug was fixed, turn the test into a normal one "
                                 "and update docs/ps1/REGRESSIONS.md")
        run.reg = n
        return run
    return deco


def need(p, how):
    """the file, or a skip that says how to make it"""
    p = Path(p)
    if not p.exists():
        if os.environ.get("REGRESS_STRICT"):
            raise AssertionError(f"{p.name} is missing ({how})")
        raise unittest.SkipTest(f"NOT RUN: {p.relative_to(ROOT) if ROOT in p.parents else p} is missing ({how})")
    return p


def release(name=""):
    return need(RELEASE / name, "tools/ps1/mkdisc.sh playmenu")


def text(p):
    return (ROOT / p).read_text()


def code(p):
    """a C/C++ source without its comments (strings kept)"""
    return re.sub(r'("(?:\\.|[^"\\\n])*")|//[^\n]*|/\*.*?\*/', lambda m: m.group(1) or " ", text(p), flags=re.S)


def ps1_sources(*suffixes):
    return sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "ps1").rglob("*") if p.suffix in (suffixes or
                  (".cpp", ".hh", ".c", ".h", ".S")))


def tool(name, *args):
    try:
        return subprocess.run(["mipsel-none-elf-" + name, *map(str, args)], capture_output=True, text=True, check=True).stdout
    except FileNotFoundError:
        raise unittest.SkipTest("NOT RUN: mipsel-none-elf binutils are not on the PATH") from None


@functools.lru_cache(None)
def symbols(elf):
    """name -> [(address, size)]"""
    out = {}
    for line in tool("nm", "-S", "-C", elf).splitlines():
        m = re.match(r"([0-9a-f]{8})(?: ([0-9a-f]{8}))? \w (.*)", line)
        if m:
            out.setdefault(m.group(3), []).append((int(m.group(1), 16), int(m.group(2) or "0", 16)))
    return out


def rpak(data):
    """tag -> bytes of an RPAK image"""
    assert data[:4] == b"RPAK", "not an RPAK image"
    out = {}
    for i in range(struct.unpack_from("<H", data, 6)[0]):
        off, size = struct.unpack_from("<II", data, 36 + 16 * i)
        out[data[32 + 16 * i:36 + 16 * i].decode()] = data[off:off + size]
    return out


def func(src, start, end="\n}\n"):
    """the text of one top-level function, from `start` to its closing brace"""
    i = src.index(start)
    return src[i:src.index(end, i) + len(end)]


def slot(sym_addr):
    return SLOT <= sym_addr < SLOT + SLOT_BYTES


def run_cpp(src, *args, std="c++17", flags=(), data=()):
    """compile a program for this Mac (with the sanitizers) and return its output; `data`: {name: bytes} files beside it"""
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "t.cpp").write_text(src)
        for name, b in dict(data).items():
            (d / name).write_bytes(b)
        c = subprocess.run(["c++", f"-std={std}", "-O1", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            *flags, "-o", "t", "t.cpp"], cwd=d, capture_output=True, text=True)
        if c.returncode:
            raise RuntimeError("the test program does not compile (did the function under test change?):\n" + c.stderr[:3000])
        r = subprocess.run(["./t", *map(str, args)], cwd=d, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError((r.stdout[-1500:] + r.stderr[:1500]).strip() or f"exit {r.returncode}")
        return r.stdout


def run_render(*parts, data=(), flags=()):
    """compile renderer sources of ps1/ for this computer with the stand-ins of host/ and run the program"""
    host = f"{ROOT}/tests/ps1/host"
    flags = ["-DSRUSH_PS1", f"-I{host}", "-iquote", host, "-iquote", f"{ROOT}/ps1", "-iquote", f"{ROOT}/dreamcast/game", *flags]
    return run_cpp("\n".join(parts), std="c++20", flags=flags, data=data)


@functools.lru_cache(None)
def limb_asm(source=None):
    """ps1/render/limb_hot.S assembled: (code, the defines of host/limb_asm.hh)"""
    with tempfile.TemporaryDirectory() as d:
        elf = f"{d}/limb.elf"
        tool("gcc", "-march=mips1", "-mabi=32", "-msoft-float", "-nostdlib", "-Wl,-Ttext=0x80010000,-e,srLimbDraw",
             "-o", elf, source or ROOT / "ps1/render/limb_hot.S", ROOT / "ps1/render/limb_win.S")
        tool("objcopy", "-O", "binary", "-j", ".text", elf, f"{d}/limb.bin")
        s = {m[2]: m[1] for m in re.finditer(r"([0-9a-f]{8}) T (\w+)", tool("nm", elf))}
        names = {"TRANSFORM": "srLimbTransform", "DRAW": "srLimbDraw", "WIN": "srLimbDrawWin", "FACES": "srLimbFaces", "MIXED": "srLimbDrawMixed", "CODES": "srLimbCodes", "RUN": "srLimbRun"}
        return (Path(d) / "limb.bin").read_bytes(), tuple(f"-DLIMB_{k}=0x{s[v]}u" for k, v in names.items())

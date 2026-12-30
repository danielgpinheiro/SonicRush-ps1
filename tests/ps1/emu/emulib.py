"""Emulator scenarios of the regression tests: the full debug disc (kind playmenudbg) on the windowless DuckStation with
the SCPH-101 BIOS. Every scenario is one run from power-on with fixed input (SRDEBUG.TXT keys, ps1/game/core.cpp); time
is counted in emulated frames, so a run always gives the same result. After it the test reads

    r.log          the console's text lines            r.word("g_srX")   a global at the end (from the RAM image)
    r.at(name)     that global once a second           r.vram / r.ram    the whole memories

The disc is built once with a padded SRDEBUG.TXT; each scenario runs on a copy-on-write clone with that one sector
replaced. A run is used by several tests, and is made only once."""
import array
import contextlib
import fcntl
import functools
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import unittest
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from reglib import DEBUG, RELEASE, ROOT, symbols  # noqa: E402

WS = ROOT.parents[1]
HOST = WS / "emu/duckstation-gh3-headless/duckstation-regtest"
BIOS = WS / "data/bios"
OUT = ROOT / "build/ps1/regress"
PAD = 1980          # bytes of SRDEBUG.TXT (2,047 at most, and always one sector)
SECTOR, HEAD = 2352, 24
MARK = b"#regress#"

# lines that must not appear in any scenario
BAD = re.compile(r"no room|FAILED|load fail|read fail|bind fail|alloc fail|arena fail|init fail|register fail|bad header"
                 r"|missing|did not fit|GPU stall|chain check|CRASH|HANG|not loaded|not on this disc|not handled yet"
                 r"|stage incomplete|music off|guard BAD|out of range|not started|not available", re.I)


def disc_write(f, at, data):
    """change bytes of one sector's data in a raw image, and the CRC the sector carries: the game reads a sector whose CRC
    is wrong again (REG-182). (The error correction behind it stays old: no emulator looks at it.)"""
    start = at // SECTOR * SECTOR
    assert start + HEAD <= at and at + len(data) <= start + HEAD + 2048, "not inside one sector's data"
    f.seek(at)
    f.write(data)
    f.seek(start + 16)
    e = 0
    for b in f.read(8 + 2048):
        e ^= b
        for _ in range(8):
            e = e >> 1 ^ (0xD8018001 if e & 1 else 0)
    f.seek(start + HEAD + 2048)
    f.write(struct.pack("<I", e))


class Skip(unittest.SkipTest):
    pass


def not_run(why):
    if os.environ.get("REGRESS_STRICT"):
        raise AssertionError(f"not run: {why}")
    raise Skip(f"NOT RUN: {why}")


def busy():
    """the name of a DuckStation that runs now (one at a time on this computer), or None"""
    for name in ("DuckStation", "duckstation-regtest"):
        if subprocess.run(["pgrep", "-x", name], capture_output=True).returncode == 0:
            return name
    return None


def wait_free():
    """One emulator at a time on this computer: wait for another session's run (REGRESS_WAIT seconds, 1,200 by default)"""
    end = time.monotonic() + float(os.environ.get("REGRESS_WAIT", "1200"))
    while busy():
        if time.monotonic() >= end:
            not_run(f"{busy() or 'the emulator'} is running (another session)")
        time.sleep(1)     # the other session's next run may follow at once


def tools():
    """skip when the emulator, the BIOS or the converted data is not on this computer"""
    if not HOST.exists():
        not_run(f"no emulator at {HOST}")
    if not (BIOS / "SCPH101.BIN").exists():
        not_run("no SCPH101.BIN in data/bios")
    if not (ROOT / "build/ps1/packs/MODELS.PAK").exists():
        not_run("the converted game data is missing (tools/ps1/rushconv/cli.py all)")


@functools.lru_cache(None)
def own_folder():
    """One program at a time uses OUT, until it ends: every run writes its keys into the one disc there, so a second program
    would change the disc under the first (REG-170). Taken before that disc is made. Returns the open lock file."""
    OUT.mkdir(parents=True, exist_ok=True)
    f = open(OUT / "in_use", "w")
    end = time.monotonic() + float(os.environ.get("REGRESS_WAIT", "1200"))
    while True:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return f
        except BlockingIOError:
            if time.monotonic() >= end:
                f.close()
                not_run(f"another program uses {OUT}")
            time.sleep(1)


@functools.lru_cache(None)
def disc():
    """(path of the scenario disc, offset of the SRDEBUG.TXT sector's data)"""
    tools()
    own_folder()
    if not os.environ.get("REGRESS_NO_BUILD"):
        env = dict(os.environ, SRDEBUG=MARK.decode() + "#" * (PAD - len(MARK)))
        r = subprocess.run(["tools/ps1/mkdisc.sh", "playmenudbg"], cwd=ROOT, env=env, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError("the debug disc does not build:\n" + (r.stdout + r.stderr)[-2000:])
    img = DEBUG / "game.bin"
    OUT.mkdir(parents=True, exist_ok=True)
    clone = OUT / "game.bin"
    clone.unlink(missing_ok=True)
    subprocess.run(["cp", "-c", img, clone], check=True)
    (OUT / "game.cue").write_text((DEBUG / "game.cue").read_text())
    with open(clone, "rb") as f:
        data = f.read(64 << 20)
        base, at = 0, data.find(MARK)
        while at < 0:
            base += (64 << 20) - 64
            f.seek(base)
            data = f.read(64 << 20)
            if len(data) < 64:
                raise RuntimeError("SRDEBUG.TXT is not on the debug disc (built without the padded text?)")
            at = data.find(MARK)
    at += base
    assert (at - HEAD) % SECTOR == 0, "SRDEBUG.TXT does not start a sector"
    return clone, at


@functools.lru_cache(None)
def release_disc():
    tools()
    own_folder()
    if not os.environ.get("REGRESS_NO_BUILD"):
        r = subprocess.run(["tools/ps1/mkdisc.sh", "playmenu"], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError("the release disc does not build:\n" + (r.stdout + r.stderr)[-2000:])
    return RELEASE / "game.bin"


class Run:
    def __init__(self, name, folder, watches, frames, code, elf=DEBUG / "srush.elf"):
        self.elf = elf
        self.name, self.dir, self.frames, self.code = name, folder, frames, code
        data = folder / "game"
        raw = (folder / "run.log").read_text(errors="replace") if (folder / "run.log").exists() else ""
        lines = [re.sub(r"\x1b\[[0-9;]*m", "", l.split("I/TTY: ", 1)[1]) for l in raw.splitlines() if "I/TTY: " in l]
        # the debug build writes its [PERF] line in pieces, one a picture: another message can come between two of them
        lines = [p for l in lines for p in (re.split(r"(?=SRUSH |cs: |cutscene: )", l, maxsplit=1) if l.startswith("[PERF]") else [l])]
        start = next((i for i, l in enumerate(lines) if "PSYQo Application" in l), 0)      # (the BIOS's own lines before it)
        self.log = [l for l in lines[start:] if not l.startswith("[PERF]")]
        self.perf = [dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", l)) for l in lines if l.startswith("[PERF]")]
        self.perf = [p for p in self.perf if "overlay_lines" in p and "stackfree" in p]      # (a line can be cut by another)
        self.ram = (data / "ram.bin").read_bytes() if (data / "ram.bin").exists() else b""
        self.vram = (data / "vram.bin").read_bytes() if (data / "vram.bin").exists() else b""
        self.samples = {}
        for i, (key, size) in enumerate(watches):
            p = data / f"watch_{i}.bin"
            raw = p.read_bytes() if p.exists() else b""
            step = 12 + size
            self.samples[key] = [(struct.unpack_from("<I", raw, o + 8)[0], raw[o + 12:o + step]) for o in range(0, len(raw), step)]

    def find(self, pattern):
        return [m for m in (re.search(pattern, l) for l in self.log) if m]

    def has(self, pattern):
        return bool(self.find(pattern))

    def order(self, *patterns):
        """the first of `patterns` that does not come after the ones before it, or None"""
        i = 0
        for p in patterns:
            while i < len(self.log) and not re.search(p, self.log[i]):
                i += 1
            if i == len(self.log):
                return p
            i += 1
        return None

    def bytes(self, name, size=None):
        a, n = address(name, self.elf)
        return self.ram[a & 0x1FFFFF:][:size or n]

    def word(self, name, index=0):
        return struct.unpack_from("<I", self.bytes(name, index * 4 + 4), index * 4)[0]

    def at(self, name, index=0):
        """[(frame, value)], once a second"""
        return [(f, struct.unpack_from("<I", b.ljust(4, b"\0"), index * 4)[0]) for f, b in self.samples[name]]

    def pixels(self, x, y, w, h):
        """a rectangle of the video memory at the end. Not for the two picture buffers: one is being drawn (use shots)"""
        return [struct.unpack_from(f"<{w}H", self.vram, ((y + j) * 1024 + x) * 2) for j in range(h)]

    def shots(self, first=0, last=10 ** 9):
        """[(frame, displayed picture 320x240 RGB)] of a scenario with `every`"""
        try:
            from PIL import Image
        except ImportError:
            not_run("Pillow is not installed (python3 -m pip install pillow)")
        out = [(int(p.stem[6:]), p) for p in sorted((self.dir / "game").glob("frame_*.png"))]
        out = [(n, Image.open(p).convert("RGB").resize((320, 240))) for n, p in out if first <= n <= last]
        assert out, f"{self.name}: no pictures"
        return out

    def sound(self, step=0.25):
        """the loudness (RMS) of every `step` seconds of the captured sound"""
        with wave.open(str(self.dir / "sound.wav")) as w:
            n = int(w.getframerate() * step) * w.getnchannels()
            a = array.array("h", w.readframes(w.getnframes()))
        if sys.byteorder != "little":
            a.byteswap()
        return [int((sum(x * x for x in a[i:i + n:7]) / len(a[i:i + n:7])) ** 0.5) for i in range(0, len(a) - n + 1, n)]


def differ(a, b, box):
    """how many pixels of the box (x0, y0, x1, y1) differ between two pictures"""
    p, q = a.crop(box).tobytes(), b.crop(box).tobytes()
    return sum(p[i:i + 3] != q[i:i + 3] for i in range(0, len(p), 3))


def share(picture, box, test):
    p = picture.crop(box).tobytes()
    return sum(bool(test(*p[i:i + 3])) for i in range(0, len(p), 3)) / (len(p) // 3)


def address(name, elf=DEBUG / "srush.elf"):
    """(address, size) of a global, with or without the sr:: namespaces"""
    s = symbols(elf)
    for full in (name, "sr::" + name, "sr::(anonymous namespace)::" + name, "(anonymous namespace)::" + name):
        if full in s:
            return s[full][0]
    raise RuntimeError(f"no symbol {name} in {elf.parent.name}: was it renamed?")


ALWAYS = ["g_srFrame", "g_srChainOverflows", "g_srBlockMisses", "g_srPerf", "g_srCoreX", "g_srCoreY", "g_srCoreTick",
          "g_srArena", "g_srCdSectors", "g_srXaTrack", "g_srXaChannel", "g_srXaPauses", "g_srXaResumes", "g_srXaStarts",
          "g_srSndZoneLoaded", "g_srHeapSpillFails", "g_srCdVblanks", "g_srCdReads", "g_srLogicTicks"]


@functools.lru_cache(None)
def scenario(name, debug, frames, inputs="", watch="", card="", every=0, audio=False, settings="", disc_edit=None, release=False):
    """Run once. `debug`: SRDEBUG keys, separated by blanks. `inputs`: "frame:Button:0|1 ..." (":2:" for pad 2 before the
    button). `watch`: more globals. `every`: a picture every N frames. `disc_edit`: function(open disc) on this clone only.
    `release`: the release disc as it is (no SRDEBUG keys)."""
    elf = (RELEASE if release else DEBUG) / "srush.elf"
    img, at = (release_disc(), 0) if release else disc()
    assert not (release and (debug or disc_edit)), "the release disc takes no SRDEBUG keys"
    wait_free()
    text = "\n".join(debug.split()).encode() + b"\n"
    assert len(text) <= PAD, "SRDEBUG text too long"
    folder = OUT / name
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    if disc_edit:
        own = folder / "game.bin"
        subprocess.run(["cp", "-c", img, own], check=True)
        (folder / "game.cue").write_text((OUT / "game.cue").read_text())
        img = own
    if not release:
        with open(img, "r+b") as f:
            disc_write(f, at, text + b"#" * (PAD - len(text)))
            if disc_edit:
                disc_edit(f)
    watches = [(n, min(address(n, elf)[1], 4096)) for n in ALWAYS + watch.split()]
    cmd = ["/usr/bin/timeout", str(max(120, frames // 20)), HOST, "-frames", frames, "-dumpdir", folder, "-dumpinterval",
           every or 10 ** 8, "-renderer", "Software", "-console", "-log", "Info"]
    if not os.access("/usr/bin/timeout", os.X_OK):
        cmd[0] = shutil.which("timeout") or not_run("no timeout command")
    if audio:
        cmd += ["-capture", folder / "sound.wav"]
    for i, s in enumerate(watches):
        cmd += ["-watch", f"{address(s[0], elf)[0]:x}:{s[1]}"]
    s = {"Main/EmulationSpeed": "0", "GPU/UseThread": "false", "BIOS/SearchDirectory": BIOS, "BIOS/PathNTSCU": "SCPH101.BIN",
         "BIOS/PatchFastBoot": "true", "BIOS/TTYLogging": "true", "MemoryCards/Card1Type": "Shared" if card else "None",
         "MemoryCards/Card2Type": "None", "Pad1/Type": "DigitalController", "Display/CropMode": "None"}
    if card:
        s["MemoryCards/Card1Path"] = card
    s.update(kv.split("=", 1) for kv in settings.split())
    for k, v in s.items():
        cmd += ["-setting", f"{k}={v}"]
    for i in inputs.split():
        cmd += ["-input", i if i.count(":") == 3 else i.replace(":", ":1:", 1)]
    with open(folder / "run.log", "w") as log:
        code = subprocess.run([str(c) for c in cmd + [img.with_suffix(".cue")]], stdout=log, stderr=subprocess.STDOUT).returncode
    r = Run(name, folder, watches, frames, code, elf)
    if not os.environ.get("REGRESS_KEEP"):
        for p in ("game.bin",):
            (folder / p).unlink(missing_ok=True)
    return r


@functools.lru_cache(None)
def act_start(debug):
    """the frame where the act or boss of these SRDEBUG keys starts to run, from a short run without buttons. The tests count
    their buttons, their length and their pictures from it, so that a shorter or longer load does not move them"""
    r = scenario("start_" + re.sub(r"\W+", "_", debug), debug, 1500)
    f, v = next(((f, v) for f, v in r.at("g_srCoreTick") if v), (0, 0))
    if not v:
        raise RuntimeError(f"{debug}: no act runs in the first 1,500 frames")
    return f - v        # (a tick for each frame)


def pcsx_redux(name, debug, frames, watch):
    """The same disc on PCSX-Redux (no window): {global: [values, every 60 frames]}, for bugs seen only there"""
    img, at = disc()
    if subprocess.run(["pgrep", "-x", "PCSX-Redux"], capture_output=True).returncode == 0:
        not_run("PCSX-Redux is running (another session)")
    text = "\n".join(debug.split()).encode() + b"\n"
    with open(img, "r+b") as f:
        disc_write(f, at, text + b"#" * (PAD - len(text)))
    r = subprocess.run(["tools/ps1/headless.sh", "--no-build", "--kind", "playmenudbg", "--cue", OUT / "game.cue", "--frames",
                        str(frames), "--watch", ",".join(watch), "--out", OUT / name, "--timeout", "400"], cwd=ROOT,
                       capture_output=True, text=True)
    out = r.stdout + "".join(p.read_text(errors="replace") for p in sorted((OUT / name).glob("*.log")))
    if r.returncode in (2, 3) and "no emulator" in r.stderr:
        not_run("PCSX-Redux is not installed")
    return r, out, {w: [int(v, 0) for v in re.findall(rf"\b{w}=(0x[0-9a-fA-F]+|\d+)", out)] for w in watch}


def chosen(scene):
    """REGRESS_SCENES (a pattern) limits the tests that visit every scene. For prove.py: a run with it proves no fix"""
    return re.search(os.environ.get("REGRESS_SCENES", ""), scene) is not None


def tap(frame, button, hold=6):
    return f"{frame}:{button}:1 {frame + hold}:{button}:0 "


class Case(unittest.TestCase):
    @contextlib.contextmanager
    def subTest(self, name):
        """a part of a test that fails on its own: its message needs the entry's ID too"""
        test = getattr(self, self._testMethodName)
        with super().subTest(name):
            try:
                yield
            except AssertionError as e:
                raise AssertionError(f"REG-{test.reg:03d} failed: {getattr(test, 'symptom', '')}: {e}") from None

    def ran(self, r):
        """the run came to its end: no freeze, no crash, no refused memory, no lost packet line"""
        self.assertEqual(r.code, 0, f"{r.name}: the emulator run did not end ({'stopped by the time limit: a freeze' if r.code == 124 else r.code})")
        self.assertTrue(r.ram, f"{r.name}: no memory image")
        bad = [l for l in r.log if BAD.search(l) and "navi/faces_" not in l]     # (the navigator's face: REG-054, open)
        self.assertFalse(bad, f"{r.name}: {bad[:3]}")
        self.assertTrue(r.has("SRUSH boot: pass 0000007f fail 00000000"), f"{r.name}: the boot checks did not all pass")
        alive = any(r.at(n)[-1][1] != r.at(n)[-4][1] for n in ("g_srLogicTicks", "g_srCdSectors"))
        self.assertTrue(alive, f"{r.name}: freeze: no logic step and no CD read in the last three seconds, last line: {r.log[-1]}")
        return r



BASE = Path(__file__).with_name("baseline.json")


def baseline(test, key, measured, worse):
    """Compare numbers with the stored ones. `worse`: name -> (direction, tolerance): "-" = lower is worse, "+" = higher
    is worse. REGRESS_REBASE="reason" stores the new numbers and the reason: only with the user's agreement (CLAUDE.md)."""
    data = json.loads(BASE.read_text()) if BASE.exists() else {"reasons": [], "scenes": {}}
    why = os.environ.get("REGRESS_REBASE")
    if why:
        data["scenes"].setdefault(key, {}).update(measured)
        if why not in data["reasons"]:
            data["reasons"].append(why)
        BASE.write_text(json.dumps(data, indent=1, sort_keys=True) + "\n")
        return
    old = data["scenes"].get(key)
    test.assertIsNotNone(old, f"no baseline for {key}")
    bad = []
    for name, (way, tol) in worse.items():
        d = measured[name] - old[name]
        if (d < -tol) if way == "-" else (d > tol):
            bad.append(f"{key}: {name} {measured[name]}, was {old[name]} (tolerance {tol})")
    test.assertFalse(bad, "; ".join(bad))


# ---------------------------------------------------------------- the drawing list, read from the memory image

def prim_words(w, i, end):
    """length in words of the GP0 command at w[i], or None for a command this port never sends"""
    c = w[i] >> 24
    if 0x20 <= c < 0x40:
        v, t, g = 4 if c & 8 else 3, 1 if c & 4 else 0, 1 if c & 16 else 0
        return 1 + v * (1 + t) + (v - 1 if g else 0)
    if 0x40 <= c < 0x60:
        if not c & 8:
            return 4 if c & 16 else 3
        for k in range(i + 3, end):
            if w[k] & 0xF000F000 == 0x50005000:
                return k + 1 - i
        return None
    if 0x60 <= c < 0x80:
        return 2 + (1 if c & 4 else 0) + (0 if c >> 3 & 3 else 1)
    if 0x80 <= c < 0xA0:
        return 4
    if 0xE1 <= c <= 0xE6 or c in (0, 1):
        return 1
    if c == 2:
        return 3
    if 0xA0 <= c < 0xC0 and i + 2 < end:
        a, b = w[i + 2] & 0xFFFF or 1024, w[i + 2] >> 16 or 512
        return 3 + (a * b + 1) // 2
    return None


def draw_list(r, k):
    """(commands, fault): the whole drawing list of buffer k. `fault` names the first packet that a GPU cannot read"""
    a, size = address("s_otBuf", r.elf)
    n = size // 8
    ram, out, seen = r.ram, [], 0
    p = (a & 0x1FFFFF) + (k + 1) * n * 4 - 4
    while True:
        h, = struct.unpack_from("<I", ram, p)
        words = h >> 24
        if words:
            w = struct.unpack_from(f"<{words}I", ram, p + 4)
            i = 0
            while i < words:
                s = prim_words(w, i, words)
                if s is None or i + s > words:
                    return out, f"packet at {p:06x}: command {w[i]:08x} at word {i} of {words}"
                out.append(w[i:i + s])
                i += s
        p = h & 0xFFFFFF
        seen += 1
        if p & 0x800000:
            return out, None
        if p >= 0x200000 or p & 3 or seen > 60000:
            return out, f"bad link {p:06x} after {seen} packets"


def longest_packet(r, k):
    """words of the longest packet in the drawing list of buffer k"""
    a, size = address("s_otBuf", r.elf)
    p, longest = (a & 0x1FFFFF) + (k + 1) * (size // 8) * 4 - 4, 0
    for _ in range(60000):
        h, = struct.unpack_from("<I", r.ram, p)
        longest, p = max(longest, h >> 24), h & 0xFFFFFF
        if p >= 0x200000 or p & 3:
            break
    return longest


def texture_pages(cmds):
    """the (x, y) of every texture page a textured command reads, with a sample command"""
    page, out = None, {}
    for w in cmds:
        c = w[0] >> 24
        if c == 0xE1:
            page = w[0] & 0x1FF
        elif 0x20 <= c < 0x40 and c & 4:
            page = w[5 if c & 16 else 4] >> 16 & 0x1FF
            out.setdefault(page, w)
        elif 0x60 <= c < 0x80 and c & 4 and page is not None:
            out.setdefault(page, w)
    return {((p & 15) * 64, (p >> 4 & 1) * 256, p >> 7 & 3): w for p, w in out.items()}

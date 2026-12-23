"""RV-88: boss_ps1.cpp's sampleDani reads both forms of pack_dani: the compact one gives the pose of the full one.

A synthetic animation (no game data) is packed both ways; the same C++ function must give equal joints for every frame."""
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from reglib import reg

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ps1"))
from pack_player import pack_dani  # noqa: E402

SRC = ROOT / "ps1/render/boss_ps1.cpp"
NJ, NF = 7, 9


def body(s, start):
    i = s.index(start)
    return s[i:s.index("\n}\n", i) + 3]


def dca() -> bytes:
    """One animation, every channel form: identity, constant, per frame, a non-orthonormal matrix, equal channels."""
    chans, data = bytearray(), bytearray()

    def put(b):
        o = len(data)
        data.extend(b)
        return o
    for j in range(NJ):
        tm, rm, sm = (1, 2, 3)[j % 3], (3, 2, 3, 1, 3, 2, 3)[j], (3, 1, 2)[j % 3]
        matrix = j == 4
        t = put(b"".join(struct.pack("<3f", j + f, -2.5 * f, 0.25 * j) for f in range(NF if tm == 3 else 1)))
        if matrix:
            r = put(b"".join(struct.pack("<9h", *[(k * 900 + f * 300) % 16000 for k in range(9)]) for f in range(NF)))
        else:
            r = put(b"".join(struct.pack("<4h", 16384 - 40 * f, 100 * f, 50 * j, 0) for f in range(NF if rm == 3 else 1)))
        s = put(b"".join(struct.pack("<3f", 1 + f / 8, 1, 2) for f in range(NF if sm == 3 else 1)))
        while len(data) & 3:
            data.append(0)
        chans += struct.pack("<BBBBIII", tm, rm, sm, 1 if matrix else 0, t, r, s)
    head = struct.pack("<4sHHIHHI", b"DCA1", 1, 1, 0, 1, NJ, 20)
    och = 20 + 32
    head += struct.pack("<16sHHIII", b"a", NF, NJ, och, och + len(chans), 0)
    return head + bytes(chans) + bytes(data)


CPP = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct MdlHeader { unsigned nj; };
static MdlHeader s_mdls[1] = {{@NJ@}};
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }
static uint32_t isqrt32(uint32_t v) { uint32_t r = 0; while ((uint64_t)(r + 1) * (r + 1) <= v) r++; return r; }
static void quatToRowsQ12(int32_t w, int32_t x, int32_t y, int32_t z, int32_t *r) {
    memset(r, 0, 36); r[0] = w; r[1] = x; r[2] = y; r[3] = z;
}
@STRUCT@
@SAMPLE@
static uint8_t a[65536], b[65536];
int main(int, char **v) {
    FILE *f = fopen(v[1], "rb"); fread(a, 1, sizeof a, f); fclose(f);
    f = fopen(v[2], "rb"); fread(b, 1, sizeof b, f); fclose(f);
    int bad = 0, moved = 0;
    LocalJnt first[@NJ@];
    for (int t = 0; t < @NF@; t++) {
        LocalJnt p[@NJ@], q[@NJ@];
        memset(p, 0, sizeof p); memset(q, 0, sizeof q);
        sampleDani(a, 0, t, 0, p); sampleDani(b, 0, t, 0, q);
        if (!t) memcpy(first, p, sizeof p);
        moved |= memcmp(first, p, sizeof p);
        if (memcmp(p, q, sizeof p)) { printf("frame %d differs\n", t); bad = 1; }
    }
    return bad || !moved;
}
"""


class DaniCompact(unittest.TestCase):
    @reg(64, "stiff Sonic: the compact animation gives another pose")
    def test_same_pose(self):
        src = SRC.read_text()
        struct_ = re.search(r"struct LocalJnt \{.*?\n?\};", src, re.S).group(0)
        cpp = CPP.replace("@STRUCT@", struct_).replace("@SAMPLE@", body(src, "static void sampleDani("))
        cpp = cpp.replace("@NJ@", str(NJ)).replace("@NF@", str(NF))
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / "a.dca").write_bytes(dca())
            for name, compact in (("full", False), ("compact", True)):
                (d / name).write_bytes(pack_dani(d / "a.dca", {0}, 2, compact=compact))
            self.assertEqual((d / "compact").read_bytes()[2] & 1, 1)
            self.assertLess((d / "compact").stat().st_size, (d / "full").stat().st_size)
            (d / "t.cpp").write_text(cpp)
            subprocess.run(["c++", "-std=c++17", "-fsanitize=address,undefined", "-w", "-o", d / "t", d / "t.cpp"], check=True)
            r = subprocess.run([d / "t", d / "full", d / "compact"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, (r.stdout + r.stderr)[:1500])


if __name__ == "__main__":
    unittest.main()

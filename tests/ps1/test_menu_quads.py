"""RV-90: menu quads keep one texel a pixel: clipped at both sides, across a texture page, ending on texel 256, flipped."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from reglib import reg

ROOT = Path(__file__).resolve().parents[2]


def body(path, start):
    s = (ROOT / path).read_text()
    i = s.index(start)
    return s[i:s.index("\n}\n", i) + 3]


CPP = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef int32_t mn_num;
#define MNI(i) ((int32_t)(i) * 256)
#define MN_NUM_MUL(a, b) ((int32_t)(((int64_t)(a) * (b)) >> 8))
struct MnQuad { mn_num x, y, w, h, u0, v0, u1, v1; };
struct MnRegion { mn_num sx0, sy0, sx1, sy1, dx, dy, scale; };
struct MnOut { mn_num x, y, w, h, u0, v0, u1, v1; };
@SPAN@
@SPLIT@
@PROJECT@
/* the texel each pixel of the piece shows, as the GPU steps: t0 + k * (t1 - t0) / pixels */
static void check(int s, int a0, int a1, int base, int shift) {
    QuadSpan o[8];
    const int len = a1 > a0 ? a1 - a0 : a0 - a1;
    const int n = splitQuadAxis(o, 8, MNI(s), MNI(len), MNI(a0), MNI(a1), base, shift);
    int seen = 0;
    for (int i = 0; i < n; i++)
        for (int p = o[i].p0; p < o[i].p1; p++, seen++) {
            const int k = p - o[i].p0, w = o[i].p1 - o[i].p0;
            const int t = (o[i].page << shift) + o[i].t0 + (o[i].t1 - o[i].t0) * k / w;
            const int want = base + (a1 > a0 ? a0 + (p - s) : a0 - 1 - (p - s));
            if (t != want) {
                printf("s %d a %d..%d base %d: pixel %d shows %d, not %d\n", s, a0, a1, base, p, t, want);
                assert(0);
            }
        }
    assert(seen == len);
}
int main() {
    for (int base = 0; base < 256; base += 17)
        for (int a = 0; a < 200; a += 13)
            for (int len = 1; len < 260; len += 11)
                for (int sh = 7; sh <= 8; sh++) {
                    check(5, a, a + len, base, sh);
                    check(5, a + len, a, base, sh);
                }
    check(0, 0, 256, 0, 8);
    MnRegion r = {0, 0, MNI(256), MNI(192), MNI(64), 0, MNI(2)};
    for (int y = 0; y <= 64; y++) { /* a 512x256 picture slid by y: cut at the top, the bottom and the right */
        MnQuad q = {MNI(-3), MNI(-y), MNI(512), MNI(256), 0, 0, MNI(512), MNI(256)};
        MnOut o;
        assert(mn_project(&q, &r, &o));
        assert(o.v0 == MNI(y) && o.v1 == MNI(y + 192) && o.u0 == MNI(3) && o.u1 == MNI(259));
        assert(o.h == MNI(384) && o.w == MNI(512));
    }
    puts("ok");
}
"""


class MenuQuads(unittest.TestCase):
    @reg(118, "horizontal lines in the slides before the title")
    def test_one_texel_a_pixel(self):
        src = CPP.replace("@SPAN@", re.search(r"struct QuadSpan .*", (ROOT / "ps1/render/ovl2d.hh").read_text()).group(0))
        src = src.replace("@SPLIT@", body("ps1/render/ovl2d.hh", "int splitQuadAxis("))
        src = src.replace("@PROJECT@", body("ps1/render/mn_ps1.cpp", "int mn_project(const MnQuad"))
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / "t.cpp"
            c.write_text(src)
            subprocess.run(["clang++", "-std=c++20", "-fsanitize=undefined", "-o", f"{d}/t", str(c)], check=True)
            r = subprocess.run([f"{d}/t"], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()

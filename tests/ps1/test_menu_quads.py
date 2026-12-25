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


SOFT = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
@SPAN@
@SOFT@
/* the texel each pixel shows, as the GPU steps, against the exact place in the picture: no hole, nothing from outside
 * the picture, never more than about one texel off (one pixel where the picture is made smaller) */
static void check(int s, int len, int a0, int a1, int base, int shift, bool second) {
    QuadSpan o[15];
    const int n = softQuadAxis(o, 15, s, len, a0, a1, base, shift, second);
    int p = (s + 128) >> 8;
    const double r = (double)(a1 - a0) / len, m = r < 0 ? -r : r, c = second ? (m < 1 ? -r / 2 : r / 2) : 0;
    const int lo = base + (((a1 < a0 ? a1 : a0) + 128) >> 8), hi = base + (((a1 < a0 ? a0 : a1) + 128) >> 8) - 1;
    for (int i = 0; i < n; i++) {
        if (o[i].p0 != p) printf("a hole: s %d len %d a %d..%d base %d\n", s, len, a0, a1, base), exit(1);
        for (; p < o[i].p1; p++) {
            const int k = p - o[i].p0, w = o[i].p1 - o[i].p0;
            const double t = (o[i].page << shift) + o[i].t0 + .5 + (double)(o[i].t1 - o[i].t0) * k / w;
            const double want = base + a0 / 256. + (a1 < a0 ? -1 : 0) + c + (p - s / 256.) * r + .5;
            double e = want < lo ? t - lo - .5 : want > hi + 1 ? t - hi - .5 : t - want;
            if (e < 0) e = -e;
            if ((int)t < lo || (int)t > hi || e > (hi - lo < 16 ? 1.3 : 1.125) * (m > 1 ? m : 1))
                printf("s %d len %d a %d..%d base %d second %d: pixel %d shows %.2f, not %.2f (%d..%d)\n", s, len, a0, a1, base, second, p, t, want, lo, hi), exit(1);
        }
    }
    if (p != (s + len + 128) >> 8) printf("short: s %d len %d a %d..%d\n", s, len, a0, a1), exit(1);
}
int main() {
    const int num[] = {5, 5, 3, 1}, den[] = {4, 8, 4, 2}; /* the screen, Battle Play's halves, the face, the dial */
    for (int q = 0; q < 4; q++)
        for (int k = 0; k < 8; k++)
            for (int base = 0; base < 256; base += 37)
                for (int a = 0; a < 200; a += 29)
                    for (int w = 8; w <= 256; w += 24)
                        for (int s = 0; s < 1280; s += 192) {
                            const int len = w * 256 * num[q] / den[q], a0 = a * 256, a1 = (a + w) * 256;
                            check(s, len, k & 1 ? a1 : a0, k & 1 ? a0 : a1, base, k & 2 ? 8 : 7, (k & 4) != 0);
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

    @reg(165, "lines over the big pictures of the menus")
    def test_REG_165_places(self):
        span = re.search(r"struct QuadSpan .*", (ROOT / "ps1/render/ovl2d.hh").read_text()).group(0)
        src = SOFT.replace("@SPAN@", span).replace("@SOFT@", body("ps1/render/ovl2d.hh", "int softQuadAxis("))
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "s.cpp").write_text(src)
            subprocess.run(["c++", "-std=c++20", "-O1", "-w", "-o", d + "/s", d + "/s.cpp"], check=True)
            out = subprocess.run([d + "/s"], capture_output=True, text=True).stdout
        self.assertEqual(out, "ok\n")


if __name__ == "__main__":
    unittest.main()

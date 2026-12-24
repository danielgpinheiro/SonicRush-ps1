"""P18 round 2 (RV-92, RV-95, RV-97, RV-98): what the user's second list found.

test_bundle*: a conversation's one file (pack_vfs.py talk_bundle) holds the script, every picture its pages name and
every message, equal to the packs they come from. Synthetic data, no game data.
test_spu_stream: spuSink (ps1/audio/snd_out_ps1.cpp) writes the same bytes whatever the file offset and the pieces.
The rest reads the sources: the wiring that was missing."""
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
import pack_vfs as pv  # noqa: E402


def text(p):
    return (ROOT / p).read_text()


def csi(w, h, px, pal=()):
    return b"CSI1" + struct.pack("<6H", w, h, 1, 0, len(pal), 0) + struct.pack(f"<{len(pal)}H", *pal) + px


def page(port=(0, 0), frame=0, mode=1):
    q = [0] * 13
    q[1], q[2], q[3], q[7] = mode, port[0], port[1], frame
    return struct.pack("<13i", *q)


class Bundle(unittest.TestCase):
    def make(self, colours):
        port, frame = [-1] * (13 * 24), [-1] * 16
        port[24 * 1 + 2], port[24 * 8 + 1], frame[1] = 3, 1, 0x70002
        sec = {"td_port": struct.pack("<312i", *port), "td_frame": struct.pack("<16i", *frame)}
        img = [csi(80, 80, bytes((k + i) & 0xFF for i in range(6400)), (0, 0, 0x1234 + k)) for k in range(5)]
        msg = [csi(128, 56, bytes(colours[(i * 7 + k) % len(colours)] for i in range(128 * 56))) for k in range(6)]
        pages = [page((1, 2), 1), page((8, 1), 1), page((1, 2), 1, 5)]
        script = b"#BTK" + struct.pack("<6i", 0, 1, 1, len(pages), 0, 0) + b"".join(pages)
        return pv.talk_bundle(script, 2, sec, img, msg), script, img, msg

    def check(self, colours, bits):
        b, script, img, msg = self.make(colours)
        off, size, nimg, nmsg, first, bpp = struct.unpack_from("<6I", b, 4)
        self.assertEqual((b[:4], b[off:off + size], first, bpp), (b"CTK1", script, 2, bits))
        table = [struct.unpack_from("<3I", b, 44 + 12 * i) for i in range(nimg)]
        self.assertEqual(sorted(t[0] for t in table), [1, 2, 3])
        for v, o, n in table:
            want = bytearray(img[v])
            pv.fix_csi(want, 0)
            self.assertEqual((o & 3, b[o:o + n]), (0, bytes(want)))
        self.assertEqual(nmsg, 3)
        at = table[-1][1] + (table[-1][2] + 3 & ~3)
        n = 128 * 56 * bpp // 8
        for k in range(nmsg):
            px = bytes(b[28 + (c >> s & (1 << bpp) - 1)] for c in b[at + k * n:at + (k + 1) * n] for s in range(0, 8, bpp))
            self.assertEqual(px, msg[first + k][16:])

    @reg(90, "the bundled dialogue pictures differ")
    def test_bundle_two_colours(self):
        self.check((238, 239), 1)

    @reg(90, "the bundled dialogue pictures differ")
    def test_bundle_many_colours(self):
        self.check((225, 226, 227, 228, 229, 230, 231, 232, 233, 238, 239), 4)


CPP = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static uint8_t spu[65536];
static int bad;
static void PS1SpuWrite(uint32_t a, const void *d, uint32_t n) {
    if (n % 16 || a % 8 || ((uintptr_t)d & 3)) bad++;
    memcpy(spu + a, d, n);
}
@BODY@
int main() {
    static uint8_t file[40960];
    alignas(4) static uint8_t buf[16384];
    for (unsigned i = 0; i < sizeof(file); i++) file[i] = (uint8_t)(rand() >> 4 | 1);
    const uint32_t offs[] = {0, 124, 2044, 2048, 5000}, sizes[] = {4, 16, 30432, 2048, 20001};
    for (uint32_t off : offs) for (uint32_t size : sizes) for (uint32_t half = 1; half <= 4; half *= 2) {
        memset(spu, 0xEE, sizeof(spu));
        SpuStream s = {off & 2047u, size, 512, 0, {}};
        const uint32_t lba = off / 2048, n = (off % 2048 + size + 2047) / 2048;
        for (uint32_t k = 0; k < n; k += half) {
            const uint32_t m = n - k < half ? n - k : half;
            memcpy(buf, file + (lba + k) * 2048, m * 2048);
            spuSink(&s, buf, k, m);
        }
        const uint32_t whole = (size + 15) & ~15u;
        if (memcmp(spu + 512, file + off, size)) bad++;
        for (uint32_t i = size; i < whole; i++) if (spu[512 + i]) bad++;
        if (spu[511] != 0xEE || spu[512 + whole] != 0xEE) bad++;
    }
    printf("%d\n", bad);
}
"""


class Sources(unittest.TestCase):
    @reg(90, "long loads and silence around dialogues")
    def test_spu_stream(self):
        t = text("ps1/audio/snd_out_ps1.cpp")
        a = t.index("struct SpuStream {")
        with tempfile.TemporaryDirectory() as d:
            c, x = Path(d) / "t.cpp", Path(d) / "t"
            c.write_text(CPP.replace("@BODY@", t[a:t.index("\n}\n", t.index("bool spuSink(")) + 3]))
            subprocess.run(["c++", "-std=c++17", "-O1", "-fsanitize=address,undefined", "-o", x, c], check=True)
            self.assertEqual(subprocess.run([x], check=True, capture_output=True, text=True).stdout.strip(), "0")

    @reg(98, "no music in the main menu")
    def test_menu_music_is_not_paused_by_hand(self):
        """RV-92: the menus paused the music around their own reads and the pause could stay; the CD layer does it"""
        self.assertNotIn("PS1XaPause", text("ps1/render/mn_ps1.cpp"))

    @reg(102, "no voice on the results screen")
    def test_results_voice(self):
        """RV-98: the results screen asks for the character's voice through g_ui_hooks.voice"""
        self.assertRegex(text("ps1/game/core.cpp"), r"g_ui_hooks\.voice\s*=\s*uiVoiceHook")

    @reg(95, "results music is cut early")
    def test_music_clock(self):
        """RV-99: a track's position comes from the line counter (GPU::now stands still in a load and the results' music
        ended seconds early), at 839.16 lines a row: 15,734.27 lines / 18.75 rows a second"""
        t = text("ps1/audio/xa_music.cpp")
        self.assertNotRegex(t, r"->now\(\)")
        a = t.index("uint32_t currentRows() {")
        src = """#include <cstdint>
#include <cstdio>
static uint32_t line;
struct { uint32_t posBase, posLines, posT0; bool running = true, paused = false, ended = false; } s_xa;
struct { bool isStreaming() { return true; } } s_action;
static uint32_t hblSince(uint32_t t0) { return (line - t0) & 0xFFFFu; }
""" + t[a:t.index("\n}\n", a) + 3] + """int main() {
    s_xa.posBase = 7; s_xa.posLines = 15734 * 200; s_xa.posT0 = 65000; line = 65536 + 200;
    printf("%u", currentRows());
}"""
        with tempfile.TemporaryDirectory() as d:
            c, x = Path(d) / "t.cpp", Path(d) / "t"
            c.write_text(src)
            subprocess.run(["c++", "-std=c++17", "-o", x, c], check=True)
            rows = int(subprocess.run([x], check=True, capture_output=True, text=True).stdout)
        self.assertAlmostEqual(rows, 7 + (15734 * 200 + 736) / (15734.27 / 18.75), delta=1.5)

    @reg(39, "HUD cut off at the top or bottom")
    def test_hud_margin(self):
        """RV-97: the HUD stays 20 lines inside the 240 of the picture"""
        t = text("ps1/game/core.cpp")
        y0, y1 = (int(re.search(rf"kHud{k}\s*=\s*(\d+)", t).group(1)) for k in ("Y0", "Y1"))
        self.assertGreaterEqual(y0, 20)
        self.assertLessEqual(y1, 220)


if __name__ == "__main__":
    unittest.main()

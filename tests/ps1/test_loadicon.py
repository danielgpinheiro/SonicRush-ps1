"""P16b: tools/ps1/pack_loadicon.py on a synthetic GIF."""
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

try:
    from PIL import Image
except ImportError:
    Image = None


@unittest.skipUnless(Image, "Pillow missing")
class LoadIcon(unittest.TestCase):
    def pack(self, frames: int, clear: bool = False):
        with tempfile.TemporaryDirectory() as d:
            ims = []
            for i in range(frames):
                im = Image.new("RGB", (128, 96), (0, 120, 248))
                im.paste((248, 0, 200), (64, 0, 128, 96))
                im.paste((248, 248, 248), (i % 40, 20, i % 40 + 16, 60))
                ims.append(im)
            gif, out = Path(d, "a.gif"), Path(d, "a.bin")
            if clear:                                  # transparent top rows
                ims = [im.convert("RGBA") for im in ims]
                for im in ims:
                    im.paste((0, 0, 0, 0), (0, 0, 128, 16))
            ims[0].save(gif, save_all=True, append_images=ims[1:], duration=33, loop=0, disposal=2)
            r = subprocess.run([sys.executable, str(ROOT / "tools/ps1/pack_loadicon.py"), str(gif), str(out)],
                               capture_output=True, text=True)
            return r, out.read_bytes() if out.exists() else b""

    def test_layout(self):
        r, b = self.pack(90)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(b), 12 * 64 // 2 * 48 + 64)
        pal = struct.unpack("<32H", b[-64:])
        self.assertEqual((pal[0], pal[16]), (0, 0))    # 0x0000 is transparent on the GPU
        self.assertNotIn(0, pal[1:16] + pal[17:])
        self.assertTrue(all(v & 15 and v >> 4 for v in b[:-64]))   # an opaque GIF has no hole
        first = b[0] & 15                              # left half: blue; right half: magenta, own palette
        c = pal[first]
        self.assertGreater(c >> 10 & 31, 25)
        self.assertLess(c & 31, 6)
        c = pal[16 + (b[31] >> 4)]
        self.assertGreater(c & 31, 25)

    def test_transparent(self):
        r, b = self.pack(90, clear=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        for k in range(12):
            f = b[k * 1536:(k + 1) * 1536]
            self.assertFalse(any(f[:8 * 32]))
            self.assertTrue(all(v & 15 and v >> 4 for v in f[8 * 32:]))

    def test_size_matches_the_console(self):
        h = (ROOT / "ps1/audio/spu.hh").read_text()
        self.assertIn("PS1_SPU_ICON_BYTES   18496u", h)


if __name__ == "__main__":
    unittest.main()

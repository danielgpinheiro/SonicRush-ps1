"""RV-87: bgm.c's PS1 table keeps hashes, not names: they must differ, fit, and every stream must be on the disc."""
import struct
import unittest
from pathlib import Path

from reglib import reg

ROOT = Path(__file__).resolve().parents[2]
STREAMS = ROOT / "build/dreamcast/audio/disc_music/streams.txt"
TABLE = ROOT / "build/ps1/audio/MUSIC.TBL"


def fnv(s, n):
    h = 0x811C9DC5
    for c in s.encode()[:n]:
        h = ((h ^ c) * 0x01000193) & 0xFFFFFFFF
    return h


def fold(s):
    h = fnv(s, 32)
    return (h ^ (h >> 16)) & 0xFFFF


@unittest.skipUnless(STREAMS.is_file() and TABLE.is_file(), "converted music not built")
class BgmTable(unittest.TestCase):
    def setUp(self):
        rows = [l.split() for l in STREAMS.read_text().splitlines() if l and l[0] != "#"]
        self.rows = [r for r in rows if r[0] != "bgmtab" and r[2] != "-"]

    @reg(1, "no music: the track table is incomplete")
    def test_fits_and_has_every_column(self):
        self.assertLessEqual(len(self.rows), 128)
        self.assertTrue(all(len(r) == 9 for r in self.rows))
        self.assertLess(max(int(r[6]) for r in self.rows), 32)
        self.assertLess(max(len(c) for r in self.rows for c in r), 32)

    @reg(1, "no music: two tracks share a name hash")
    def test_hashes_differ(self):
        for col in (0, 2):
            names = {r[col] for r in self.rows}
            self.assertEqual(len({fold(n) for n in names}), len(names))

    @reg(1, "no music: the track table does not match the disc")
    def test_every_stream_is_in_music_tbl(self):
        b = TABLE.read_bytes()
        nf = struct.unpack_from("<I", b, 16)[0]
        keys = {fnv(b[o + 4:o + 28].rstrip(b"\0").decode(), 24) for o in range(24 + 4 * nf, len(b) - 47, 48)}
        missing = [r for r in self.rows if r[7] == "0" and fnv(f"{r[0]}__{r[8]}", 24) not in keys]
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()

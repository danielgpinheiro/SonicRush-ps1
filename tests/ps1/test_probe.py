"""The fast terrain probe gives the reference query's distance, angle and attribute on every converted level."""
import glob
import os
import subprocess
import tempfile
import unittest

from reglib import reg

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class ProbeTest(unittest.TestCase):
    @reg(41, "falls through the floor")
    def test_same_as_reference(self):
        levels = sorted(glob.glob(os.path.join(ROOT, "build/dreamcast/stages/z*/level.bin")))
        if not levels:
            self.skipTest("no converted levels (build/dreamcast/stages)")
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "probe_check")
            player = os.path.join(ROOT, "dreamcast/game/player")
            subprocess.run(["cc", "-std=gnu99", "-O2", "-fwrapv", "-I" + player, "-o", exe,
                            os.path.join(ROOT, "tests/ps1/probe_check.c"), os.path.join(player, "dcp_probe.c")], check=True)
            out = subprocess.run([exe] + levels, capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout)


if __name__ == "__main__":
    unittest.main()

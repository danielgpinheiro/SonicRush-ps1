"""Level 1: the test tools themselves. A check that could not run, or that finds old results, must never pass (REG-127)."""
import contextlib
import io
import subprocess
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock

from reglib import ROOT, known_failure, reg

sys.path[:0] = [str(ROOT / "tests/ps1/emu"), str(ROOT / "tools/ps1")]
import emulib  # noqa: E402
import regress  # noqa: E402

ON_OLD = "a check passes on old results, or without running"


class Runner(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.out = Path(self.tmp.name)

    @reg(127, ON_OLD)
    def test_REG_127_no_emulator_is_not_a_pass(self):
        with mock.patch.object(emulib, "HOST", self.out / "none"), mock.patch.dict("os.environ", REGRESS_STRICT=""):
            with self.assertRaisesRegex(unittest.SkipTest, "NOT RUN"):
                emulib.tools()
        with mock.patch.object(emulib, "HOST", self.out / "none"), mock.patch.dict("os.environ", REGRESS_STRICT="1"):
            with self.assertRaisesRegex(AssertionError, "not run"):
                emulib.tools()

    def scenario(self, name, host):
        """a scenario with a stand-in for the emulator"""
        img = self.out / "game.bin"
        img.write_bytes(b"\0" * 4096)
        with mock.patch.object(emulib, "OUT", self.out), mock.patch.object(emulib, "disc", lambda: (img, 24)), \
                mock.patch.object(emulib, "busy", lambda: None), mock.patch.object(emulib, "address", lambda *a: (0x80010000, 4)), \
                mock.patch.object(emulib, "HOST", host):
            return emulib.scenario.__wrapped__(name, "card=0", 60)

    @reg(127, ON_OLD)
    def test_REG_127_old_results_are_deleted(self):
        old = self.out / "one/game"
        old.mkdir(parents=True)
        (old / "ram.bin").write_bytes(b"\1" * (2 << 20))
        (self.out / "one/run.log").write_text("I/TTY: SRUSH boot: pass 0000007f fail 00000000\n")
        r = self.scenario("one", "/usr/bin/true")           # an emulator that does nothing
        self.assertEqual((r.ram, r.log), (b"", []), "the last run's files are still there")
        with self.assertRaises(AssertionError):
            emulib.Case().ran(r)

    @reg(154, "a message inside the debug build's performance line is lost")
    def test_REG_154_cut_performance_line(self):
        old = self.out / "cut"
        old.mkdir()
        (old / "run.log").write_text("".join(f"[ 1.0] I/TTY: {l}\n" for l in (
            "PSYQo Application", "[PERF] t=1 fps=60/60 stackfree=5240B overlay_lines=4/8/5/1",
            "[PERF] t=2 fps=60/60 SRUSH core: z12/son bound", "SRUSH after")))
        r = emulib.Run("cut", old, [], 60, 0)
        self.assertEqual(r.log, ["PSYQo Application", "SRUSH core: z12/son bound", "SRUSH after"])
        self.assertEqual(len(r.perf), 1, "a line that was cut has no full set of numbers")

    @reg(127, ON_OLD)
    def test_REG_127_a_busy_emulator_is_not_a_pass(self):
        with mock.patch.object(emulib, "disc", lambda: (self.out, 0)), mock.patch.object(emulib, "busy", lambda: "DuckStation"), \
                mock.patch.dict("os.environ", REGRESS_STRICT="", REGRESS_WAIT="0"):
            with self.assertRaisesRegex(unittest.SkipTest, "NOT RUN: DuckStation"):
                emulib.scenario.__wrapped__("two", "", 60)

    @reg(170, "a second program changes the disc under the first one's runs: the numbers of one scene under the names of others")
    def test_REG_170_one_program_at_a_time(self):
        debug, out = self.out / "debug", self.out / "out"
        debug.mkdir()
        out.mkdir()
        (debug / "game.bin").write_bytes(b"\0" * 24 + emulib.MARK + b"#" * 2000)
        (debug / "game.cue").write_text("new")
        (out / "game.bin").write_bytes(b"the first program's disc")
        code = "import fcntl, sys; f = open(sys.argv[1], 'w'); fcntl.flock(f, fcntl.LOCK_EX); print('held', flush=True); sys.stdin.read()"
        first = subprocess.Popen([sys.executable, "-c", code, out / "in_use"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.addCleanup(first.communicate)
        self.assertEqual(first.stdout.readline(), "held\n")
        clear = lambda: (emulib.own_folder.cache_clear(), emulib.disc.cache_clear())
        old = emulib.own_folder.cache_info().currsize and emulib.own_folder()
        self.assertFalse(old, "this process runs scenarios already")
        self.addCleanup(clear)
        with mock.patch.object(emulib, "OUT", out), mock.patch.object(emulib, "DEBUG", debug), mock.patch.object(emulib, "tools", lambda: None), \
                mock.patch.dict("os.environ", REGRESS_STRICT="", REGRESS_WAIT="0", REGRESS_NO_BUILD="1"):
            with self.assertRaisesRegex(unittest.SkipTest, "NOT RUN: another program uses"):
                emulib.disc()
            self.assertEqual((out / "game.bin").read_bytes(), b"the first program's disc")
            first.communicate()                             # it ends: the folder is free
            self.assertEqual(emulib.disc()[1], 24)
            self.assertEqual((out / "game.cue").read_text(), "new")
            emulib.own_folder().close()

    def finish(self, *states, strict=False):
        with contextlib.redirect_stdout(io.StringIO()) as o:
            code = regress.finish(Namespace(tier="fast", strict=strict, json=""), [{"test": "t", "state": s, "why": "x", "s": 0} for s in states], 0)
        return code, o.getvalue()

    @reg(127, ON_OLD)
    def test_REG_127_exit_codes(self):
        self.assertEqual(self.finish("PASS", "KNOWN")[0], 0)
        self.assertEqual(self.finish("PASS", "FAIL")[0], 1)
        self.assertEqual(self.finish("PASS", "ERROR")[0], 1)
        self.assertEqual(self.finish()[0], 1, "nothing ran")
        code, out = self.finish("PASS", "NOT RUN")
        self.assertIn("1 NOT RUN", out)
        self.assertEqual((code, self.finish("NOT RUN", strict=True)[0]), (0, 1))

    @reg(127, "a test that dies is not reported")
    def test_REG_127_a_lost_test_is_an_error(self):
        rows = regress.run_group(["test_reg_runner.NoSuchClass.test_nothing"])
        self.assertTrue(rows and all(r["state"] == "ERROR" for r in rows), rows)

    @reg(127, "an open bug that was fixed goes unnoticed")
    def test_REG_127_known_failures(self):
        with self.assertRaisesRegex(unittest.SkipTest, "KNOWN FAILURE REG-999"):
            known_failure(999, "x")(lambda self: self.fail("still there"))(self)
        with self.assertRaisesRegex(AssertionError, "REG-999 passes now"):
            known_failure(999, "x")(lambda self: None)(self)


if __name__ == "__main__":
    unittest.main()

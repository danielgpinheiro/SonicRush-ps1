"""Regression tests, level 1: the sources, the linked program and the disc of the full release build."""
import collections
import struct
import subprocess
import unittest

from reglib import (DEBUG, RELEASE, ROOT, SLOT, code, func, known_failure, need, ps1_sources, re, reg, release, slot,
                    symbols, text, tool)

KIB = 1024


def iso(image):
    """[(path, is_dir, first sector, size, date bytes)] and the root directory's size"""
    with open(image, "rb") as f:
        def sectors(lba, n):
            out = b""
            for i in range((n + 2047) // 2048):
                f.seek((lba + i) * 2352 + 24)
                out += f.read(2048)
            return out
        pvd = sectors(16, 2048)
        out = []

        def walk(lba, size, path):
            b, o = sectors(lba, size), 0
            while o < len(b):
                if not b[o]:
                    o = (o // 2048 + 1) * 2048
                    continue
                name = b[o + 33:o + 33 + b[o + 32]]
                at, n = struct.unpack_from("<I", b, o + 2)[0], struct.unpack_from("<I", b, o + 10)[0]
                if name not in (b"\0", b"\1"):
                    full, is_dir = path + name.decode().split(";")[0], bool(b[o + 25] & 2)
                    out.append((full, is_dir, at, n, b[o + 18:o + 25]))
                    if is_dir:
                        walk(at, n, full + "/")
                o += b[o]
        root = struct.unpack_from("<I", pvd, 166)[0]
        walk(struct.unpack_from("<I", pvd, 158)[0], root, "")
    return out, root


class Program(unittest.TestCase):
    """the linked ELF"""

    @reg(10, "the program or an overlay runs into the next memory area")
    def test_REG_010_memory_margins(self):
        # smallest room left, in bytes, under the region the stage renderer and the boss runtime share
        floors = {"release": (RELEASE, 14 * KIB), "debug": (DEBUG, 1 * KIB)}
        for name, (d, floor) in floors.items():
            s = symbols(need(d / "srush.elf", f"tools/ps1/mkdisc.sh {d.name}"))
            left = s["__sru_low_slot"][0][0] - s["__bss_end"][0][0]
            self.assertGreaterEqual(left, floor, f"{name}: {left} B left between .bss and the overlay slot")
            for sym, budget, room in (("menusovl", 256, 8), ("cutsceneovl", 256 - 34, 4), ("specialovl", 256 - 34, 8),
                                      ("zonesovl", 148, 0), ("bossfovl", 256, 32), ("bossexovl", 256, 32)):
                left = budget * KIB - (s[f"__sru_{sym}_end"][0][0] - SLOT)
                self.assertGreaterEqual(left, room * KIB, f"{name}: {left} B left in the budget of {sym}")

    @reg(6, "a 3D cutscene has no room beside its overlay")
    def test_REG_006_boss_work_block_fits(self):
        src = text("ps1/render/boss_ps1.cpp")
        self.assertIn("struct BossPs1Work", src)
        ld = text("ps1/heapcap.ld")
        for o in ("cutsceneovl", "specialovl"):
            self.assertRegex(ld, rf"ASSERT\(__sru_{o}_end \+ 2K \+ 32K <= __sru_overlay_slot \+ 256K")

    @reg(9, "story lost after a stage")
    def test_REG_009_story_state_outside_overlays(self):
        s = symbols(release("srush.elf"))
        for name in ("gGameState", "g_save_image"):
            self.assertIn(name, s)
            for addr, size in s[name]:
                self.assertFalse(slot(addr), f"{name} is at {addr:08x}, inside the overlay slot")

    @reg(11, "resident code calls into an overlay that may not be loaded")
    def test_REG_011_reviewed_overlay_calls(self):
        r = subprocess.run(["python3", ROOT / "tools/ps1/ovlgraph.py", release("srush.elf"), "--check", "-v"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout)
        got = set(re.search(r"entry points: (.*)", r.stdout).group(1).split(", "))
        ok = set(text("tests/ps1/data/overlay_calls.txt").split())
        self.assertEqual(sorted(got - ok), [], "new calls: check that each runs only while its overlay is loaded, then add "
                                               "it to tests/ps1/data/overlay_calls.txt")

    @reg(144, "the 3D objects of zones 2 to 6 are not drawn")
    def test_REG_144_overlay_parts_keep_their_strings(self):
        """ZONES.OVL: the battle part is read only for a race, and a race elsewhere takes the parts of zones 4 to 7"""
        parts = (("start", "zone45", "gmk_wheel gmk_hand gmk_table"), ("zone45", "zone67", "gmk_slide gmk_crane"),
                 ("zone67", "end", "gmk_glider"))
        for d, how in ((RELEASE, "playmenu"), (DEBUG, "playmenudbg")):
            s = symbols(need(d / "srush.elf", f"tools/ps1/mkdisc.sh {how}"))
            at = {n: s["__sru_zonesovl_start" if n == "start" else f"__sru_zo_{n}"][0][0] - SLOT for n in ("start", "zone45", "zone67", "end")}
            ovl = need(d / "iso/ZONES.OVL", f"tools/ps1/mkdisc.sh {how}").read_bytes()
            for a, b, names in parts:
                for n in names.split():
                    where = ovl.find(f"mod__{n}__{n}\0".encode())
                    self.assertTrue(at[a] <= where < at[b], f"{how}: the name of {n} is at {where:x}, outside its part {at[a]:x}..{at[b]:x}")

    @reg(124, "floating point in console code")
    def test_REG_124_no_floating_point(self):
        elf = release("srush.elf")
        soft = [n for n in symbols(elf) if re.match(r"__(add|sub|mul|div|neg|cmp|fix|float|extend|trunc|eq|ne|lt|le|gt|ge|"
                                                    r"unord)\w*[sd]f\w*$", n)]
        self.assertEqual(soft, [], "soft-float helpers are linked")
        cop1 = re.findall(r"\t(?:[lsm][wtfd]c1|c[tf]c1|bc1[tf]l?|(?:add|sub|mul|div|abs|neg|mov|sqrt|cvt\.\w|trunc\.w|"
                          r"round\.w|c\.\w+)\.[sdw])\t.*", tool("objdump", "-d", elf))
        self.assertEqual(cop1[:3], [], f"{len(cop1)} FPU instructions")

    @reg(125, "a release without the game in it")
    def test_REG_125_release_holds_the_game(self):
        s = symbols(release("srush.elf"))
        for name in ("objects_update", "dcp_act_jump", "boss_init", "cutscene_start", "ui_draw_tr", "sr::vsPs1Tick",
                     "sr::pm1PlayerDraw", "sr::stageDraw"):
            self.assertTrue(any(n == name or n.startswith(name + "(") for n in s), f"{name} is not in the program")

    @reg(106, "a recorded script plays instead of the pad")
    def test_REG_106_no_input_script_in_release(self):
        exe = release("srush.ps-exe").read_bytes()
        self.assertNotIn(b"SRDEBUG.TXT", exe, "the release reads the debug switches")
        h = text("build/ps1/playmenu/srbuild.h")
        for flag in ("SR_TEST", "SR_DEBUG_OVERLAY", "SR_PERF"):
            self.assertNotRegex(h, rf"(?m)^#define {flag} [1-9]", "a test switch is on in the release")

    @reg(126, "the test bench is on screen at start")
    def test_REG_126_no_bench_in_release(self):
        s = symbols(release("srush.elf"))
        bad = [n for n in s if re.search(r"modelBench|stageBench|benchDraw|benchFrame|debugOverlay|sr_dbg", n)]
        self.assertEqual(bad, [])

    @reg(50, "title card and results without background")
    def test_REG_050_draw_functions_are_real(self):
        s = symbols(release("srush.elf"))
        for name, least in (("ps1_ui_res_upload", 100), ("uiBgLoad", 300), ("sr::pm1PlayerDrawTitleCard", 800),
                            ("sr::pm1PlayerDrawResults", 300)):
            size = max((z for n, v in s.items() if n.split("(")[0] == name for _a, z in v), default=0)
            self.assertGreaterEqual(size, least, f"{name} is {size} B: an empty stub?")

    @reg(80, "bosses do not blink, parts without their colours")
    def test_REG_080_palette_functions_are_real(self):
        s = symbols(release("srush.elf"))
        for name in ("boss_model_set_colors", "boss_ps1_set_palette"):
            self.assertGreaterEqual(max((z for _a, z in s.get(name, [])), default=0), 200, f"{name}: an empty stub?")


class Sources(unittest.TestCase):
    """patterns that caused a bug before"""

    @reg(19, "checkerboard holes: a table kept in the scratchpad that the limb code overwrites")
    def test_REG_019_scratchpad_users(self):
        users = {p for p in ps1_sources() if re.search(r"0x1f80(?:0000|_?03|\b)", code(p), re.I)}
        self.assertEqual(users - {"ps1/render/limb_hot.S", "ps1/render/sp_limb.S", "ps1/render/sp3d_ps1.cpp",
                                  "ps1/render/boss_ps1.cpp"}, set(), "a new user of the scratchpad; limb_hot.S owns it")
        # the boss models only read there what srLimbDraw has just written (REG-082)
        body = code("ps1/render/boss_ps1.cpp")
        self.assertEqual([x.strip() for x in re.findall(r".*0x1f80.*", body, re.I)],
                         ["#define SR_LIMB_PAD reinterpret_cast<const uint8_t *>(0x1f800000u)"])
        self.assertEqual(re.findall(r".*SR_LIMB_PAD.*;", body), ["            const uint8_t *r = SR_LIMB_PAD + fe[4 + k] * 8u;"])

    @reg(32, "an upload cuts the drawing list: blank pictures or a freeze")
    def test_REG_032_uploads_go_through_the_chain(self):
        users = {p for p in ps1_sources() if "uploadToVRAM" in code(p)}
        self.assertEqual(users - {"ps1/gpu_chain.cpp", "ps1/demo.cpp", "ps1/pakprobe.cpp"}, set(),
                         "use sr::gpuUploadVram")
        body = func(code("ps1/gpu_chain.cpp"), "void sr::gpuUploadVram(")
        self.assertRegex(body, r"chainWait\(\);[^}]*uploadToVRAM", "gpuUploadVram no longer waits for the list")

    @reg(33, "the video memory load waits for a bit that never comes")
    def test_REG_033_no_command_ready_wait_while_loading(self):
        seen = 0
        for p in ps1_sources(".cpp", ".hh"):
            src = code(p)
            for m in re.finditer(r"0xa0000000u?\)?;", src, re.I):      # GP0(A0h): from here to the last data word
                seen += 1
                body = src[m.end():m.end() + 600]
                loop = re.search(r"for \(.*?\n    \}|for \([^{;]*;[^;]*;[^)]*\)[^{]*?;", body, re.S)
                self.assertNotRegex(loop.group(0) if loop else body, r"<<\s*26|gpuReady|0x04000000", p)
        self.assertGreaterEqual(seen, 2, "no upload loop found: update this test")

    @reg(89, "boot can hang on audio start")
    def test_REG_089_audio_waits_are_bounded(self):
        for p in ps1_sources(".cpp"):
            if not p.startswith("ps1/audio/"):
                continue
            src = code(p)
            for m in re.finditer(r"while \(([^{;]*)\)\s*(?:\{|;)", src):
                cond = m.group(1)
                if re.search(r"Status|Stat\b|Ctrl|STAT|CHCR|demuted|busy|Busy", cond):
                    self.assertRegex(cond.replace("<<", ""), r"<|--|hblSince|timeout", f"{p}: `while ({cond})` has no limit")

    @reg(102, "no voice on results, title card, navigator")
    def test_REG_102_hooks_are_set(self):
        def fields(path, end):
            t = code(path)
            t = t[:t.index(end)]
            return re.findall(r"\(\*(\w+)\)", t[t.rindex("typedef struct"):])
        src = {p: code(p) for p in ps1_sources(".cpp")}
        for path, end, var, unset in (
                ("dreamcast/game/ui/ui.h", "} UiHooks;", "g_ui_hooks", {"stage_new"}),       # g_ui_game.stage_new instead
                ("dreamcast/game/menus/menus.h", "} MenuHooks;", "g_menu_hooks", set()),
                # talk: REG-114. log: test trace. ring_flags, missile: the Dreamcast sets neither
                ("dreamcast/game/boss/boss.h", "} BossHooks;", "g_boss_hooks",
                 {"talk", "log", "ring_flags", "missile"})):
            have = {f for f in fields(path, end) for t in src.values() if re.search(rf"{var}\.{f}\s*=\s*\w", t)}
            self.assertEqual(set(fields(path, end)) - have - unset, set(), f"{var}: never set")

    @reg(114, "boss 7 and the final boss without their talks")
    def test_REG_114_boss_talks(self):
        src = "".join(code(p) for p in ps1_sources(".cpp"))
        self.assertRegex(src, r"g_boss_hooks\.talk\s*=\s*\w", "the final boss's talk is never asked for")
        self.assertRegex(src, r"boss7_set_talk_hook\(\s*\w", "boss 7's talk is never asked for")

    @reg(114, "boss 7 and the final boss without their talks")
    def test_REG_114_talk_part_stands_alone(self):
        """in a fight only the talk's part of CUTSCENE.OVL is read: what it calls behind that part must be guarded"""
        elf = release("srush.elf")
        s = symbols(elf)
        a, b, end = (s[n][0][0] for n in ("__sru_cstalk_bss", "__sru_cstalk_end", "__sru_cutsceneovl_end"))
        self.assertLessEqual(b - SLOT, 128 * KIB, "the talk's part has grown: is there room to keep what it covers?")
        dis = tool("objdump", "-d", "-j", ".cutsceneovl", f"--stop-address={a:#x}", elf)
        out = {m[2] for m in re.finditer(r"\tjal?\t([0-9a-f]{8}) <([^>+]+)", dis) if b <= int(m[1], 16) < end}
        # called only for whole cutscenes: CS_TALK_ONLY in cs_main.c / cs_talk.c, g_srCsTalkOnly in cs_ps1.cpp, scripts
        ok = set(text("tests/ps1/data/talk_calls.txt").split())
        self.assertEqual(sorted(out - ok), [], "new calls out of the talk's part: guard each, then add it to talk_calls.txt")

    @reg(132, "boss 7 without its one-shot effects, the water boss without its spray")
    def test_REG_132_boss_effect_hooks(self):
        src = "".join(code(p) for p in ps1_sources(".cpp"))
        missing = [f for f in ("fx3d", "water_fx") if not re.search(rf"g_boss_hooks\.{f}\s*=\s*\w", src)]
        self.assertEqual(missing, [], "g_boss_hooks fields never set")

    @reg(54, "the navigator's face is never drawn")
    def test_REG_054_navigator_face(self):
        self.assertNotRegex(code("ps1/render/ps1_spr.cpp"), r"UI_TEX_FACE[^;{]*\)\s*continue;", "the face quad is skipped")

    @reg(128, "PCSX-Redux crashes again and again on a malformed capture list")
    def test_REG_128_bad_capture_list_is_refused(self):
        for bad in ("10,,20", ",10", "10,", "10;20", "abc"):
            r = subprocess.run([ROOT / "tools/ps1/headless.sh", "--no-build", "--kind", "test", "--frames", "1",
                                "--capture", bad], capture_output=True, text=True)
            self.assertEqual(r.returncode, 4, f"{bad!r}: {r.stderr or r.stdout}")
            self.assertIn("bad --capture", r.stderr)

    @reg(129, "the assembly path is never compared with the C path")
    def test_REG_129_limb_switch_reaches_the_build(self):
        self.assertIn('LIMB_ASM="${LIMB_ASM:-1}"', text("tools/ps1/mkdisc.sh"))
        self.assertRegex(text("ps1/Makefile") + text("ps1/build.mk"), r"SR_LIMB_ASM|LIMB_ASM")
        self.assertRegex(code("ps1/render/pm1.cpp"), r"#if.*LIMB_ASM")


    @reg(177, "the first disc of a new clone has no Special Stage sounds")
    def test_REG_177_banks_made_before_the_list(self):
        src = text("tools/ps1/mkdisc.sh")
        self.assertIn("for SRB in build/ps1/audio/srb/*.SRB", src, "the banks are listed in another way: update this test")
        before = src[:src.index("for SRB in build/ps1/audio/srb/*.SRB")]
        for maker in ("pack_menus.py", "sp_bank.py"):
            self.assertIn(f"python3 -I tools/ps1/{maker}", before, f"{maker} makes its banks after the disc's list is written")

    @reg(178, "a disc keeps old boss, cutscene and Special Stage files after their converter has changed")
    def test_REG_178_packs_follow_their_converter(self):
        src = text("tools/ps1/mkdisc.sh")
        makers = [ln.strip() for ln in src.splitlines() if re.search(r"python3 -I tools/ps1/pack_(boss|cs3d|special|vsroute)\.py", ln)
                  and "--tag" not in ln and "B1.PAK" not in ln]
        self.assertGreaterEqual(len(makers), 5)
        self.assertEqual([ln for ln in makers if not ln.startswith("fresh ")], [], "made only when the file is missing")

    @reg(180, "a bad sector at the start of the program ends it: the SDK's reader does not try again")
    def test_REG_180_one_reader(self):
        s = symbols(release("srush.elf"))
        self.assertEqual([n for n in s if "ISO9660Parser" in n], [], "the SDK's directory search is in the program")
        self.assertEqual([p.name for p in ps1_sources(".cpp") if re.search(r"\breadSectors(Blocking)?\(", text(p))], [],
                         "read with the SDK's reader")

    @reg(169, "an assembly file is not built again when the file it includes has changed")
    def test_REG_169_included_assembly(self):
        rules = text("ps1/build.mk")
        pairs = [(p, inc) for p in ps1_sources(".S") for inc in re.findall(r'^\s*(?:#|\.)include\s+"([^"]+)"', text(p), re.M)]
        self.assertTrue(pairs, "no assembly file includes another: is limb_win.S gone?")
        for p, inc in pairs:
            made = str(p).split("ps1/", 1)[1][:-2] + ".o"
            self.assertRegex(rules, rf"(?m)^{re.escape(made)}:.*/{re.escape(inc)}(\s|$)", f"{made} does not depend on {inc}")


class Disc(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files, cls.root = iso(release("game.bin"))
        cls.names = {f[0].split("/")[-1] for f in cls.files if not f[1]}

    @reg(93, "the console cannot find a file")
    def test_REG_093_tables(self):
        self.assertLessEqual(self.root, 2048, "the root folder needs a second sector: the console's BIOS may not read it")
        for f in ("SYSTEM.CNF", "SRUSH.EXE", "FILES.TBL"):
            self.assertIn(f, {x[0] for x in self.files}, "not in the root folder")
        self.assertLessEqual(16 + 12 * len(self.names), 16384, "FILES.TBL is full")
        tbl = self.table()
        self.assertEqual(len(tbl), len(self.names))
        by_lba = {f[2]: f for f in self.files if not f[1]}
        for lba, size in tbl:
            self.assertIn(lba, by_lba)
            self.assertEqual(by_lba[lba][3] if not by_lba[lba][0].endswith(".XA") else size, size, by_lba[lba][0])

    def table(self):
        b = release("iso/FILES.TBL").read_bytes()
        self.assertEqual(b[:4], b"SRFT")
        return [struct.unpack_from("<II", b, 20 + 12 * i) for i in range(struct.unpack_from("<I", b, 4)[0])]

    @reg(111, "the program asks for a file that is not on the disc")
    def test_REG_111_named_files_exist(self):
        optional = {"SRDEBUG.TXT", "SYS_A05.SRB", "LSSPR.PAK", "BAC.PAK", "BENCH.PAK", "Z11_0.RTP", "POSES.BIN",     # test builds, fallbacks
                    "Z1S.SRB", "Z2B.SRB", "ZE.SRB"}                                                   # name tails (Z_ + ...)
        asked = set()
        for p in ps1_sources(".cpp", ".c"):
            asked |= set(re.findall(r'"([A-Z0-9_]+\.(?:PAK|OVL|SRB|BIN|TBL|TXT|RTP|KEY))"', code(p)))
        self.assertGreater(len(asked), 60)
        self.assertEqual(sorted(asked - self.names - optional), [])
        want = [f"Z{z}{a}.PAK" for z in "1234567" for a in "123"] + ["Z81.PAK", "Z82.PAK", "ZF3.PAK", "BEX.PAK"]
        want += [f"Z{z}{k}.PAK" for z in "1234567" for k in ("SPR", "GMK")] + [f"V{z}SPR.PAK" for z in "1234567"]
        want += [f"MUSIC{n:02d}.XA" for n in range(1, 13)]
        self.assertEqual(sorted(set(want) - self.names), [])

    @reg(125, "a release without all its files")
    def test_REG_125_file_count(self):
        kinds = collections.Counter(n.rsplit(".", 1)[-1] for n in self.names)
        for ext, least in (("PAK", 60), ("OVL", 13), ("SRB", 45), ("XA", 12)):
            self.assertGreaterEqual(kinds[ext], least, f"only {kinds[ext]} {ext} files")
        self.assertNotIn("SRDEBUG.TXT", self.names)

    @reg(173, "a load crosses the music on the disc, 40 vblanks each way")
    def test_REG_173_music_last(self):
        data = {f[0].split("/")[-1]: f[2] for f in self.files if not f[1] and "DATA/" in f[0]}
        music = min(lba for n, lba in data.items() if n.endswith(".XA"))
        self.assertEqual([n for n, lba in data.items() if lba > music and not n.endswith(".XA")], [], "read by loads, behind the music")

    @reg(131, "two builds of one source give different discs")
    def test_REG_131_file_dates(self):
        self.assertEqual({f[4] for f in self.files if not f[1]}, {bytes([126, 11, 30, 0, 0, 0, 36])})

    @reg(131, "the DATA folder carries the time of the build")
    def test_REG_131_folder_date(self):
        self.assertEqual({f[4] for f in self.files if f[1]}, {bytes([126, 11, 30, 0, 0, 0, 36])})


if __name__ == "__main__":
    unittest.main()

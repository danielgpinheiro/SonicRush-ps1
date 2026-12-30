"""Level 4: the order of events in the story, cutscenes, races, Special Stages, items, CD faults and sound."""
import os
import struct
import subprocess
import unittest

import emulib as emu
from emulib import Case, ROOT, differ, scenario, share, tap
from test_emu_stages import special_route
from reglib import reg


def main_menu():
    return scenario("sound_menu", "card=0", 6800, tap(2100, "Start") + tap(2400, "Start") + tap(2700, "Start"), audio=True)


def story():
    """Blaze's story; Sonic's is test_REG_137"""
    return scenario("story", "story=0,0,1 card=0 autoclear=200 autopress=40", 20000)


def boss7():
    return scenario("boss7", "story=6,2,0 card=0 autopress=40", 11000, watch="s_bossStarted")


def attract():
    return scenario("demo_release", "", 14000, tap(1300, "Cross"), release=True)


def YELLOW(r, g, b):
    return r > 200 and g > 200 and b < 80


def map_menus():
    """character select (Sonic, Blaze, Extra, Blaze), Blaze's map, its pause menu, the act select of zone 1, back to the map.
    The logo and the title go by in a known time: the pictures and the sound are looked at by frame"""
    # (the counters go when the menus see L2 + R2: held long, for no button is read during a load)
    keys = tap(1500, "L2", 250) + tap(1500, "R2", 250) + tap(1850, "Start") + tap(2550, "Cross") + tap(3100, "Right") + tap(3400, "Right")
    keys += tap(3700, "Left") + tap(4000, "Cross") + tap(5000, "Start") + tap(5300, "Circle") + tap(5500, "Cross") + tap(6900, "Circle")
    return scenario("map_menus", "card=0 unlock=1", 7600, keys, every=20, audio=True)


def loudness(r, first, last):
    """[(frame, loudness of the quarter second there)]"""
    return [(i * 15, v) for i, v in enumerate(r.sound()) if first <= i * 15 <= last]


class Story(Case):
    @reg(112, "the story does not go act 1, act 2, boss, map")
    def test_REG_112_zone_one(self):
        r = self.ran(story())
        lost = r.order(r"z11/blz bound", r"stage exit 1 -> 0 boss 0", r"z12/blz bound", r"stage exit 1 -> 0 boss 0",
                       r"SRUSH cutscene: 5/0 zone 0 ready", r"SRUSH cutscene: end", r"z13/blz bound", r"stage exit 1 -> 0 boss 1",
                       r"SRUSH cutscene: 5/1 zone 0 ready", r"SRUSH cutscene: end", r"menus: ready! .*scene=ZoneMap")
        self.assertIsNone(lost, "this event did not come in its turn")

    @reg(137, "the zone map freezes after the first boss (Sonic): the navigator's face is copied to address 0")
    def test_REG_137_zone_map_freeze(self):
        r = self.ran(scenario("story_sonic", "story=0,2,0 card=0 autoclear=200 autopress=40", 20000))
        self.assertNotEqual(r.ram[:12], bytes(12), "the console's memory at address 0 (exception and kernel tables) is wiped")
        lost = r.order(r"SRUSH cutscene: 5/1 zone 0 ready", r"menus: ready! .*scene=ZoneMap", r"SRUSH core: z\d\d/son bound",
                       r"menus: ready! .*scene=ZoneMap")
        self.assertIsNone(lost, "boss, map, an act chosen on it, the map again: this did not come")

    @reg(168, "the final boss crashes with Blaze: no memory left after her story scene")
    def test_REG_168_final_boss_blaze(self):
        r = self.ran(scenario("final_blaze", "story=7,2,1 card=0 autopress=40", 5400))
        self.assertTrue(r.has("zf3/blz bound"), "the fight does not start in this run")
        self.assertEqual(r.find(r"SRUSH .*no room.*"), [])
        self.assertEqual(r.word("g_srHeapSpillFails"), 0, "a request for memory was refused")

    @reg(138, "Pause, Restart: the act runs but the screen stays black")
    def test_REG_138_restart(self):
        r = self.ran(scenario("restart", "story=0,0,0 card=0", 3600, tap(2000, "Start") + tap(2100, "Down") + tap(2200, "Cross"),
                              every=100))
        before, after = r.shots(1900, 1900)[0][1], r.shots(3600)[0][1]
        lit = [share(p, (0, 60, 200, 240), lambda *q: max(q) > 40) for p in (before, after)]
        if lit[0] < .9:
            raise RuntimeError("the act is not visible before the pause")
        self.assertGreater(lit[1], .9, "share of the picture that is not black, 20 seconds after Restart")
        self.assertEqual(len(r.find(r"SRUSH core: z11/son bound")), 2, "the act is loaded again, once")
        self.assertEqual(r.word("g_srHeapSpillFails"), 0, "a request for memory was refused")

    @reg(31, "freeze in the transform, or just after the boss loads (shows only on DuckStation)")
    def test_REG_031_008_transform_then_boss(self):
        r = self.ran(boss7())
        self.assertIsNone(r.order("SRUSH cutscene: 5/0 zone 6 ready", "SRUSH cutscene: end", r"calling boss_init\(20\)",
                                  r"z73/son bound"))
        ticks = [v for f, v in r.at("g_srCoreTick")]
        self.assertGreater(max(ticks), 1200, "the fight does not run")

    @reg(8, "a trap in the transform")
    def test_REG_008_transform(self):
        for c in (0, 1):
            r = self.ran(scenario(f"transform{c}", f"cutscene=4,{c},{c} card=0", 3000))
            self.assertIsNone(r.order(rf"cs: transform {c} mode", rf"cs: transform {c} end frames", "SRUSH cutscene: end"))
            self.assertGreater(int(r.find(r"3D models drawn (\d+)")[0].group(1)), 1000, "the models are not drawn")

    @reg(7, "crash or freeze in the second 3D scene of a conversation")
    def test_REG_007_two_3d_scenes(self):
        r = self.ran(boss7())
        packs = {m.group(1) for m in r.find(r"3D pack (\w+\.PAK)")}
        self.assertGreater(len(packs), 1, f"this route no longer has two 3D scenes: {packs}")
        self.assertTrue(r.has("boss_init -> 0"))

    @reg(5, "the extra ending runs out of memory: its staff roll has no pictures")
    def test_REG_005_113_endings(self):
        for name, key, frames in (("ending0", "cutscene=6,0,0", 20000), ("ending1", "cutscene=6,0,1", 20000),
                                  ("extra_ending", "cutscene=7,0,0", 40000)):
            with self.subTest(name):
                r = self.ran(scenario(name, key + " card=0 autopress=60", frames))
                self.assertIsNone(r.order(r"cs: staffroll \d start", "cs: staffroll credit 1", "SRUSH cutscene: end", "SRUSH menus: ready"))
                f = r.find(r"heap peak \d+ KiB fails (\d+), VRAM fails (\d+) CLUT fails (\d+)")
                self.assertTrue(f, "no report line")
                self.assertEqual({m.groups() for m in f}, {("0", "0", "0")}, "refused memory (heap, picture, palette)")

    @reg(90, "long loads and silence around dialogues")
    def test_REG_090_dialogue_loads(self):
        r = self.ran(scenario("talk1", "cutscene=1,1,0 card=0 autopress=60", 3500, watch="g_srCdReads"))
        load = int(r.find(r"SRUSH cutscene: 1/1 .* load (\d+) vblanks")[0].group(1))
        self.assertLessEqual(load, 75, "vblanks to load a dialogue (59 on 2026-12-29)")
        pages = [i for i, l in enumerate(r.log) if l.startswith("cs: talk 1 page")]
        self.assertGreater(len(pages), 4)
        r3 = self.ran(scenario("pdemo1", "cutscene=3,1,0 card=0 autopress=60", 4000))
        self.assertLessEqual(int(r3.find(r"SRUSH cutscene: 3/1 .* load (\d+) vblanks")[0].group(1)), 75)

    def extra_fight(self):
        press = "".join(tap(f, "Cross") for f in range(900, 2100, 40))
        return self.ran(scenario("extra_pause", "story=8,2,0 card=0", 4600, press + tap(3000, "Start") + tap(3600, "Start"),
                                 watch="s_exPauseOpen", every=60))

    @reg(179, "a console loses words of the drawing list: broken picture, then the game stops (no emulator shows it)")
    def test_REG_179_extra_boss_packets(self):
        r = self.extra_fight()
        self.assertFalse(r.has("SRUSH chain check: a packet of"), "a packet too long, at some time")
        self.assertLessEqual(max(emu.longest_packet(r, k) for k in (0, 1)), 16, "words in one packet")

    @reg(166, "extra boss: dark bands instead of the sky")
    def test_REG_166_extra_boss_sky(self):
        p = dict(self.extra_fight().shots())
        for f in (2820, 4200):          # the middle of the sky is bright in all its palettes; its colours are many
            box = (60, 60, 200, 200)
            bright = share(p[f], box, lambda r, g, b: r > 180)
            self.assertGreater(bright, 0.5, f"picture {f}: no sky behind the fight")
            seen = p[f].crop(box).tobytes()
            self.assertGreater(len({seen[i:i + 3] for i in range(0, len(seen), 3)}), 60, f"picture {f}: a sky of flat bands")
        self.assertGreater(differ(p[2820], p[2940], (0, 60, 200, 240)), 10000, "the sky does not move")

    @reg(166, "extra boss: no VS panel at the start of the round")
    def test_REG_166_extra_boss_vs(self):
        p = dict(self.extra_fight().shots())
        red = lambda r, g, b: r > 190 and g < 60 and b < 60
        letters = lambda r, g, b: r > 180 and g > 100 and b < 60
        # Eggman's half of the panel, left of his portrait, and the "VS" beside it, in one picture before the fight's third second
        seen = [f for f in p if f < 2820 and share(p[f], (84, 76, 150, 93), red) > 0.8 and share(p[f], (146, 62, 172, 83), letters) > 0.15]
        self.assertTrue(seen, "no VS panel with its letters")
        self.assertLess(share(p[2820], (84, 76, 150, 93), red), 0.1, "the VS panel stays")

    @reg(115, "extra boss: pause freezes the game")
    def test_REG_115_extra_boss_pause(self):
        r = self.extra_fight()
        self.assertTrue(r.has("Extra Boss .* ready"))
        is_open = lambda a, b: {v & 1 for f, v in r.at("s_exPauseOpen") if a < f < b}
        self.assertEqual((is_open(2400, 2990), is_open(3080, 3590), is_open(3700, 4600)), ({0}, {1}, {0}), "the pause menu is open")
        p, box = dict(r.shots()), (0, 60, 200, 240)
        self.assertGreater(differ(p[2820], p[2940], box), 1000, "the fight does not run before the pause")
        self.assertLess(differ(p[3240], p[3480], box), 100, "Start does not stop the fight")
        self.assertGreater(differ(p[4200], p[4560], box), 1000, "the fight does not go on after the pause")


class Demos(Case):
    def demos(self, r):
        self.ran(r)
        stages = [m.group(1) for m in r.find(r"SRUSH core: (z\w\d/\w+) bound")]
        self.assertGreaterEqual(len(stages), 3, f"attract demos seen: {stages}")
        self.assertEqual(len(set(stages[:3])), 3, f"the same demo again: {stages}")

    @reg(109, "the attract demos do not play")
    def test_REG_109_release_demos(self):
        self.demos(attract())

    @reg(134, "debug build: the attract demos do not play (no memory for their 2 KiB table)")
    def test_REG_134_debug_demos(self):
        self.demos(scenario("demo_debug", "card=0", 14000))

    @reg(172, "no room for an attract demo's table or keys while the menus run")
    def test_REG_172_demo_room(self):
        for r in (attract(), scenario("demo_debug", "card=0", 14000)):
            self.demos(r)
            self.assertFalse(r.find(r"demo: .*missing"), "a demo's file was not read")


class Races(Case):
    def race(self, z, a, **k):
        return scenario(f"vs_{z}{a}", f"vs={z},{a},{z & 1},{1 - (z & 1)},1 card=0", 4500, "1200:Right:1")

    @reg(13, "a battle without room for its objects")
    def test_REG_013_all_races(self):
        for z in range(7):
            for a in (0, 1):
                if (z, a) == (5, 0) or not emu.chosen(f"z{z + 1}{a + 1}"):
                    continue
                with self.subTest(f"race z{z + 1}{a + 1}"):
                    r = self.ran(self.race(z, a))
                    self.assertTrue(r.has(rf"SRUSH core: z{z + 1}{a + 1}/\w+ bound .* mod=1 obj=1 ui=1 aud=1"))
                    self.assertTrue(r.has("SRUSH vs: CPU on its line"), "the rival has no path")
                    self.assertEqual(r.word("g_srChainOverflows"), 0, "packets were dropped")

    @reg(14, "a race or act without a real reserve of memory")
    def test_REG_014_races(self):
        """everything a race needs is taken while it loads: what is free then stays free, and nothing was refused"""
        for z in range(7):
            for a in (0, 1):
                if not emu.chosen(f"z{z + 1}{a + 1}"):
                    continue
                with self.subTest(f"race z{z + 1}{a + 1}"):
                    r = self.race(z, a)
                    used = [p["peak"] for p in r.perf if p["pack"]]
                    self.assertGreater(len(used), 30)
                    self.assertLessEqual(used[-1] - used[2], 1, "KiB more than after loading")
                    self.assertGreaterEqual(2048 - used[-1], 16, "free KiB (debug build)")
                    self.assertEqual(r.word("g_srHeapSpillFails"), 0, "requests refused")

    @reg(136, "debug build: no room for the rival's path in Altitude Limit 1")
    def test_REG_136_altitude_limit_path(self):
        r = self.race(5, 0)
        self.assertTrue(r.has("SRUSH vs: race z61"), "no race")
        self.assertTrue(r.has("SRUSH vs: CPU on its line"), "the rival drives by sight")

    @reg(122, "Battle Play is slower than the baseline")
    def test_REG_122_speed(self):
        for z in range(7):
            for a in (0, 1):
                if not emu.chosen(f"z{z + 1}{a + 1}"):
                    continue
                with self.subTest(f"race z{z + 1}{a + 1}"):
                    r = self.race(z, a)
                    t0 = next(f for f, v in r.at("g_srCoreTick") if v) + 240
                    p = [struct.unpack_from("<I", b)[0] for f, b in r.samples["g_srPerf"] if f >= t0]
                    n = [b - a for a, b in zip(p, p[1:])]
                    emu.baseline(self, f"race z{z + 1}{a + 1}", {"pictures_a_second": round(sum(n) / len(n), 1), "worst_second": min(n)},
                                 {"pictures_a_second": ("-", 1.5), "worst_second": ("-", 5)})

    @reg(116, "the rival's race differs from the host simulation (Dead Line: players face left)")
    def test_REG_116_same_as_host(self):
        host = ROOT / "build/dreamcast/vs/test_cpu"
        if not host.exists():
            subprocess.run(["make", "-C", "dreamcast/game/vs", "../../../build/dreamcast/vs/test_cpu"], cwd=ROOT, check=True,
                           capture_output=True)
        logs = []
        for z, a in ((6, 0), (0, 0), (3, 1)):
            self.ran(scenario(f"parity_{z}{a}", f"vs={z},{a},0,1,2 card=0 vslog=60", 5000))
            logs.append(emu.OUT / f"parity_{z}{a}/run.log")
        r = subprocess.run(["python3", "tools/ps1/vs_parity.py", *map(str, logs)], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, (r.stdout + r.stderr)[-600:])


class Special(Case):
    @reg(14, "a Special Stage does not load, is slow, or is not cleared")
    def test_REG_014_special_stages(self):
        for n in range(7):
            with self.subTest(f"special stage {n + 1}"):
                r = self.ran(scenario(f"special_{n}", f"special={n},1 card=0", 6000))
                self.assertTrue(r.has(rf"SRUSH special: stage {n + 1} ready"))
                self.assertGreaterEqual(min(p["fps"] for p in r.perf[4:]), 58, "pictures in the worst second")
                self.assertGreaterEqual(2048 - max(p["peak"] for p in r.perf), 300, "free KiB")

    @reg(171, "a Special Stage that is played falls under 60 pictures a second")
    def test_REG_171_special_stages_played(self):
        import perf_sweep
        worst = {}
        for n in range(7):
            r = self.ran(scenario(f"special_played_{n}", f"special={n},1 card=0", 6000, special_route(), watch="g_srFrameLog",
                                  settings=perf_sweep.SETTINGS))
            seen = {d["words"] for d in perf_sweep.records(r) if d["kind"] == 6}
            if len(seen) < 1000:    # the page of the controls draws some 150 different amounts, a stage that is played 2,400
                raise RuntimeError(f"special stage {n + 1} is not played: {len(seen)} different pictures")
            worst[n + 1] = perf_sweep.row(r, 6, 1)["worst_second"]
        self.assertGreaterEqual(min(worst.values()), 58, f"pictures in the worst second: {worst}")


class Pictures(Case):
    """displayed pictures of two runs that differ in one thing; no stored picture"""
    PLAYER = (125, 75, 195, 145)

    def item(self, k):
        r = self.ran(scenario(f"item{k}", "story=0,0,0 card=0" + (f" item={k},200" if k else ""), 1960, every=10))
        return r

    @reg(44, "a shield is not drawn")
    def test_REG_044_shields(self):
        for k, what in ((6, "barrier"), (7, "magnet shield")):
            with self.subTest(what):
                self.assertTrue(self.item(k).has(f"SRUSH debug: item {k}"))
                a, b = dict(self.item(0).shots(1940)), dict(self.item(k).shots(1940))
                n = max(differ(a[f], b[f], self.PLAYER) for f in a)
                self.assertGreater(n, 400, "changed pixels round the player")

    @reg(46, "invincibility or the infinite boost shows nothing")
    def test_REG_046_colours(self):
        for k, what, least in ((5, "invincibility", 60), (10, "infinite boost", 250)):
            with self.subTest(what):
                got = emu.act_start("story=0,0,0 card=0") + 200      # the item comes at tick 200; its colours go on and off
                a, b = dict(self.item(0).shots(got + 20)), dict(self.item(k).shots(got + 20))
                n = max(differ(a[f], b[f], self.PLAYER) for f in a)
                self.assertGreater(n, least, "changed pixels round the player")

    @reg(51, "no 3D character on the title card or the results")
    def test_REG_051_characters(self):
        card = [self.ran(scenario(f"card{c}", f"story=0,0,{c} card=0", 1500, every=10)) for c in (0, 1)]
        dark = lambda p: share(p, (100, 45, 190, 110), lambda *q: max(q) < 16)      # noqa: E731  (a black figure)
        for r in card:
            lit = [p for f, p in r.shots(1100) if share(p, (0, 15, 100, 100), YELLOW) > .4]      # (a fade is dark too)
            self.assertGreater(max(map(dark, lit)), .4, f"{r.name}: no figure on the title card")
        res = self.ran(scenario("results0", "story=0,0,0 card=0 autoclear=200", 2600, every=20))
        blue = lambda r, g, b: b > 150 and r < 60 and g < 90      # noqa: E731
        self.assertGreater(max(share(p, (130, 50, 319, 150), blue) for f, p in res.shots(2100)), .08, "no Sonic on the results")

    @reg(50, "title card or results without their background")
    def test_REG_050_backgrounds(self):
        r = self.ran(scenario("card0", "story=0,0,0 card=0", 1500, every=10))
        yellow = max(share(p, (0, 15, 100, 100), YELLOW) for f, p in r.shots(1100))
        self.assertGreater(yellow, .4, "title card")
        r = self.ran(scenario("results0", "story=0,0,0 card=0 autoclear=200", 2600, every=20))
        light = max(share(p, (0, 45, 60, 190), lambda r, g, b: min(r, g, b) > 180) for f, p in r.shots(2100))
        self.assertGreater(light, .5, "results")


BLUE = lambda r, g, b: r < 16 and g < 16 and 60 < b < 90      # noqa: E731  (the disc error screen)


class Disc(Case):
    @reg(88, "a lost answer of the CD drive stops the console")
    def test_REG_088_lost_answer(self):
        for n in (3, 5, 20):
            with self.subTest(f"answer {n} lost"):
                r = self.ran(scenario(f"cddrop{n}", f"cddrop={n} story=0,0,0 card=0", 3200))
                self.assertEqual((r.word("g_srCdRetries"), r.word("g_srCdGiveUps")), (1, 0), "(retries, give-ups)")
                self.assertTrue(r.has("z11/son bound .* obj=1"), "the act does not start")

    @reg(180, "a drive that skips sectors: files come in shifted")
    def test_REG_180_skipped_sectors(self):
        """every 7th sector is served too late, so the drive goes on to a later one, as a console's does"""
        r = self.ran(scenario("cdstall", "cdstall=7 story=0,0,0 card=0", 3200))
        self.assertGreater(r.word("g_srCdSkips"), 50, "the drive skipped nothing: this test no longer tests")
        self.assertEqual((r.word("g_srCdGiveUps"), r.word("g_srDiscErrors")), (0, 0))
        self.assertTrue(r.has("z11/son bound .* mod=1 obj=1 ui=1 aud=1"), "the act does not start")
        self.assertGreater(r.word("g_srCoreTick"), 600, "the act does not run")

    @reg(182, "a sector that arrives damaged is used as it is: wrong pictures, a freeze")
    def test_REG_182_damaged_sectors(self):
        """every 7th sector gets a wrong word on its way into RAM (the load is long: read again, and soon at single speed)"""
        r = self.ran(scenario("cdbad", "cdbad=7 story=0,0,0 card=0", 3900))
        self.assertGreater(r.word("g_srCdBadMade"), 50, "nothing was damaged: this test no longer tests")
        self.assertEqual(r.word("g_srCdBad"), r.word("g_srCdBadMade"), "(found, made)")
        clean = self.ran(scenario("cdgood", "cdbad=0 story=0,0,0 card=0", 1700))
        self.assertEqual(clean.word("g_srCdBadMade"), 0)
        self.assertEqual(*[(x.word("g_srCdSectors"), hex(x.word("g_srCdSum"))) for x in (r, clean)],
                         "the game was given other data than on a good disc: (sectors, sum of their CRCs)")
        self.assertEqual((r.word("g_srCdGiveUps"), r.word("g_srDiscErrors")), (0, 0))
        self.assertTrue(r.has("z11/son bound .* mod=1 obj=1 ui=1 aud=1"), "the act does not start")
        self.assertGreater(r.word("g_srCoreTick"), 600, "the act does not run")

    @reg(181, "the music stops for good when the drive cannot read a place on the disc")
    def test_REG_181_music_goes_on(self):
        r = self.ran(scenario("xalost", "xalost=300 story=0,0,0 card=0", 3200, audio=True))
        self.assertEqual(r.word("g_srXaLost"), 1, "the play did not end, or did not start again")
        self.assertEqual(r.word("g_srXaStarts"), 1, "the track began again from its start")

    @reg(92, "PCSX-Redux: a load never ends")
    def test_REG_092_pcsx_redux(self):
        r, out, w = emu.pcsx_redux("redux", "story=1,1,1 card=0", 3000, ["g_srCoreTick", "g_srFrame"])
        self.assertEqual(r.returncode, 0, (out + r.stderr)[-400:])
        self.assertRegex(out, r"z22/blz bound .* mod=1 obj=1 ui=1 aud=1")
        self.assertGreater(w["g_srCoreTick"][-1], 300, "the act does not run")

    def test_no_controller(self):
        """nothing in either port: the act runs, the player stands still, no input is made up"""
        r = self.ran(scenario("no_pad", "story=0,0,0 card=0", 2400, settings="Pad1/Type=None Pad2/Type=None"))
        steps, x = [v for _f, v in r.at("g_srCoreTick")], [v for _f, v in r.at("g_srCoreX")]
        self.assertGreater(steps[-1], 600, "the act does not run")
        self.assertEqual(len(set(x[-5:])), 1, f"the player moves without a controller: {x[-5:]}")

    def test_console_of_europe(self):
        """the 60 Hz picture on a console of 50 Hz: as many steps of the game in as many pictures, and the same screen"""
        run = {}
        for region in ("NTSC-U", "PAL"):
            r = self.ran(scenario("region_" + region[:3].lower(), "story=0,0,0 card=0", 2400, every=2300,
                                  settings=f"Console/Region={region} BIOS/PathPAL=SCPH101.BIN"))
            steps = dict(r.at("g_srCoreTick"))
            self.assertGreater(max(steps.values()), 600, "the act does not run")
            last = sorted(steps)[-10:]
            run[region] = (steps[last[-1]] - steps[last[0]]) / (last[-1] - last[0]), r.shots(2300)[0][1]
        self.assertAlmostEqual(run["PAL"][0], run["NTSC-U"][0], delta=.02, msg="steps a picture")
        self.assertGreater(run["PAL"][0], .98, "steps a picture")
        for region, (_rate, p) in run.items():
            self.assertLess(emu.share(p, (0, 0, 320, 240), lambda r, g, b: max(r, g, b) < 8), .5, f"{region}: a black screen")

    @reg(94, "a file that cannot be read: the act starts half empty, without a word")
    def test_REG_094_missing_file(self):
        for f in ("Z1SPR.PAK", "MENUS.OVL", "Z_Z1S.SRB"):
            with self.subTest(f):
                r = scenario("missing_" + f[:-4].lower(), "story=0,1,0 card=0" if f[0] == "Z" else "card=0", 2400, disc_edit=self.without(f), every=20)
                self.assertTrue(r.has(f"SRUSH disc error: {f} is not on the disc"), "no message")
                self.assertEqual(r.word("g_srDiscErrorShown"), 1)
                self.message(r.shots(2200)[-1][1])

    @reg(94, "a file that cannot be read: the act starts half empty, without a word")
    def test_REG_094_failed_read(self):
        """every attempt of one read fails: the message, and after START the act loads as if nothing had happened"""
        r = scenario("cdfail", "cddrop=20 cddropmore=2 cdretry=240 story=0,0,0 card=0", 4600, every=10)
        self.assertEqual([r.word(w) for w in ("g_srDiscErrors", "g_srDiscErrorShown", "g_srCdGiveUps")], [1, 0, 0])
        self.assertTrue(r.has("z11/son bound .* obj=1 ui=1 aud=1"), "the act does not start")
        shown = [p for f, p in r.shots() if emu.share(p, (0, 0, 320, 80), BLUE) > .95]
        self.assertTrue(shown, "no message on the screen")
        self.message(shown[-1])

    def message(self, p):
        self.assertGreater(emu.share(p, (0, 0, 320, 80), BLUE), .95, "not the error screen")
        self.assertGreater(emu.share(p, (100, 80, 220, 95), YELLOW), .05, "no title")
        self.assertGreater(emu.share(p, (30, 105, 290, 155), lambda r, g, b: min(r, g, b) > 200), .05, "no text")

    def without(self, name):
        def drop(f):
            """one file out of the file table: its hash is changed and the table's checksum made right again"""
            import filetable
            data = f.seek(0) or f.read(48 << 20)
            at = data.find(b"SRFT")
            n, = struct.unpack_from("<I", data, at + 4)
            body = bytearray(data[at + 16:at + 16 + 12 * n])
            assert at % emu.SECTOR == emu.HEAD and len(body) <= 4000
            raw = bytearray(b"".join(data[at + k * emu.SECTOR:at + k * emu.SECTOR + 2048] for k in range(2)))
            for i in range(n):
                if struct.unpack_from("<I", raw, 16 + 12 * i)[0] == filetable.path_hash("DATA/" + name):
                    struct.pack_into("<I", raw, 16 + 12 * i, 1)
                    break
            else:
                raise RuntimeError(name + " is not in the table")
            struct.pack_into("<I", raw, 12, filetable.zlib.crc32(raw[16:16 + 12 * n]))
            for k in range(2):
                emu.disc_write(f, at + k * emu.SECTOR, raw[k * 2048:(k + 1) * 2048])
        return drop


class Sound(Case):
    LOUD = 100

    def quiet(self, s, step=.25):
        """the longest silence in seconds"""
        best = n = 0
        for v in s:
            n = n + 1 if v < self.LOUD else 0
            best = max(best, n)
        return best * step

    @reg(95, "the results music is cut")
    def test_REG_095_results_music(self):
        r = self.ran(scenario("sound_results", "story=0,0,0 card=0 autoclear=200", 3400, audio=True, watch="g_srXaEnds"))
        start = next(f for f, v in r.at("g_srXaTrack") if v == 14)
        s = r.sound()[int((start - 60) / 59.82 * 4):]
        first = next(i for i, v in enumerate(s) if v > self.LOUD)
        length = next(i for i, v in enumerate(s[first:]) if v < self.LOUD) * .25
        self.assertGreaterEqual(length, 6.75, "seconds of music")
        self.assertEqual(r.word("g_srXaEnds"), 1, "the track did not reach its end")

    @reg(96, "a gap in the music at its loop point")
    def test_REG_096_loop(self):
        r = self.ran(scenario("sound_loop", "story=1,0,0 card=0", 9600, audio=True, watch="g_srXaLoops"))
        self.assertGreaterEqual(r.word("g_srXaLoops"), 1, "the track did not loop in this run")
        self.assertIn(r.word("g_srXaLate"), range(0, 40), "rows the count was ahead of the drive: the drive was never asked")
        self.assertLess(self.quiet(r.sound()[130:]), .5, "seconds of silence")

    @reg(98, "no music in the main menu, or gaps in it")
    def test_REG_098_menu_music(self):
        r = self.ran(main_menu())
        s = r.sound()[int(3100 / 59.82 * 4):]
        self.assertGreater(len(s) * .25, 55)
        self.assertLess(self.quiet(s), .5, "seconds of silence in a minute of the main menu")

    @reg(97, "the music stays off after a file is read")
    def test_REG_097_music_comes_back(self):
        r = self.ran(main_menu())
        self.assertGreater(r.word("g_srXaPauses"), 0, "this route no longer reads a file while music plays")
        self.assertGreaterEqual(r.word("g_srXaResumes"), r.word("g_srXaPauses"), "pauses without a resume")

    @reg(176, "no music after a lost life or after Restart")
    def test_REG_176_music_after_a_lost_life(self):
        # a life lost at once (held far below the act); Leaf Storm: then Restart in the pause menu too
        for z, c, restart in ((0, 0, True), (1, 1, False)):
            with self.subTest(f"zone {z + 1}, {'Blaze' if c else 'Sonic'}"):
                keys = f"story={z},0,{c} card=0 lives=9"
                t = emu.act_start(keys)
                pause = tap(t + 1100, "Start") + tap(t + 1160, "Down") + tap(t + 1220, "Cross") if restart else ""
                r = self.ran(scenario(f"sound_life{z}{c}", keys + " at=600,9000", t + (2400 if restart else 1100), inputs=pause, audio=True))
                self.assertGreater(r.word("g_srXaForcedStops"), 0, "no file is read after the lost life: update this test")
                self.assertEqual(r.word("g_srXaStarts"), 3 if restart else 2, "times that the act's music started")
                self.assertEqual(r.word("g_srXaChannel"), c, "the music layer (REG-139)")
                s = r.sound()
                for what, first, last in (("the lost life", t + 700, t + 1080), ("Restart", t + 2100, t + 2380))[:2 if restart else 1]:
                    self.assertLess(self.quiet(s[int(first / 59.82 * 4):int(last / 59.82 * 4)]), .5, f"seconds of silence after {what}")

    @reg(99, "the act starts with the wrong music layer")
    def test_REG_099_layer(self):
        for z in (1, 6):
            with self.subTest(f"zone {z + 1}"):
                r = self.ran(scenario(f"layer{z}", f"story={z},0,0 card=0", 2400))
                self.assertEqual(r.word("g_srXaChannel"), 0, "layer at the start, out of the water")


class Menus(Case):
    @reg(4, "pictures missing after many visits: the menus lose memory")
    def test_REG_004_soak(self):
        emu.disc()
        emu.wait_free()
        out = emu.OUT / "soak"
        r = subprocess.run(["tools/ps1/ds_play.sh", "--kind", "menusoak", "--frames", "60000", "--every", "100000", "--out", str(out)],
                           cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-300:] + r.stderr[-300:])
        log = (out / "run.log").read_text(errors="replace")
        self.assertIn("SRUSH soak DONE: cycles=20 drift=0 guard=0", log, "20 rounds of the menus without a lost byte")

    def on_screen(self, r, frame):
        return r.shots(frame, frame)[0][1]

    @reg(155, "the last sound of a menu goes on through the whole load")
    def test_REG_155_stuck_note(self):
        r = self.ran(map_menus())
        for what, before, first, last in (("character select", 2550, 2670, 2790), ("the map", 4100, 4290, 4470), ("act select", 5400, 5610, 5670)):
            self.assertGreater(max(v for _f, v in loudness(r, before, before + 60)), 100, f"no sound before {what} loads, update this test")
            load = loudness(r, first, last)
            self.assertLess(max(v for _f, v in load), 20, f"sound while {what} loads: {load}")

    @reg(157, "the music of the menus stops for a moment: a file is read from the disc in the middle of a screen")
    def test_REG_157_music_goes_on(self):
        r = self.ran(map_menus())
        for what, first, last in (("character select: three changes", 3010, 4170), ("the map, its messages and its pause menu", 4620, 5470),
                                  ("act select", 5790, 6870)):
            quiet = [f for f, v in loudness(r, first, last) if v < 20]
            self.assertEqual(quiet, [], f"{what}: silence at these frames")

    @reg(158, "act select: the navigator's balloon and the counters cover the rows")
    def test_REG_158_rows_in_sight(self):
        r = self.ran(map_menus())
        with_balloon, without = self.on_screen(r, 5760), self.on_screen(r, 5960)
        self.assertLess(differ(with_balloon, without, (40, 85, 260, 157)), 60, "the rows of ACT-1 and ACT-2 under the balloon")
        self.assertLess(differ(with_balloon, without, (226, 204, 258, 234)), 60, "the emeralds under the balloon")
        self.assertGreater(differ(with_balloon, without, (10, 190, 170, 230)), 3000, "the balloon was not found, update this test")

    @reg(159, "the figures of the menus have no light: white parts are flat")
    def test_REG_159_light(self):
        p = self.on_screen(self.ran(map_menus()), 3300)
        tones = {p.getpixel((x, y)) for x in range(205, 285) for y in range(60, 130)}
        violet = [t for t in tones if t[2] > t[1] + 20 and t[0] > t[1]]
        self.assertGreater(len(violet), 41, "shades of violet on Blaze's figure (50; 32 without light)")

    @reg(160, "a half-faded picture stays on the screen while the next one loads")
    def test_REG_160_white_load(self):
        r = self.ran(map_menus())
        for f, p in r.shots(4280, 4520):
            self.assertGreater(share(p, (0, 0, 240, 180), lambda *q: min(q[:3]) >= 248), .999, f"frame {f}: not white")

    @reg(161, "the map's pause menu is covered by the counters")
    def test_REG_161_pause_menu(self):
        r = self.ran(map_menus())
        p = self.on_screen(r, 5260)
        self.assertGreater(share(p, (210, 34, 300, 46), lambda a, b, c: c > a + 60), .5, "the right half of RETURN TO TITLE SCREEN is blue")

    @reg(54, "the navigator has no face")
    def test_REG_054_face_beside_kept_files(self):
        r = self.ran(map_menus())
        self.assertFalse(r.has("the navigator has no face|no memory for the navigator"), "the files kept for later took the face's memory")

    @reg(162, "every change between the menus waits for the drive: each small file is a jump of its own")
    def test_REG_162_one_load(self):
        r = self.ran(map_menus())
        at = dict(r.at("g_srCdVblanks"))
        before, after = (max((f, v) for f, v in at.items() if f <= n)[1] for n in (4100, 4800))
        self.assertGreater(after - before, 60, "no load was found, update this test")
        self.assertLess(after - before, 330, "vblanks that the map waits for the disc")

    @reg(163, "character select and map below 60 pictures a second")
    def test_REG_163_speed(self):
        r = self.ran(map_menus())
        slow = [(s, p["fps"]) for s, p in ((p["t"], p) for p in r.perf) if p["scene"] and p["fps"] < 58 and s in self.steady(r)]
        self.assertEqual(slow, [], "(second, pictures a second)")

    def twins(self, p, box):
        """how many columns and rows of the box are the same as the next one (4 of 100 pixels may differ)"""
        im = p.crop(box)
        (w, h), px = im.size, im.load()
        col = [sum(px[x, y] != px[x + 1, y] for y in range(h)) for x in range(w - 1)]
        row = [sum(px[x, y] != px[x, y + 1] for x in range(w)) for y in range(h - 1)]
        return sum(v * 25 < h for v in col), sum(v * 25 < w for v in row)

    @reg(165, "lines over the big pictures of the menus and the endings: every fifth row and column is there twice")
    def test_REG_165_no_lines(self):
        r = self.ran(map_menus())
        for what, frame, box in (("main menu", 2400, (20, 50, 120, 170)), ("Blaze", 3300, (30, 30, 190, 150)), ("Extra", 3600, (30, 30, 130, 150))):
            self.assertEqual(self.twins(self.on_screen(r, frame), box), (0, 0), f"{what}: columns and rows that are there twice")
        r = self.ran(scenario("ending_pictures", "cutscene=6,0,0 card=0", 3000, tap(700, "L2") + tap(700, "R2"), every=50))
        self.assertEqual(self.twins(self.on_screen(r, 2850), (100, 50, 210, 170)), (0, 0), "ending: columns and rows that are there twice")

    @reg(165, "the staff roll at 36 pictures a second, its three screens of text drawn twice")
    def test_REG_165_staff_roll_speed(self):
        r = self.ran(scenario("ending_roll", "cutscene=8,0,0 card=0", 3900))
        self.assertTrue(r.has("cs: staffroll credit 1"), "no staff roll, update this test")
        slow = [(p["t"], p["fps"]) for p in r.perf if p["t"] > 32 and p["fps"] < 55]
        self.assertEqual(slow, [], "(second, pictures a second)")

    @reg(164, "Battle Play's character select, with two figures, below 60 pictures a second")
    def test_REG_164_two_figures(self):
        keys = tap(1500, "L2") + tap(1500, "R2") + tap(1850, "Start") + tap(2250, "Down") + tap(2550, "Cross") + tap(2950, "Cross")
        r = self.ran(scenario("battle_select", "card=0", 4300, keys, every=100))
        fps = [p["fps"] for p in r.perf][-10:]
        self.assertGreater(min(fps), 57, f"pictures a second: {fps}")

    @staticmethod
    def steady(r):
        """the seconds of the run without a load or a start of a screen: no CD read in them nor just before"""
        still, reads = set(), dict(r.at("g_srCdReads"))
        frames = sorted(reads)
        for i in range(2, len(frames) - 1):
            if frames[i] > 3000 and len({reads[f] for f in frames[i - 2:i + 2]}) == 1:
                still.add(frames[i] // 60)
        return still

    @reg(91, "the way to the logo and the title is longer than the baseline")
    def test_REG_091_menu_times(self):
        r = self.ran(main_menu())
        first = next(i for i, v in enumerate(r.sound()) if v > Sound.LOUD) * .25
        emu.baseline(self, "menus", {"power_on_to_first_sound_s": first}, {"power_on_to_first_sound_s": ("+", 1.0)})


class Cards(Case):
    @reg(9, "saves: a card case fails (the save image, two generations, damaged and pulled cards)")
    def test_card_cases(self):
        emu.disc()
        emu.wait_free()
        r = subprocess.run(["tools/ps1/card_test.sh"], cwd=ROOT, capture_output=True, text=True)
        # it mastered the debug disc again with its own SRDEBUG text: the next scenario must build ours, also after a
        # runner that built the discs at its start
        emu.disc.cache_clear()
        os.environ.pop("REGRESS_NO_BUILD", None)
        self.assertEqual(r.returncode, 0, "\n".join(l for l in r.stdout.splitlines() if not l.startswith("ok")))


if __name__ == "__main__":
    unittest.main()

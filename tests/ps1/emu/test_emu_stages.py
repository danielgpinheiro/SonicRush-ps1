"""Level 4: every act and boss with both characters from the full disc, on a fixed route (right, jumps, boost)."""
import struct
import unittest

import emulib as emu
from emulib import Case, scenario, tap
from reglib import DEBUG, known_failure, need, reg, rpak

ACTS = [(z, a, c) for z in range(7) for a in (0, 1) for c in (0, 1)]
BOSSES = [(z, 2, c) for z in range(8) for c in (0, 1)]
WHO = ("son", "blz")


def special_route():
    """a Special Stage played: Start leaves the page of the controls, then from side to side with attacks and trick buttons"""
    return tap(1100, "Start") + "".join(
        f"{f}:{b}:1 {f + 50}:{b}:0 " + tap(f + 20, "Cross") + tap(f + 40, t)
        for f, b, t in ((1300 + 60 * i, ("Left", "Right", "Right", "Left")[i % 4], ("Circle", "Square", "Triangle")[i % 3])
                        for i in range(75)))


def route(frames, start=1260):
    """`start`: the frame where the act starts (emu.act_start)"""
    s = f"{start - 60}:Right:1 "
    s += "".join(tap(f, "Cross", 12) for f in range(start + 40, frames, 90))
    return s + "".join(tap(f, "Square", 100) for f in range(start + 70, frames, 300))


def act(z, a, c):
    keys = f"story={z},{a},{c} card=0 lives=9"       # (the route falls more often than three times in some acts)
    t = emu.act_start(keys)
    return scenario(f"act_{z}{a}{c}", keys, t + 2680, route(t + 2680, t))


def boss(z, a, c):
    keys = f"story={z},2,{c} card=0 autopress=40 lives=9"
    n = emu.act_start(keys) + (9740 if z == 6 else 5740)
    return scenario(f"boss_{z}{c}", keys, n, watch="s_bossStarted", every=20 if z < 6 else 0)


def name(z, a, c):
    return f"z{'f' if z == 7 else z + 1}{a + 1}/{WHO[c]}"


class Stages(Case):
    scene = ""

    def each(self, scenes, run):
        """every scene and its run; the first one that fails ends the test, and its name is in the message"""
        for s in scenes:
            if emu.chosen(name(*s)):
                self.scene = name(*s) + ": "
                yield s, run(*s)
        self.scene = ""

    def _formatMessage(self, msg, standard):
        return self.scene + super()._formatMessage(msg, standard)

    @reg(2, "an act or boss loads without objects, sounds or player")
    def test_REG_002_everything_loads(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                self.ran(r)
                self.assertTrue(r.has(rf"SRUSH core: {name(*s)} bound .* mod=1 obj=1 ui=1 aud=1 vcache=1"), "not all parts loaded")
                self.assertEqual(r.word("g_srHeapSpillFails"), 0, "a request for memory was refused")

    @reg(1, "no music")
    def test_REG_001_music_plays(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                self.assertTrue(r.has("SRUSH bgm: 121 streams, 0 refused"), "the track table is incomplete")
                self.assertGreater(r.word("g_srXaStarts"), 0, "no track was started")
                self.assertGreater(r.at("g_srXaTrack")[-1][1], 0, "no track is selected")

    def layers(self, z, a, c):
        """the channels of the act's music: its two layers are on channels 0 and 1, other channels are other music"""
        r = act(z, a, c)
        start = next(f for f, v in r.at("g_srCoreTick") if v)
        return {v for f, v in r.at("g_srXaChannel") if f > start}

    @reg(99, "the music does not change under water")
    def test_REG_099_layer_under_water(self):
        self.assertEqual(self.layers(1, 0, 0), {0, 1}, "channels heard while Sonic runs and dives in Water Palace")

    def first_layers(self, r):
        """the channels in the first 20 seconds of an act"""
        start = next(f for f, v in r.at("g_srCoreTick") if v)
        return {v for f, v in r.at("g_srXaChannel") if start < f < start + 1200}

    def upside_down(self, c):
        """Dead Line act 2 with the act's start moved over the line where gravity turns"""
        pak = need(DEBUG / "iso/Z72.PAK", "tools/ps1/mkdisc.sh playmenudbg").read_bytes()
        rec = struct.pack("<HHHHHH", 128, 2176, 0x72, 0x4000, 0, 0)
        at = pak.index(rec)

        def move(f):
            base, tail = 0, b""
            f.seek(0)
            while data := f.read(64 << 20):
                k = (tail + data).find(pak[:2048])
                if k >= 0:
                    f.seek(base - len(tail) + k + at // 2048 * emu.SECTOR + at % 2048)
                    assert f.read(12) == rec, "the act's start point is not where it was"
                    f.seek(-10, 1)
                    f.write(struct.pack("<H", 600))
                    return
                base, tail = base + len(data), data[-2048:]
            raise RuntimeError("Z72.PAK is not on the disc")
        r = self.ran(scenario(f"upside_down{c}", f"story=6,1,{c} card=0", 2400, disc_edit=move))
        return self.first_layers(r)

    @reg(139, "Blaze upside down in Dead Line, or under water: a boss's music plays, or the music does not change")
    def test_REG_139_blaze_layers(self):
        self.assertEqual(self.layers(1, 0, 1), {0, 1}, "channels heard while Blaze runs and dives in Water Palace")
        for c in (0, 1):
            self.assertEqual(self.first_layers(act(6, 1, c)), {c}, f"channels in Dead Line, {WHO[c]}")
            self.assertEqual(self.upside_down(c), {1 - c}, f"channels in Dead Line upside down, {WHO[c]}")

    @reg(3, "no sound effects: the zone's sound bank is not in the sound memory")
    def test_REG_003_zone_sounds(self):
        for s, r in self.each(ACTS, act):
            self.assertEqual(r.word("g_srSndZoneLoaded"), 1)
            self.assertGreater(r.word("g_srSndSpuBytes"), 300000)

    @reg(110, "a request loads another act's data")
    def test_REG_110_right_pack(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                first = r.find(r"SRUSH core: (z\w\d/\w+) bound")
                self.assertTrue(first, "nothing was loaded")
                self.assertEqual(first[0].group(1), name(*s))

    @reg(24, "black stage or background palettes")
    def test_REG_024_palettes(self):
        for s, r in self.each(ACTS, act):
            for row, what in ((496, "stage"), (497, "background")):
                self.assertGreater(len(set(r.pixels(0, row, 256, 1)[0])), 12, f"the {what} palette row is (almost) empty")
            pack = rpak(need(DEBUG / f"iso/Z{s[0] + 1}{s[1] + 1}.PAK", "tools/ps1/mkdisc.sh playmenudbg").read_bytes())
            for tag, row in (("CLUT", 496), ("BGPL", 497)):         # (some colours are animated)
                want, got = struct.unpack("<256H", pack[tag][:512]), r.pixels(0, row, 256, 1)[0]
                right = sum(a == b for a, b in zip(want, got))
                if s[0] == 4 and tag == "BGPL":     # (Huge Crisis: an enemy room's alarm adds the same red, 0 to 29, to its colours)
                    right = max(sum(b in (a, a & ~31 | min(31, (a & 31) + red)) for a, b in zip(want, got)) for red in range(30))
                self.assertGreater(right, 128, f"colours of {tag} that are in place")

    @reg(29, "the drawing list is full: ground, views or backgrounds are lost")
    def test_REG_029_nothing_dropped(self):
        for scenes, run in ((ACTS, act), ([b for b in BOSSES if b[0] not in (1, 7)], boss)):
            for s, r in self.each(scenes, run):
                self.assertEqual(r.word("g_srChainOverflows"), 0, "packets were dropped")

    @reg(22, "a command in the drawing list has the wrong length: shapes are cut, or the GPU waits for ever")
    def test_REG_022_list_is_well_formed(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                both = [emu.draw_list(r, k) for k in (0, 1)]
                self.assertTrue(any(not f for c, f in both), str([f for _, f in both]))

    @reg(179, "a console loses words of the drawing list: broken picture, then the game stops (no emulator shows it)")
    def test_REG_179_packets_fit_the_console(self):
        # the GPU's queue is 16 words and the DMA sends a whole packet without looking at it
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                self.assertFalse(r.has("SRUSH chain check: a packet of"), "a packet too long, at some time")
                self.assertLessEqual(max(emu.longest_packet(r, k) for k in (0, 1)), 16, "words in one packet")

    @reg(34, "sprites drawn with the wrong texture page: a page inside the picture buffers")
    def test_REG_034_texture_pages(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                for k in (0, 1):
                    cmds, fault = emu.draw_list(r, k)
                    if fault:
                        continue        # (the list being built when the run stopped)
                    bad = {p: hex(w[0]) for p, w in emu.texture_pages(cmds).items() if p[0] < 320}
                    self.assertFalse(bad, "page (x, y, depth): first command")

    @reg(30, "the final boss and Water Palace's boss with Blaze lose pieces")
    def test_REG_030_boss_lists(self):
        lost = {name(*b): boss(*b).word("g_srChainOverflows") for b in BOSSES if b[0] in (1, 7)}
        self.assertFalse(any(lost.values()), f"packets dropped: {lost}")
        for b in BOSSES:
            r = boss(*b)
            self.assertEqual(r.word("g_srArena", 4 + 3), 0, f"{name(*b)}: the pack memory ran out beside the list")

    @reg(147, "a scrolling texture is cut at each repeat: boss 2 at 7 frames a second")
    def test_REG_147_scroll_speed(self):
        r = boss(1, 2, 1)
        fps = [p["fps"] for p in r.perf if p["t"] * 60 > next(f for f, v in r.at("s_bossStarted") if v) + 300]
        self.assertTrue(fps, "so slow that the fight is never reached")
        self.assertGreater(sorted(fps)[len(fps) // 2], 13, "frames a second, the middle value of the fight")

    @reg(54, "the navigator's face is never drawn")
    def test_REG_054_navigator_in_a_fight(self):
        for z, c, back in ((7, 0, lambda r, g, b: b > 150 and r < 90), (1, 1, lambda r, g, b: r > 170 and 90 < b and g < 170)):
            keys = f"progress=9 story={z},2,{c} card=0 autopress=40"
            r = self.ran(scenario(f"navi_{z}{c}", keys, emu.act_start(keys) + 1640, watch="s_bossStarted", every=20))
            fight = next(f for f, v in r.at("s_bossStarted") if v)
            # its box, under the debug numbers: the blue or pink wall, and a face (yellow, white) in front of it
            best = max((min(emu.share(p, (200, 68, 300, 118), back) * 5, emu.share(p, (200, 68, 300, 118), lambda r, g, b: r > 200 and g > 130)), f)
                       for f, p in r.shots(fight))
            self.assertGreater(best[0], .25, f"{name(z, 2, c)}: no face in its box")

    @reg(114, "boss 7 and the final boss without their talks")
    def test_REG_114_talk_in_a_fight(self):
        for z, c, opts, f in ((7, 0, "talkat=200", 4300), (6, 1, "lang=0 talkat=200", 11000)):
            r = self.ran(scenario(f"talk_{z}{c}", f"progress=9 story={z},2,{c} card=0 autopress=40 {opts}", f, every=10, watch="g_dcp_world"))
            said = [l for l in r.log if "SRUSH talk:" in l]
            self.assertEqual(len(said), 2, f"{name(z, 2, c)}: {said}")
            self.assertRegex(said[1], "read 1, code and variables same, pack same", name(z, 2, c))
            self.assertFalse([l for l in r.log if "heap full" in l or "VRAM full" in l], name(z, 2, c))
            # the fight stands at stage frame 200 while they talk: the band opens and closes, the text box between the two
            held = [f for f, v in r.at("g_dcp_world", 3) if v == 200]
            self.assertGreater(len(held), 5, f"{name(z, 2, c)}: the fight is not held for the talk")
            talk = r.shots(held[0], held[-1])
            band = [f for f, p in talk if emu.share(p, (0, 118, 320, 160), lambda r, g, b: 140 < r < 190 and 130 < g < 175 and b > 215) > .3]
            box = [f for f, p in talk if emu.share(p, (0, 118, 320, 160), lambda *q: min(q) > 235) > .3]
            self.assertGreater(len(band), 5, f"{name(z, 2, c)}: the talk's band is not on the screen")
            self.assertGreater(len(box), 10, f"{name(z, 2, c)}: the talk's text box is not on the screen")
            self.assertTrue(band[0] < box[0] and box[-1] < band[-1], f"{name(z, 2, c)}: the talk does not open and close")

    @reg(135, "Water Palace's boss with Blaze: the sky turns black for moments")
    def test_REG_135_black_sky(self):
        self.sky(1, 1)

    @reg(81, "a boss sky is cut or black")
    def test_REG_081_boss_skies(self):
        for z, c in [(z, c) for z in range(6) for c in (0, 1) if (z, c) != (1, 1)]:
            if emu.chosen(f"boss {z + 1} {WHO[c]}"):
                with self.subTest(f"boss {z + 1} {WHO[c]}"):
                    self.sky(z, c)

    def sky(self, z, c):
        """no displayed picture has a black top while its ground is lit (a fade darkens both)"""
        r = boss(z, 2, c)
        start = next(f for f, v in r.at("s_bossStarted") if v) + 60
        black, n = [], 0
        for f, p in r.shots(start):
            n += 1
            if emu.share(p, (0, 0, 200, 16), lambda *q: q == (0, 0, 0)) > .8 and \
                emu.share(p, (0, 180, 190, 200), lambda *q: max(q) > 90) > .5:
                black.append(f)
        self.assertGreater(n, 20, "too few pictures of the fight")
        # (a night sky can be black one step before the ground in a fade: one picture for each fade)
        self.assertLess(len(black), 3, f"black in {len(black)} of {n} pictures, the first at frame {black[:1]}")

    @reg(107, "the player does not move in a boss act until a button is pressed")
    def test_REG_107_held_direction(self):
        r = self.ran(scenario("boss_held", "story=0,2,0 card=0 autopress=40", 5400, "1200:Left:1", watch="s_bossStarted"))
        self.assertTrue(r.has("z13/son bound"))
        x = [(f, v) for f, v in r.at("g_srCoreX") if v]
        self.assertTrue(x, "the act does not start in this run")
        # the first five seconds only: later the boss hits him, and that moves him without any button
        xs = [v for f, v in x if f <= x[0][0] + 300]
        self.assertGreaterEqual(len(xs), 5, "the run ends too soon after the act starts")
        self.assertGreater(max(xs) - min(xs), 20 << 8, "the player stands still")

    @reg(106, "a script plays although no button is pressed")
    def test_REG_106_no_input(self):
        r = self.ran(scenario("idle", "story=0,0,0 card=0", 3600))
        xs = [v for f, v in r.at("g_srCoreX")][-15:]
        self.assertEqual(len(set(xs)), 1, f"the player moves by himself: {[x >> 8 for x in xs]}")
        self.assertEqual(r.word("g_dcp_world", 3) > 600, True, "the act does not run")

    # ---- numbers against the stored baseline (debug build, DuckStation time: not a console's)
    @reg(14, "less free memory than the baseline")
    def test_REG_014_free_memory(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                free = 2048 - max(p["peak"] for p in r.perf)
                emu.baseline(self, name(*s), {"free_kib": free}, {"free_kib": ("-", 8)})
                self.assertGreaterEqual(free, 48, "under the floor of 48 KiB")

    @reg(175, "a boss's memory grows during the whole fight")
    def test_REG_175_boss_memory(self):
        for s, r in self.each(BOSSES, boss):
            start = next(f for f, v in r.at("s_bossStarted") if v)
            # what the overlays' and the packs' memory hold, once a second (a load after a lost life borrows some for a moment)
            used = [sum(struct.unpack_from("<8I", b)[1::4]) for f, b in r.samples["g_srArena"] if f > start + 1200]
            self.assertLess(min(used[-5:]) - min(used[:5]), 6144, "bytes more at the end than after the fight's first 20 seconds")

    @reg(119, "slower than the baseline")
    def test_REG_119_120_121_speed(self):
        for scenes, run in ((ACTS, act), (BOSSES, boss)):
            for s, r in self.each(scenes, run):
                t0 = next(f for f, v in r.at("g_srCoreTick") if v > 120)
                p = [struct.unpack_from("<3I", b) for f, b in r.samples["g_srPerf"] if f >= t0]
                seconds = [b[0] - a[0] for a, b in zip(p, p[1:])]
                seconds = [n for n in seconds if n >= 0]
                m = {"pictures_a_second": round(sum(seconds) / len(seconds), 1)}
                emu.baseline(self, name(*s), m, {"pictures_a_second": ("-", 2.0)})

    @reg(36, "more blocks are drawn from a lost cache cell than in the baseline")
    def test_REG_036_block_cache(self):
        for s, r in self.each(ACTS, act):
            emu.baseline(self, name(*s), {"block_misses": r.word("g_srBlockMisses")}, {"block_misses": ("+", 12)})

    @reg(173, "the title card's picture is read sector by sector")
    def test_REG_173_card_picture(self):
        r = self.ran(act(0, 0, 0))
        self.assertLessEqual(r.word("g_srCdReads"), 36, "reads until the act runs (31 with one read for the picture, 46 with 16)")

    @reg(174, "the title card loses its background, the act shows through it: the drawing list is full")
    def test_REG_174_card_whole(self):
        for c in (0, 1):    # (no button is pressed: the routes above leave the card early)
            r = self.ran(scenario(f"card_41{c}", f"story=4,1,{c} card=0", 1480, ""))
            self.assertEqual(r.word("g_srChainOverflows"), 0, f"{name(4, 1, c)}: packets were dropped behind the title card")

    @reg(91, "an act or a boss loads more slowly than the baseline")
    def test_REG_091_load_times(self):
        for s, r in self.each(ACTS, act):
            t = next(f for f, v in r.at("g_srCoreTick") if v)
            emu.baseline(self, name(*s), {"power_on_to_act_frames": t, "cd_vblanks": r.word("g_srCdVblanks")},
                         {"power_on_to_act_frames": ("+", 60), "cd_vblanks": ("+", 40)})


if __name__ == "__main__":
    unittest.main()

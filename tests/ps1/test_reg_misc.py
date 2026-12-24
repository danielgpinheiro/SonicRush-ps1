"""Level 3: small pieces of the console layer outside the renderer, on this computer."""
import math
import re
import struct
import unittest

from reglib import code, func, known_failure, reg, release, rpak, run_cpp, run_render, text
from pack_player import write_pak
from rushconv import stage


class Stage(unittest.TestCase):
    @reg(40, "the camera shakes: the size header of a map section is read as data")
    def test_REG_040_section_headers(self):
        src = text("ps1/game/core.cpp")
        bind = func(src, "bool bindStageFromRpak(", "    dcp_bind_map(&s_map);\n")
        bind = bind.replace("    dcp_bind_map(&s_map);", "") + "    return true;\n}\n"
        w, h = 7, 5
        layer = struct.pack("<2H", w, h) + b"".join(struct.pack("<H", 100 + i) for i in range(w * h))
        info = bytearray(36)
        struct.pack_into("<2H", info, 4, w, h)
        split = struct.pack("<2H", w * 4, h * 4) + bytes(range(1, 141))
        pak = write_pak([("INFO", bytes(info))] + [(t, bytes(64)) for t in ("BLKS", "COLH", "COLW", "COLA", "COLX")] +
                        [("LAYA", layer), ("LAYB", layer), ("SPLT", split)])
        run_render(r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
extern "C" {
#include "player/dcp_player.h"
}
#define CHECK(c, ...) do { if (!(c)) { printf(__VA_ARGS__); printf(" [%s]\n", #c); exit(1); } } while (0)
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }
static rlvl_header_t *s_hdr; static rlvl_map_t s_map;
""" + func(src, "const uint8_t *rpakSec(") + bind + r"""
int main() {
    static union { rlvl_header_t h; uint8_t b[1 << 20]; } m;
    FILE *f = fopen("m.pak", "rb");
    const uint32_t n = (uint32_t)fread(m.b + 4096, 1, 1 << 19, f);
    CHECK(bindStageFromRpak(&m.h, m.b + 4096, n), "refused");
    CHECK(s_map.right == 7 * RLVL_BLOCK_PX && s_map.bottom == 5 * RLVL_BLOCK_PX, "size %d x %d", s_map.right, s_map.bottom);
    for (int l = 0; l < 2; l++) for (int i = 0; i < 35; i++) CHECK(s_map.layer[l][i] == 100 + i, "layer %d cell %d is %d", l, i, s_map.layer[l][i]);
    const uint8_t *s = m.b + m.h.sec[RLVL_SEC_SPLIT].offset;
    CHECK(m.h.sec[RLVL_SEC_SPLIT].size == 140 && s[0] == 1 && s[139] == 140, "split map starts with %d", s[0]);
    CHECK(m.h.sec[RLVL_SEC_LAYER_A].size == 70, "layer size %u", m.h.sec[RLVL_SEC_LAYER_A].size);
}
""", data={"m.pak": pak})

    @reg(40, "a map section does not start with its size")
    def test_REG_040_converted_maps(self):
        for z in "1234567":
            for a in "12":
                s = rpak(release(f"iso/Z{z}{a}.PAK").read_bytes())
                w, h = struct.unpack_from("<2H", s["INFO"], 4)
                for tag in ("LAYA", "LAYB"):
                    self.assertEqual((struct.unpack_from("<2H", s[tag]), len(s[tag])), ((w, h), 4 + w * h * 2), f"zone {z} act {a} {tag}")

    @reg(130, "the video memory table is read with another record size than it is written")
    def test_REG_130_record_size(self):
        size = struct.calcsize(stage.VRAM_FMT)
        self.assertEqual(struct.pack(stage.VRAM_FMT, b"CLUT", 1, 2, 3, 4, 5, 6, 7)[:12], b"CLUT" + struct.pack("<4H", 1, 2, 3, 4))
        body = func(text("ps1/render/stage.cpp"), 'const StageSection *vram = stageSection(pack, "VRAM");', "le16(e + 10);")
        self.assertEqual({int(n) for n in re.findall(r"size % (\d+)|off \+ (\d+) <=|off \+= (\d+)", body) for n in n if n}, {size})


class Pads(unittest.TestCase):
    @reg(123, "an empty second port is polled every frame (105 us each)")
    def test_REG_123_polls(self):
        body = func(text("ps1/platform/pad.cpp"), "void PS1Pad::readPad() {")
        run_cpp(r"""
#include <stdint.h>
#include <stdio.h>
namespace psyqo { struct SIO0Bus { static bool owned() { return false; } }; }
enum class PadType { Digital, Multitap };
struct PadData { int connected; PadType padType; };
static uint8_t s_smallLeft, s_largeLeft, s_large; static uint32_t g_srRumblePad, g_srRumbleMotors;
static int g_polls[2];
struct PS1Pad {
    PadData m_padData[8]{}; int m_config = 3; bool m_pollPort2 = false; uint32_t m_p2Probe = 0;
    void readPort(int p, int = 0, int = 0) { g_polls[p]++; }
    void configStep() {}
    void readPad();
};
""" + body + r"""
static int polls(PS1Pad &p) { g_polls[0] = g_polls[1] = 0; for (int i = 0; i < 64; i++) p.readPad(); return g_polls[1]; }
int main() {
    PS1Pad p; p.m_padData[4].connected = 1;
    const int empty = polls(p), first = g_polls[0];
    p.m_padData[4].connected = 0; const int there = polls(p);
    p.m_padData[4].connected = 1; p.m_pollPort2 = true; const int lobby = polls(p);
    printf("64 frames: port 1 %d, empty port 2 %d, pad there %d, lobby %d", first, empty, there, lobby);
    return !(first == 64 && empty == 2 && there == 64 && lobby == 64);
}
""")


class Sound(unittest.TestCase):
    @known_failure(105, "low square-wave notes up to 17 cents off")
    def test_REG_105_note_pitch(self):
        out = run_cpp("#include <stdint.h>\n#include <stdio.h>\n" + func(text("ps1/audio/snd_out_ps1.cpp"), "uint32_t freqToPitch(") +
                      'int main() { for (int f = 1; f < 40000; f++) printf("%u ", freqToPitch(f)); }')
        pitch = [None] + list(map(int, out.split()))
        worst = 0
        for note in range(36, 97):                      # C2 to C7; 8 samples a period
            rate = round(440 * 2 ** ((note - 69) / 12) * 8)
            worst = max(worst, abs(1200 * math.log2(pitch[rate] * 44100 / 4096 / rate)))
        self.assertLess(worst, 6, f"{worst:.1f} cents")

    @reg(140, "a note is lost when another one starts right after it")
    def test_REG_140_notes_in_a_row(self):
        # the SPU as measured on consoles: it takes the key-on registers every 1,536 cycles, the last write counts
        spu = text("ps1/audio/spu.cpp")
        out = run_cpp(r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static long t; static uint32_t heard; static long started[24], late;
struct Reg { int base; uint16_t v = 0; long due = -1;
    void take() { if (due >= 0 && t >= due) { for (int i = 0; i < 16; i++) if (v >> i & 1) { heard |= 1u << (base + i);
        if (due - started[base + i] > late) late = due - started[base + i]; } due = -1; } }
    void operator=(uint16_t x) { take(); v = x; due = (t / 1536 + 1) * 1536; } };
static Reg SPU_KEY_ON_LOW{0}, SPU_KEY_ON_HIGH{16}; static uint16_t SPU_KEY_OFF_LOW, SPU_KEY_OFF_HIGH;
struct Line { operator uint16_t() const { return (uint16_t)(t / 2150); } }; static struct { Line value; } COUNTERS[2];
struct SPUVoice { uint16_t volumeLeft, volumeRight, sampleRate, sampleStartAddr, adsrLo, adsrHi, currentVolume; };
static SPUVoice SPU_VOICES[24];
static uint32_t s_keyed; static uint16_t s_keyOnLine[24];
""" + "\n".join(func(spu, f) for f in ("uint16_t currentLine(", "void keyOn(", "void PS1SpuVoicePlay(", "void PS1SpuVoiceStop(")) + r"""
int main() {
    int lost = 0, back = 0;
    for (int run = 0; run < 20000; run++) {
        t += 100000 + rand() % 5000; SPU_KEY_ON_LOW.take(); SPU_KEY_ON_HIGH.take(); heard = 0;
        const int n = 2 + rand() % 5, first = rand() % 18; uint32_t want = 0;
        for (int i = 0; i < n; i++) { started[first + i] = t; PS1SpuVoicePlay(first + i, 0x1000, 4096, 1, 1); want |= 1u << (first + i); t += 200 + rand() % 3000; }
        t += 5000; SPU_KEY_ON_LOW.take(); SPU_KEY_ON_HIGH.take(); lost += heard != want;
        t += 50000; started[3] = t; PS1SpuVoicePlay(3, 0, 1, 1, 1); t += 1600; SPU_KEY_ON_LOW.take(); heard = 0;
        PS1SpuVoiceStop(1u << 3); PS1SpuVoicePlay(4, 0, 1, 1, 1); started[4] = t; t += 1600; SPU_KEY_ON_LOW.take(); back += heard >> 3 & 1;
    }
    printf("%d %d %ld", lost, back, late);
}""")
        lost, back, late = map(int, out.split())
        self.assertEqual(lost, 0, "of 20,000 groups of notes, groups with a lost note")
        self.assertEqual(back, 0, "a stopped voice started again")
        self.assertLess(late, 3 * 2150, "a note starts over too late")


if __name__ == "__main__":
    unittest.main()

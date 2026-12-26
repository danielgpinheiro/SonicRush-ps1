"""Level 3: the 3D renderer (ps1/render/pm1.cpp, boss_ps1.cpp, limb_hot.S) on this computer, with synthetic models.

host/psyqo/gte-registers.hh stands in for the GTE; host/limb_asm.hh runs the console's assembly itself."""
import math
import random
import re
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from reglib import ROOT, code, func, known_failure, limb_asm, reg, run_cpp, run_render, text
import model
import pack_boss
from pack_player import pack_dani, write_pak

BACK, FRONT = 0x100, 0x200


# ---------------------------------------------------------------- synthetic data
def dca(lengths, chans):
    """a DCA1 file: one animation per length; chans(joint, frame) -> (t, rotation, s), rotation = ('q' | 'm', numbers)"""
    nj = len(chans(0))
    body, table = bytearray(), bytearray()
    at = 20 + 32 * len(lengths)
    for nf in lengths:
        data, ch = bytearray(), bytearray()
        for j in range(nj):
            fr = [chans(f)[j] for f in range(nf)]
            kind = fr[0][1][0]
            t = len(data)
            data += b"".join(struct.pack("<3f", *x[0]) for x in fr)
            r = len(data)
            data += b"".join(struct.pack("<4h" if kind == "q" else "<9h", *x[1][1]) for x in fr)
            data += b"\0" * (-len(data) % 4)
            s = len(data)
            data += b"".join(struct.pack("<3f", *x[2]) for x in fr)
            ch += struct.pack("<BBBBIII", 3, 3, 3, kind == "m", t, r, s)
        table += struct.pack("<16sHHIII", b"a", nf, nj, at, at + len(ch), 0)
        body += ch + data
        at += len(ch) + len(data)
    return struct.pack("<4sHHIHHI", b"DCA1", 1, 1, 0, len(lengths), nj, 20) + bytes(table) + bytes(body)


def dani(raw, step, compact):
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "a.dca").write_bytes(raw)
        return pack_dani(Path(d) / "a.dca", set(range(struct.unpack_from("<H", raw, 12)[0])), step, compact=compact)


def rot_z(deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return [c, s, 0, -s, c, 0, 0, 0, 1]


def joints(f):
    """a pose that moves evenly, so that every in-between frame is known exactly: (t, rotation, s) of 4 joints"""
    h = math.radians(3 * f) / 2
    q = ("q", [round(16384 * math.cos(h)), 0, 0, round(16384 * math.sin(h))])
    m = ("m", [round(16384 * v) for v in rot_z(3 * f)])
    shear = ("m", [16384, 300 * f, 0, 0, 16384, 0, 800, 0, 8000 + 200 * f])
    return [((f / 4, -f / 8, 1), q, (1, 1, 1)), ((20 + f, 100, -300 + f), m, (1 + f / 16, 1, 2)),
            ((0, 0, 0), shear, (1, 1, 1)), ((-2, f / 2, 0), ("q", [16384, 0, 0, 0]), (12, 12 + f / 4, 1))]


def truth(f):
    out = []
    for i, (t, r, s) in enumerate(joints(f)):
        rot = rot_z(3 * f) if i < 2 else [v / 16384 for v in r[1]] if r[0] == "m" else rot_z(0)
        out += [round(4096 * v) for v in (*t, *rot, *s)]
    return out


class Mesh:
    """a model pack: joints (parent, t), limbs [(vertices [(x, y, z, palette)], faces, flags, node, default)]"""

    def __init__(self, shift, joint_list, palettes=None):
        self.shift, self.joints, self.limbs = shift, joint_list, []
        self.palettes = palettes if palettes is not None else list(range(len(joint_list)))
        self.mats = {}      # material flags: (diffuse RGBA, light word) of a boss pack
        self.tails = {}     # limb: [4 bytes a vertex: page uv + colour, or the plain texels of a uv that moves]

    def limb(self, verts, faces, cull=0, node=0, default=1, trans=0):
        self.limbs.append((verts, faces, cull | trans, node, default))
        return self

    def sections(self, extra=()):
        ident = [4096, 0, 0, 0, 4096, 0, 0, 0, 4096]
        mats = sorted({x[2] for x in self.limbs})
        mj = b"".join(struct.pack("<hBB15i", p, 0, 0, *[round(4096 * v) for v in t], *ident, 4096, 4096, 4096)
                      for p, t in self.joints)
        lim, vtx, fac, nv, nf = b"", b"", b"", 0, 0
        for li, (verts, faces, m, node, default) in enumerate(self.limbs):
            mixed = len({v[3] for v in verts}) > 1
            lim += struct.pack("<HHHHHBBBBH", verts[0][3], nv, len(verts), nf, len(faces), mats.index(m), node, default,
                               mixed | (2 if li in self.tails and not m & 0x1000 else 0), 0)
            for i, (x, y, z, p) in enumerate(verts):
                raw = struct.pack("<3hH", *[round(v * (1 << self.shift)) for v in (x, y, z)], p) + bytes(8) + \
                    struct.pack("<BBBB", i * 4 & 255, i & 255, 0, 0)
                vtx += raw[:14] + self.tails[li][i] + raw[18:] if li in self.tails else raw
            nv += len(verts)
            fac += b"".join(struct.pack("<BBH4B", len(f), 0, 0, *(list(f) + [0] * (4 - len(f)))) for f in faces)
            nf += len(faces)
        head = struct.pack("<I16sBx7H7I", 0, b"test", self.shift, len(self.joints), len(self.palettes), len(mats), 1,
                           len(self.limbs), nv, nf, *[0] * 7)
        return [("MDLH", head), ("MJNT", mj), ("MPAL", b"".join(struct.pack("<BBHI", 0, 0, j, 0) for j in self.palettes)),
                ("MMAT", b"".join(struct.pack("<HHI4iI", 0, m, self.mats.get(m, (0xffffffff,))[0], 4096, 4096, 0, 0,
                                                self.mats.get(m, (0, 31 << 24))[1]) for m in mats)),
                ("MTEX", struct.pack("<BBHHHHH", 0, 0, 0, 0, 0, 256, 256)), ("MLIM", lim),
                ("MVTX", vtx), ("MFAC", fac), *extra, ("MTPG", bytes(32768)), ("MTPL", bytes(32))]

    def pak(self, extra=()):
        return write_pak(self.sections(extra), *([lambda d: b"".join(d[i:i + 8] + d[i + 14:i + 18] for i in range(0, len(d), 20))]
                                                 if self.tails else []))


def player_sections(raw, step=2, vis=b""):
    """the sections that make a pack a player's: table animation n = joint animation n, visibility animation as given"""
    n = struct.unpack_from("<H", raw, 12)[0]
    ids = [i if i < n else 0 for i in range(0x68)]
    dvis = vis or struct.pack("<4sHHIHHI", b"DCA1", 1, 2, 0, 0, 0, 20)
    return [("ATAB", bytes(ids) + bytes(0x68) + bytes([1 if vis and i == 1 else 0 for i in range(0x68)]) + bytes(0x68)),
            ("DVIS", dvis), ("DANI", dani(raw, step, False))]


# ---------------------------------------------------------------- programs
PM1 = r"""
#include "gpu.hh"
#include <math.h>
#if SR_LIMB_ASM
#include "limb_asm.hh"
#else
namespace sr { void chainFastBegin(ChainFast &) {} void chainFastEnd(const ChainFast &) {} }
static uint32_t g_ot[1024];
#endif
#define section(x)
#include "render/pm1.cpp"
static uint16_t g_turn;
static int32_t g_eye[3] = {0, 0, 300 << 12};
bool sr_cdReadBlocking(uint32_t, uint32_t, void *) { return false; }
namespace sr {
void bossCamGet(int32_t r[9], int32_t e[3], int *h, int *x, int *y) {
    for (int i = 0; i < 9; i++) r[i] = i % 4 ? 0 : 4096;
    memcpy(e, g_eye, 12); *h = 208; *x = 160; *y = 120;
}
static uint16_t g_lights[3]; static bool g_lit; const uint16_t *bossLights() { return g_lit ? g_lights : nullptr; }
static int g_replay[4], g_replays;
static uint32_t g_room = 7000; uint32_t chainRoom() { return g_room; }
bool chainReplay(uint32_t from, uint32_t to, int, int, int dx, int dy, uint32_t tint, bool) {
    g_replay[0] = (int)(to - from); g_replay[1] = dx; g_replay[2] = dy; g_replay[3] = (int)tint; g_replays++; return true;
}
bool cdPagesToVram(uint32_t, uint32_t, uint8_t *, const uint16_t *, const uint16_t *) { return false; }
uint32_t *chainSubOtBegin(unsigned) { return g_ot + 160; }
void chainSubOtEnd(uint32_t *, unsigned, int) {}
uint32_t chainUsed() { return (uint32_t)g_list.size(); }
}
extern "C" {
DcpHooks g_dcp_hooks; DcpWorld g_dcp_world;
s16 dcp_sin(u16 a) { return (s16)lrint(sin(a * M_PI / 32768) * 4096); }
s16 dcp_cos(u16 a) { return (s16)lrint(cos(a * M_PI / 32768) * 4096); }
static int g_after; int dcp_model_afterimage(const DcPlayer *, s32 *x, s32 *y, s32 *z) { *x = 90 << 8; *y = 47 << 8; *z = 0; return g_after; }
void dcp_model_palette_shift(const DcPlayer *, int *s) { s[0] = s[1] = s[2] = 0; }
int boss_player_model(s32 *t, s32 *r) { /* the bosses' MTX_RotY33 */
    const s32 s = dcp_sin(g_turn), c = dcp_cos(g_turn), m[9] = {c, 0, -s, 0, 4096, 0, s, 0, c};
    t[0] = t[1] = t[2] = 0; memcpy(r, m, sizeof m); return 1;
}
int objects_model_count(void) { return 0; }
int objects_model_get(int, ObjModelView *) { return 0; }
}
static std::vector<uint8_t> slurp(const char *n) {
    FILE *f = fopen(n, "rb"); CHECK(f, "%s", n);
    std::vector<uint8_t> v; int c; while ((c = fgetc(f)) != EOF) v.push_back((uint8_t)c);
    fclose(f); return v;
}
static const int32_t I9[9] = {4096, 0, 0, 0, 4096, 0, 0, 0, 4096};
static std::vector<uint8_t> g_pak;
static void load() { g_pak = slurp("m.pak"); CHECK(sr::pm1Load(g_pak.data(), (uint32_t)g_pak.size()), "pack refused"); sr::pm1Select(0); }
static void dump() {
    for (Packet *p : g_list) { printf("%d", p->z); for (uint32_t w : p->w) printf(" %08x", w); printf("\n"); }
}
"""

BOSS = r"""
#include "gpu.hh"
#include <math.h>
#include "limb_asm.hh"
#define section(x)
#define SR_LIMB_PAD mips::pad
#include "render/boss_ps1.cpp"
psyqo::GPU *g_ps1GPU;
bool sr_cdReadBlocking(uint32_t, uint32_t, void *) { return false; }
namespace sr {
bool cdPagesToVram(uint32_t, uint32_t, uint8_t *, const uint16_t *, const uint16_t *) { return false; }
void pm1GetPlayerDani(const uint8_t **, uint32_t *) {}
void pm1GetPlayerDvis(const uint8_t **, uint32_t *) {}
uint32_t pm1LitTint(const uint16_t l[3], unsigned d, unsigned a) { return 0x010203u + l[0] + (d << 8) + a; }
}
@STUBS@
static std::vector<uint8_t> slurp(const char *n) {
    FILE *f = fopen(n, "rb"); CHECK(f, "%s", n);
    std::vector<uint8_t> v; int c; while ((c = fgetc(f)) != EOF) v.push_back((uint8_t)c);
    fclose(f); return v;
}
static std::vector<uint8_t> g_pak;
static BossPs1Work g_work;
static dcm_mtx_t g_pal[2][64];
static BossModelRes g_res[2];
static BossModel g_m[2];
/* the pack's model as boss models 0 and 1 (what the pack loader leaves) */
static void load(const char *name = "m.pak") {
    g_pak = slurp(name);
    s_w = &g_work;
    memset(g_work.matClutOvr, 0xff, sizeof g_work.matClutOvr);
    memset(g_work.modelAlpha, 0xff, sizeof g_work.modelAlpha);
    const uint8_t *b = g_pak.data();
    s_nsec = le16(b + 6);
    for (unsigned i = 0; i < s_nsec; i++) {
        memcpy(s_sec[i].tag, b + 32 + i * 16, 4);
        s_sec[i].data = b + le32(b + 36 + i * 16); s_sec[i].size = le32(b + 40 + i * 16);
    }
    const uint8_t *d = findSec("MDLH")->data;
    for (int k = 0; k < 2; k++) {
        MdlHeader &m = s_mdls[k];
        m = {};
        m.shift = d[20]; m.nj = le16(d + 22); m.np = le16(d + 24); m.nm = le16(d + 26); m.nt = le16(d + 28);
        m.nl = le16(d + 30); m.nv = le16(d + 32); m.nf = le16(d + 34);
        g_work.modelTint[k] = 0x808080;
        s_fakeHdr[k].num_joints = m.nj;
        g_res[k].mdl.hdr = &s_fakeHdr[k]; g_res[k].bytes = (void *)(uintptr_t)(k + 1); g_res[k].loaded = 1;
        g_m[k].res = &g_res[k]; g_m[k].palette = g_pal[k];
        for (int i = 0; i < 9; i++) g_m[k].rot.m[i] = i % 4 ? 0 : 4096;
        for (int i = 0; i < 3; i++) g_m[k].scale[i] = 4096;
    }
    s_nmdls = 2; s_pakReady = true; s_npage = s_nclut = 1;
}
static void dump() {
    for (Packet *p : g_list) { printf("%d", p->z); for (uint32_t w : p->w) printf(" %08x", w); printf("\n"); }
}
"""


def pm1(main, pak=b"", asm=False, data=()):
    files = {"m.pak": pak, **dict(data)}
    flags = ()
    if asm:
        files["limb.bin"], flags = limb_asm()
        flags = ("-DSR_LIMB_ASM=1", *flags)
    return run_render(PM1, main, data=files, flags=flags)


def boss(main, pak=b"", data=()):
    binary, flags = limb_asm()
    return run_render(BOSS.replace("@STUBS@", BOSS_STUBS), main, data={"m.pak": pak, "limb.bin": binary, **dict(data)}, flags=flags)


BOSS_STUBS = r"""
extern "C" {
s16 dcp_sin(u16 a) { return (s16)lrint(sin(a * M_PI / 32768) * 4096); }
s16 dcp_cos(u16 a) { return (s16)lrint(cos(a * M_PI / 32768) * 4096); }
volatile uint8_t g_srPoseLater;
BossGame g_boss_game; BossCamera data_ov000_0236a444;
int boss_draw(int) { return 0; }
static int g_blendMode, g_blendEvy; void boss_ps1_blend(int *m, int *e) { *m = g_blendMode; *e = g_blendEvy; }
static int g_exc, g_white, g_flash;
s32 boss_exc_background(void) { return g_exc; }
s32 boss_brightness(void) { return g_white; }
void boss_camera_ps1_get(fx32 *, fx32 *, fx32 *, fx32 *, fx32 *) {}
void BossArena_ArcToCirclePos(s32, s32, s32, s32 *, s32 *, u16 *) {}
}
sr::Arena sr::g_arena[sr::kArCount];
uint8_t *sr::Arena::alloc(uint32_t, uint32_t) { return nullptr; }
static int g_flashAt, g_flashMost;
namespace sr { void ps1SprMasterBright(int z, int16_t br) { g_flash = br; if (br > g_flashMost) { g_flashMost = br; g_flashAt = z; } } }
"""


def packets(out):
    r = []
    for line in out.splitlines():
        z, *w = line.split()
        r.append((int(z), [int(x, 16) for x in w]))
    return r


def corners(w):
    """screen corners of a textured triangle or quad packet"""
    def s(v):
        return (v ^ 0x8000) - 0x8000
    return [(s(w[i] & 0xffff), s(w[i] >> 16)) for i in range(1, len(w), 2)]


# ---------------------------------------------------------------- tests
class Animations(unittest.TestCase):
    LENGTHS = [1, 2, 3, 7, 8, 9, 10, 23]

    def both_readers(self, which, frames):
        """every form and step 1..5 through both readers: the joints of `which` at the frames `frames(length)`"""
        raw = dca(self.LENGTHS, joints)
        data, cases = {}, []
        for step in range(1, 6):
            for compact in (False, True):
                data[f"d{len(cases)}"] = dani(raw, step, compact)
                cases.append((step, compact))
        rows = [(a, f, truth(f)) for a, nf in enumerate(self.LENGTHS) for f in frames(nf)]
        data["truth"] = b"".join(struct.pack("<2i60i", a, f, *v) for a, f, v in rows)
        main = r"""
int main() {
    const std::vector<uint8_t> t = slurp("truth");
    static const int WHICH[] = {@WHICH@};
    for (int c = 0; c < 10; c++) {
        char n[8]; snprintf(n, 8, "d%d", c);
        const std::vector<uint8_t> d = slurp(n);
        for (size_t o = 0; o < t.size(); o += 248) {
            const int32_t *h = (const int32_t *)(t.data() + o);
            int32_t p[4][15];
            sample(d, h[0], h[1], p);
            for (int j : WHICH) for (int k = 0; k < 15; k++) {
                const int32_t want = h[2 + j * 15 + k];
                const int tol = k >= 3 && k < 12 ? 24 : 2 + (abs(want) >> 13);
                CHECK(abs(p[j][k] - want) <= tol, "step %d%s, animation %d frame %d, joint %d value %d: %d for %d",
                      c / 2 + 1, c & 1 ? " compact" : "", h[0], h[1], j, k, p[j][k], want);
            }
        }
    }
}
""".replace("@WHICH@", ", ".join(map(str, which)))
        pm1(r"""
static void sample(const std::vector<uint8_t> &d, int a, int f, int32_t p[4][15]) {
    s_pl.dani = d.data(); s_pl.daniSz = (uint32_t)d.size(); s_pl.nAnims = le16(d.data()); s_pl.compact = le16(d.data() + 2) & 1;
    static const int32_t bind[16] = {};
    const DaniCursor c = daniCursor(a, f);
    for (unsigned j = 0; j < 4; j++) daniSampleJoint(c, j, bind, p[j], p[j] + 3, p[j] + 12);
}
""" + main, data=data)
        boss(r"""
static void sample(const std::vector<uint8_t> &d, int a, int f, int32_t p[4][15]) {
    static LocalJnt l[4];
    s_w = &g_work; s_mdls[0].nj = 4;
    memset(l, 0, sizeof l);
    sampleDani(d.data(), a, f, 0, l);
    for (int j = 0; j < 4; j++) { memcpy(p[j], l[j].t, 12); memcpy(p[j] + 3, l[j].r, 36); memcpy(p[j] + 12, l[j].s, 12); }
}
""" + main, data=data)

    @reg(64, "T-pose or stiff animation: a reader does not give the packed pose back")
    def test_REG_064_every_form_and_step(self):
        self.both_readers((0, 1, 2, 3), range)

    @reg(65, "running animation broken: a matrix channel does not give its joint back")
    def test_REG_065_matrix_channels(self):
        self.both_readers((1, 2), range)

    @reg(66, "Sonic lies down while braking: the last frame is blended past the end")
    def test_REG_066_last_frame(self):
        self.both_readers((0, 1, 2, 3), lambda n: [n - 1])

    @reg(69, "a missing animation shows a T-pose without a message")
    def test_REG_069_missing_animation(self):
        raw = bytearray(dca([1, 1, 1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))]))
        struct.pack_into("<f", raw, struct.unpack_from("<I", raw, 20 + 32 + 24)[0], 8.0)      # animation 1: 8 to the right
        extra = player_sections(bytes(raw))
        d = bytearray(extra[2][1])
        struct.pack_into("<I", d, 4 + 4 * 2, 0)                                               # animation 2 is left out
        extra[2] = ("DANI", bytes(d))
        m = Mesh(8, [(-1, (0, 0, 0))]).limb([(-1, 1, 0, 0), (1, 1, 0, 0), (-1, -1, 0, 0), (1, -1, 0, 0)], [(0, 1, 2, 3)])
        pm1(r"""
int main() {
    load();
    static DcPlayer p; p.disp_flags = 4;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    sr::pm1PlayerSetAnim(&p, 1);
    sr::pm1PlayerStep(&p, 0); sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(s_world[0][9] == 8 << 12 && !g_srAnimMissing, "animation 1 at %d", s_world[0][9]);
    sr::pm1PlayerSetAnim(&p, 2);
    sr::pm1PlayerStep(&p, 0); sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(g_srAnimMissing > 0, "no message");
    CHECK(s_world[0][9] == 8 << 12, "the bind pose instead of the last animation: %d", s_world[0][9]);
}
""", m.pak(extra))

    @reg(85, "a half-blended pose after the end of a blend")
    def test_REG_085_pose_after_a_blend(self):
        raw = dca([1, 1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        # animation 1: the same joint 8 to the right
        off = struct.unpack_from("<I", raw, 20 + 32 + 24)[0]
        raw = bytearray(raw)
        struct.pack_into("<f", raw, off, 8.0)
        m = Mesh(8, [(-1, (0, 0, 0))]).limb([(-1, 1, 0, 0), (1, 1, 0, 0), (-1, -1, 0, 0), (1, -1, 0, 0)], [(0, 1, 2, 3)])
        pm1(r"""
int main() {
    load();
    static DcPlayer p; p.disp_flags = 4;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    sr::pm1PlayerStep(&p, 0); sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(s_world[0][9] == 0, "first pose at %d", s_world[0][9]);
    p.disp_flags |= 0x400;
    sr::pm1PlayerSetAnim(&p, 1);
    int last = 0, between = 0;
    for (int i = 0; i < 12; i++) {
        sr::pm1PlayerStep(&p, 0); sr::pm1PlayerDraw(&p, 0, 0);
        const int x = s_world[0][9];
        CHECK(x >= last, "step %d goes back from %d to %d", i, last, x);
        between += x > 0 && x < 8 << 12;
        last = x;
        if (!plBlending()) CHECK(x == 8 << 12, "step %d: the blend is over and the pose is at %d of %d", i, x, 8 << 12);
    }
    CHECK(between >= 3 && !plBlending(), "%d blended poses", between);
}
""", m.pak(player_sections(bytes(raw))))


def grid(seed=3):
    """a mesh of many random faces on two joints, one mixed limb, hidden parts, all culling kinds"""
    rnd = random.Random(seed)
    m = Mesh(9, [(-1, (0, 0, 0)), (0, (6, 4, -3))])
    for i in range(24):
        cx, cy, cz = rnd.uniform(-22, 22), rnd.uniform(-16, 16), rnd.uniform(-20, 30)
        verts = [(cx + rnd.uniform(-5, 5), cy + rnd.uniform(-5, 5), cz + rnd.uniform(-5, 5),
                  rnd.randrange(2) if i % 3 == 0 else i & 1) for _ in range(rnd.choice((3, 4, 11, 16)))]
        faces = [rnd.sample(range(len(verts)), 4 if len(verts) > 3 and rnd.random() < .6 else 3) for _ in range(14)]
        m.limb(verts, faces, cull=(0, BACK, FRONT)[i // 3 % 3], default=i % 5 != 4)
    return m


DRAW = r"""
int main() {
    load();
    evalDaniLocalPose(-1, 0);
    buildPalette(nullptr);
    emitCurrentModel(0, 0, 166, 0, (50 << 9) + 200, nullptr);
    dump();
}
"""


def gpu_can_draw(p):
    """on the screen and inside the renderer's own limits (a little under the GPU's 1023 x 511)"""
    x, y = [c[0] for c in p], [c[1] for c in p]
    return (max(x) >= 0 and min(x) < 320 and max(y) >= 0 and min(y) < 240 and min(x) >= -1020 and max(x) <= 1020 and
            min(y) >= -510 and max(y) <= 510 and max(x) - min(x) < 1020 and max(y) - min(y) < 508)


def expected(m, h, cz):
    """the faces of a mesh in its bind pose through exact maths: [(limb, face, screen corners, depths)]"""
    out = []
    world = []
    for p, t in m.joints:
        world.append([a + b for a, b in zip(t, world[p] if p >= 0 else (0, 0, 0))])
    for li, (verts, faces, flags, node, default) in enumerate(m.limbs):
        for f in faces:
            pts, zs = [], []
            for i in f:
                x, y, z, pal = verts[i]
                w = world[m.palettes[pal]]
                d = cz - (z + w[2])
                zs.append(d)
                pts.append((160 + h * (x + w[0]) / d, 120 - h * (y + w[1]) / d) if d > 0.05 else None)
            out.append((li, f, pts, zs))
    return out


def area(a, b, c):
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])


class Models(unittest.TestCase):
    def picture(self, m, asm):
        return packets(pm1(DRAW, m.pak(), asm=asm))

    def against_maths(self, m, asm, limbs=None, tol=1.6):
        """every face that faces the viewer is drawn at its place, in order, and nothing else"""
        got = self.picture(m, asm)
        i = 0
        for li, f, pts, zs in expected(m, 166, 50 + 200 / 512):
            verts, _, cull, node, default = m.limbs[li]
            if not default or min(zs) * 512 < 12:
                continue
            sides = [area(*pts[:3])] + ([area(pts[1], pts[3], pts[2])] if len(f) == 4 else [])
            seen = (not cull or any(s < 0 if cull == BACK else s > 0 for s in sides)) and (not asm or gpu_can_draw(pts))
            c = corners(got[i][1]) if i < len(got) else []
            err = max(math.dist(a, b) for a, b in zip(pts, c)) if len(c) == len(f) else 9999
            # too thin to say which side it shows, too near for the GTE, or at a limit of the size check: either is right
            either = min(map(abs, sides)) < 60 or min(zs) * 512 < 100 or \
                (asm and len({gpu_can_draw([(x + a, y + b) for x, y in pts]) for a in (-1, 1) for b in (-1, 1)}) > 1)
            if err < tol and (seen or either):
                i += 1
            else:
                self.assertTrue(not seen or either, f"limb {li} face {f}: its place is {[(round(x), round(y)) for x, y in pts]}, "
                                f"the packet there is at {c}")
        self.assertEqual(i, len(got), "a packet that belongs to no face")
        return got

    @reg(70, "missing or twisted polygons: a primitive is converted to faces wrongly")
    def test_REG_070_primitives(self):
        q = [(0, 0), (1, 0), (0, 1), (1, 1)]            # one quad, Z order, counter-clockwise front
        strip = [(x, y) for x in range(4) for y in (1, 0)]
        shapes = {0: ([(0, 0), (1, 0), (0, 1), (1, 0), (1, 1), (0, 1)], 1.0), 1: (q + [(x + 2, y) for x, y in q], 2.0),
                  2: (strip, 3.0), 3: (strip, 3.0)}
        for prim, (pts, want) in shapes.items():
            verts = [(x, y, 0., 0., 0., 0, 0, 0, 0, 0, 0) for x, y in pts]
            m = {"name": "m", "textures": [], "joints": [(-1, 0, 0, *[0.] * 15)], "palette": [(0, 0, 0, 0)], "mix": [],
                 "materials": [(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0., 0., 0., 0.)], "draws": [(0, 1, 0, 0, 0, 0, 1)],
                 "strips": [(0, len(pts), prim)], "vertices": verts}
            dummy = ((0, b"x" * 16, *[0] * 15), [], [], [])
            with tempfile.TemporaryDirectory() as d, mock.patch.object(model, "_parse_dcm", lambda p: m), \
                    mock.patch.object(model, "_lod_model", lambda *a: dummy):
                (Path(d) / "m.dcm").write_bytes(b"")
                sec = dict(model.convert_models(Path(d))["sections"])
            vtx = [struct.unpack_from("<3h", sec["MVTX"], i) for i in range(0, len(sec["MVTX"]), 20)]
            one = max(v[0] for v in vtx) / max(p[0] for p in pts)
            total = 0
            for i in range(0, len(sec["MFAC"]), 8):
                n, _, _, *ix = struct.unpack_from("<BBH4B", sec["MFAC"], i)
                p = [vtx[k] for k in ix]
                for t in [p[:3]] + ([[p[1], p[3], p[2]]] if n == 4 else []):
                    a = area(*t) / one / one / 2
                    self.assertGreater(a, 0.4, f"primitive {prim}: a triangle is turned over or empty")
                    total += a
            self.assertAlmostEqual(total, want, 3, f"primitive {prim}: holes or overlaps")

    @reg(71, "holes: a quad is dropped when only its first triangle is turned away")
    def test_REG_071_folded_quad(self):
        # the first half shows its back, the second its front
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(0, 0, 0, 0), (0, 8, 0, 0), (8, 0, 0, 0), (-4, -6, 0, 0)], [(0, 1, 2, 3)], cull=BACK)
        m.limb([(0, 0, 0, 0), (0, 8, 0, 0), (8, 0, 0, 0), (9, 9, 0, 0)], [(0, 1, 2, 3)], cull=BACK)     # wholly turned away
        m.limb([(0, 0, 0, 0), (0, 8, 0, 0), (8, 0, 0, 0), (9, 9, 0, 0)], [(0, 1, 2, 3)], cull=FRONT)
        for asm in (False, True):
            got = self.picture(m, asm)
            self.assertEqual(len(got), 2, f"{'assembly' if asm else 'C++'}: {len(got)} quads of 2 drawn")

    @reg(72, "torn shoes and wrists: a face that joins two bones is drawn with one bone")
    def test_REG_072_mixed_bones(self):
        m = Mesh(9, [(-1, (0, 0, 0)), (0, (7, 5, -4)), (1, (-12, 2, 3))])
        m.limb([(-2, -2, 0, 0), (2, -2, 0, 1), (-2, 2, 0, 2), (2, 2, 0, 1), (0, 3, 1, 1), (1, 3, 1, 1), (3, 3, 1, 1)],
               [(0, 1, 2, 3), (4, 5, 6), (2, 5, 0)])
        for asm in (False, True):
            self.against_maths(m, asm)

    @reg(74, "limbs away from their joints, wrong depth or upside down; the assembly and the C++ path differ")
    def test_REG_074_assembly_equals_cpp(self):
        for seed in (3, 4, 5):
            m = grid(seed)
            cpp = [p for p in self.picture(m, False) if gpu_can_draw(corners(p[1]))]
            asm = self.against_maths(m, True)
            self.assertGreater(len(asm), 60)
            self.assertEqual(cpp, asm)

    @reg(119, "the shields' textured parts through the assembly: another picture than the C++ loop's")
    def test_REG_119_shield_parts(self):
        """the same packets, in the same order, for turned models with clear and solid parts"""
        for seed in (3, 4):
            m = grid(seed)
            m.limbs = [(v, f, c | (0x10 if i % 2 else 0), n, d) for i, (v, f, c, n, d) in enumerate(m.limbs)]
            out = []
            for asm in (False, True):
                out.append(packets(pm1("""
int main() {
    load();
    for (unsigned a = 0; a < 65536; a += 0x1555) {
        const int32_t s = dcp_sin((u16)a), c = dcp_cos((u16)a), r[9] = {c, 0, -s, 0, 4096, 0, s, 0, c};
        emitEffectModel(30, -20, 166, 0, 50 << 9, r, ~0u);
    }
    dump();
}
""", m.pak(), asm=asm)))
            cpp = [p for p in out[0] if gpu_can_draw(corners(p[1]))]
            self.assertGreater(len(cpp), 200)
            self.assertEqual({p[1][0] >> 25 & 1 for p in cpp}, {0, 1}, "clear and solid parts")
            self.assertEqual(cpp, out[1])

    @reg(73, "several hands and faces at once: hidden parts are drawn")
    def test_REG_073_visible_parts(self):
        m = Mesh(9, [(-1, (0, 0, 0))] * 4)
        for i in range(4):
            m.limb([(i * 3, 0, 0, 0), (i * 3 + 2, 0, 0, 0), (i * 3, 2, 0, 0)], [(0, 1, 2)], node=i, default=i != 2)
        self.assertEqual([p[1][2] & 0xffff for p in self.picture(m, True)], [0] * 3)
        # visibility animation 1: two frames, parts 0 and 3, then 2 only
        vis = struct.pack("<4sHHIHHI", b"DCA1", 1, 2, 0, 2, 4, 20) + bytes(32) + \
            struct.pack("<16sHHIII", b"v", 2, 4, 0, 84, 0) + bytes([0b0100_1001, 0, 0, 0])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))] * 4)
        out = pm1(r"""
int main() {
    load();
    for (int f = 0; f < 3; f++) { evalVisibility(1, f); for (int i = 0; i < 4; i++) printf("%d", s_visBits[i]); printf(" "); }
}
""", m.pak(player_sections(raw, vis=vis)))
        self.assertEqual(out.split(), ["1001", "0010", "0010"])

    @reg(76, "transparent floor: the size check drops polygons that the GPU can draw")
    def test_REG_076_size_check(self):
        rnd = random.Random(1)
        cases = [[(-400, -100), (619, -100), (-400, 400), (619, 400)], [(-1020, 0), (-10, 0), (-1020, 10), (0, 10)],
                 [(0, -510), (10, -510), (0, -4), (10, -3)], [(0, -300), (319, -300), (0, 207), (319, 207)],
                 [(-400, -100), (640, -100), (-400, 200)], [(0, -300), (9, -300), (0, 230)], [(-9, 5), (-1, 5), (-9, 9)],
                 [(319, 239), (330, 239), (319, 250)], [(320, 0), (330, 0), (320, 10)]]
        cases += [[(rnd.randint(-1024, 1023), rnd.randint(-1024, 1023)) for _ in range(rnd.choice((3, 4)))] for _ in range(400)]
        cases += [[(rnd.randint(-500, 800), rnd.randint(-250, 400)) for _ in range(rnd.choice((3, 4)))] for _ in range(400)]
        src = "".join("{%d, {%s}}," % (len(c), ", ".join(f"{x}, {y}" for x, y in c)) for c in cases)
        out = pm1(r"""
static const struct { int n; int p[8]; } T[] = {%s};
int main() {
    static const uint8_t quad[8] = {4, 0, 0, 0, 0, 1, 2, 3}, tri[8] = {3, 0, 0, 0, 0, 1, 2, 0};
    for (auto &t : T) {
        for (int k = 0; k < t.n; k++) {
            const int32_t v[2] = {(int32_t)((uint32_t)(uint16_t)t.p[k * 2] | (uint32_t)t.p[k * 2 + 1] << 16), 100};
            memcpy(mips::pad + k * 8, v, 8);
        }
        SrLimbDrawArgs a{}; a.faces = t.n == 4 ? quad : tri; a.nf = 1; a.ot = g_ot; a.cap = 100; a.zShift = 8;
        srLimbFaces(&a);
        printf("%%u ", a.prims);
    }
}
""" % src, asm=True)
        for c, drawn in zip(cases, out.split()):
            self.assertEqual(drawn == "1", gpu_can_draw(c), c)

    @reg(79, "Sonic runs the wrong way in the round arenas")
    def test_REG_079_facing(self):
        # A nose along +z must point to the right when he looks right, and to the left when he looks left. Half of the
        # turn is in the bosses' code (the offsets read here), the other half in the drawing code.
        turns = []
        for boss in (2, 3, 4):
            c = (ROOT / f"dreamcast/game/boss/boss{boss}.c").read_text()
            m = re.findall(r"if \(p->disp_flags & 1\)\s+(?:off|r) = (0x[0-9a-f]+|0);\s+else\s+(?:off|r) = (0x[0-9a-f]+|0);", c)
            self.assertEqual(len(m), 1, f"boss {boss}: the facing offsets are not where they were")
            turns += [int(v, 0) for v in m[0]]
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(0, -1, 0, 0), (0, 1, 0, 0), (0, 0, 10, 0)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        out = pm1(r"""
int main() {
    load();
    static DcPlayer p;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    static const uint16_t turns[] = {""" + ", ".join(map(str, turns)) + r"""};
    for (uint16_t t : turns) { g_turn = t; sr::pm1PlayerDrawBoss(&p); }
    dump();
}
""", m.pak(player_sections(raw)), asm=True)
        nose = [corners(w)[2][0] - corners(w)[0][0] for _, w in packets(out)]
        self.assertEqual(len(nose), 6)
        for i, x in enumerate(nose):
            side = "right" if i & 1 else "left"
            self.assertAlmostEqual(x, (1 if i & 1 else -1) * 10 * 3.2998 * 208 / 300, delta=2, msg=f"boss {2 + i // 2}, {side}")

    @reg(87, "a cached pose is used after another model has overwritten it")
    def test_REG_087_cache_after_a_menu_model(self):
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(-2, -2, 0, 0), (2, 2, 0, 0), (2, -2, 0, 0)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        away = dca([1], lambda f: [((7, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        pm1(r"""
int main() {
    load();
    static DcPlayer p; p.x = 160 << 8; p.y = 120 << 8; p.disp_flags = 0x200;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    for (int i = 0; i < 2; i++) sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(s_gteCacheValid, "no cache");
    const std::vector<uint8_t> d = slurp("d");
    s_mn3dOk = true; s_mn3d[0].dani = d.data(); s_mn3d[0].daniSz = (uint32_t)d.size(); s_mn3d[0].nAnims = 1;
    sr::Pm1MenuDesc q = {}; q.vidx = -1; q.eye[2] = 100 << 8; q.r = q.t = 256; q.f = 1000 << 8; q.vpW = 320 << 8; q.vpH = 240 << 8; q.otFar = 9;
    for (int &s : q.scale) s = 256;
    sr::pm1MenuDrawOrtho(q);
    CHECK(s_world[0][9] == 7 << 12, "the menu model's joint at %d", s_world[0][9]);
    sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(s_world[0][9] == 0, "the player stands at the menu model's joint: %d", s_world[0][9]);
}
""", m.pak(player_sections(raw)), data={"d": dani(away, 1, False)})

    @reg(84, "the player's depth jumps when his pose comes from the cache")
    def test_REG_084_depth_with_the_cache(self):
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(-2, -2, z, 0) for z in (-8, 0, 8)] + [(2, 2, z, 0) for z in (-8, 0, 8)],
                                            [(0, 1, 2), (3, 4, 5), (0, 1, 3, 4)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        out = packets(pm1(r"""
int main() {
    load();
    static DcPlayer p; p.x = 160 << 8; p.y = 120 << 8; p.disp_flags = 0x200;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    for (int i = 0; i < 3; i++) { sr::pm1PlayerDraw(&p, 0, 0); CHECK(s_gteCacheValid, "no cache"); }
    dump();
}
""", m.pak(player_sections(raw)), asm=True))
        n = len(out) // 3
        self.assertEqual(n, 3)
        self.assertEqual(out[:n], out[n:2 * n])
        self.assertEqual(out[:n], out[2 * n:])

    @reg(57, "Leaf Storm: Sonic leaves the rope he swings on")
    def test_REG_057_player_in_depth(self):
        """on the rope, the hook and the crane (0x200 clear) the player is drawn at his depth, seen from the middle of the view"""
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(-1, -1, 0, 0), (1, -1, 0, 0), (0, 2, 0, 0)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        places = [(x, y, z) for x in (100, 160, 230) for y in (80, 120, 160) for z in (-120, -40, 0, 60)]
        # rot3 0x40 turns the model to the front: its middle is 16 px under the player's place
        out = packets(pm1("""
int main() {
    load();
    static DcPlayer p; p.rot3 = 0x40;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    static const int at[][3] = {""" + ", ".join("{%d, %d, %d}" % p for p in places) + """};
    for (auto &a : at) { p.x = a[0] << 8; p.y = a[1] << 8; p.z = a[2] << 8; sr::pm1PlayerDraw(&p, 0, 0); }
    dump();
}
""", m.pak(player_sections(raw)), asm=True))
        self.assertEqual(len(out), len(places))
        dist = 50.39 * 3.2998
        for (x, y, z), pk in zip(places, out):
            pts = corners(pk[1])
            k = dist / (dist - z)
            self.assertAlmostEqual(sum(c[0] for c in pts) / 3, 160 + (x - 160) * k, delta=1.5, msg=f"x at {x, y, z}")
            self.assertAlmostEqual(sum(c[1] for c in pts) / 3, 120 + (y + 16 - 120) * k, delta=1.5, msg=f"y at {x, y, z}")
            wide = max(c[0] for c in pts) - min(c[0] for c in pts)
            self.assertAlmostEqual(wide, 2 * 3.2998 * k, delta=1.5, msg=f"size at {x, y, z}")


    @reg(56, "the second, darker player image is missing in fast moves")
    def test_REG_056_afterimage(self):
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(-1, -1, 0, 0), (1, -1, 0, 0), (0, 2, 0, 0)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        pm1("""
int main() {
    load();
    static DcPlayer p; p.x = 100 << 8; p.y = 50 << 8; p.disp_flags = 0x200;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    sr::pm1PlayerDraw(&p, 0, 0);
    CHECK(!g_list.empty() && g_replays == 0, "slow: %d second images", g_replays);
    g_after = 1;
    for (int c = 0; c < 2; c++) {
        p.chara = c; g_replays = 0;
        sr::pm1PlayerDraw(&p, 0, 0);
        CHECK(g_replays == 0, "the image takes its room before the rest of the picture");
        sr::pm1PlayerImages(100);
        CHECK(g_replays == 1 && g_replay[0] > 0, "fast: %d second images", g_replays);
        CHECK(g_replay[1] == -10 && g_replay[2] == -3, "it is %d, %d away, not at the last frame's place", g_replay[1], g_replay[2]);
        /* a light of the DS colour 0x6182 on Sonic (blue), 0x1a98 on Blaze (yellow), clipped as the DS does */
        const int t = g_replay[3], r = t & 255, g = t >> 8 & 255, b = t >> 16;
        CHECK(c ? r >= g && g > 2 * b : b > g && g > 2 * r, "character %d: colour %06x", c, t);
    }
    g_replays = 0; g_room = g_replay[0] + 99;
    sr::pm1PlayerDraw(&p, 0, 0);
    sr::pm1PlayerImages(100);
    CHECK(g_replays == 0, "REG-029: an image that does not fit is drawn");
    g_room = 7000;
    sr::pm1PlayerImages(100);
    CHECK(g_replays == 0, "an image of the picture before");
}
""", m.pak(player_sections(raw)), asm=True)

    @reg(86, "the player has no light or water tint")
    def test_REG_086_light(self):
        m = Mesh(9, [(-1, (0, 0, 0))]).limb([(-1, -1, 0, 0), (1, -1, 0, 0), (0, 2, 0, 0)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((0, 0, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        pm1("""
static DcPlayer p;
static uint32_t colour() { gpuClear(); sr::pm1PlayerDraw(&p, 0, 0); CHECK(!g_list.empty(), "not drawn"); return g_list[0]->w[0] & 0xffffff; }
int main() {
    load();
    p.x = 100 << 8; p.y = 50 << 8; p.disp_flags = 0x200;
    CHECK(sr::pm1PlayerAttach(&p), "attach");
    g_dcp_world.zone = 2; g_dcp_world.act = 0;
    CHECK(colour() == 0x808080, "dry: %06x", colour());
    p.pf |= 0x4000000;
    const uint32_t w = colour();
    CHECK((w >> 16) > (w >> 8 & 255) && (w >> 8 & 255) > (w & 255), "under water: %06x is not blue", w);
    p.pf = 0; g_dcp_world.zone = 3; g_dcp_world.act = 2;
    CHECK(colour() != 0x808080, "the lights of boss 3 change nothing");
    g_dcp_world.zone = 6;
    const uint32_t b = colour();
    CHECK(b != 0x808080, "the lights of boss 7 change nothing");
    static const uint16_t white[3] = {0x7fff, 0x7fff, 0x7fff}, none[3] = {0, 0, 0}, red[3] = {31, 31, 31};
    CHECK(sr::pm1LitTint(none, sr::kPlayerDiff, sr::kPlayerAmb) == 0, "no light: not black");
    const uint32_t r = sr::pm1LitTint(red, sr::kPlayerDiff, sr::kPlayerAmb), f = sr::pm1LitTint(white, sr::kPlayerDiff, sr::kPlayerAmb);
    CHECK(r > 0x60 && r < 0x100 && f == r * 0x10101u, "red light %06x, white light %06x", r, f);
}
""", m.pak(player_sections(raw)), asm=True)


class Bosses(unittest.TestCase):
    @reg(146, "the final boss's white-out of the arena is missing")
    def test_REG_146_final_boss_white_out(self):
        boss(r"""

int main() {
    s_pakReady = true;
    g_white = 0;
    for (int mode = 0; mode < 3; mode++) for (int evy : {0, 5, 16}) {
        g_flash = 0; g_flashAt = 0; g_blendMode = mode; g_blendEvy = evy;
        bossPs1DrawScreenFx();
        const int want = mode == 2 ? evy : 0;
        CHECK(g_flashMost == want, "mode %d, level %d: white %d", mode, evy, g_flashMost);
        CHECK(!want || (g_flashAt > 16 && g_flashAt < 120), "bucket %d is not between the arena and the HUD", g_flashAt);
        g_flashMost = 0;
    }
}
""")

    @reg(142, "a boss's defeat has no radial lines and no white flash")
    def test_REG_142_defeat_screen(self):
        # every screen pixel of both pictures shows the texel that the DS's 256 x 192 picture has there
        boss(r"""
int main() {
    alignas(4) static const uint8_t dfln[8] = {0, 0, 0, 160, 0, 0, 0, 0};
    s_pakReady = true; s_npage = s_nclut = 1; s_nsec = 1;
    memcpy(s_sec[0].tag, "DFLN", 4); s_sec[0].data = dfln; s_sec[0].size = 8;
    for (int id = 0; id < 9; id++) {
        gpuClear();
        memset(g_px, 0, sizeof g_px); memset(g_hits, 0, sizeof g_hits);
        g_exc = id;
        bossPs1DrawScreenFx();
        if (id != 6 && id != 7) { CHECK(g_list.empty(), "lines at background %d", id); continue; }
        CHECK(!g_list.empty(), "no lines at background %d", id);
        for (Packet *p : g_list) CHECK(p->z > 16 && p->z < 120, "bucket %d is not between the arena and the HUD", p->z);
        gpuRun();
        for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
            int u = x * 256 / 320, v = y * 192 / 240;
            if (id == 7) u = 255 - u;
            if (v >= 96) { v = 191 - v; u = 255 - u; }
            const Pixel &p = g_px[y][x];
            CHECK(p.drawn && p.textured && g_hits[y][x] == 1, "picture %d: %d,%d drawn %d times", id, x, y, g_hits[y][x]);
            CHECK(abs(p.u - u) <= 1 && abs(p.v - 160 - v) <= 1, "picture %d: %d,%d shows %d,%d for %d,%d", id, x, y, p.u, p.v - 160, u, v);
        }
    }
    g_exc = 0;
    for (g_white = 0; g_white <= 16; g_white++) {
        g_flash = 0;
        bossPs1DrawScreenFx();
        CHECK(g_flash == g_white, "white %d: %d", g_white, g_flash);
    }
}
""")

    QUAD = [(-20, -20, 0, 0), (20, -20, 0, 0), (-20, 20, 0, 0), (20, 20, 0, 0)]
    MATSET = r"""
static BossAnimRes g_set; static BossAnmObj g_slot;
static void play(const char *name) {
    s_camEye[2] = 200 << 12;
    CHECK(boss_ps1_matset(name, &g_set.nframes, &g_set.count) == 1, "%s is not found", name);
    CHECK(!boss_ps1_matset("nothing", &g_set.nframes, &g_set.count), "a set that is not there");
    CHECK(boss_ps1_matset(name, &g_set.nframes, &g_set.count) == 1 && g_set.count == 1, "one animation");
    g_set.loaded = 1; g_slot.res = &g_set; g_m[0].anm[1] = &g_slot;
}
static void frame(int f) {
    gpuClear(); g_slot.frame = f << 12;
    boss_model_pose(&g_m[0], nullptr); boss_model_draw(&g_m[0], 0);
}
"""

    def matset(self, bound, frames, flags=0):
        """the section MANM as the packer writes it: one set with one animation, asked for by a second name"""
        return "MANM", pack_boss._build_manm({"f.dcc": [(frames, bound)]}, [("set.nsbma", "f.dcc")], lambda i, m: (64, 64), lambda i, m: flags)

    @reg(147, "materials do not fade, change colour or change picture")
    def test_REG_147_colour_and_picture(self):
        alpha, dif = [31, 31, 16, 4, 0, 31], [0x7fff, 0x001f, 0x7fff, 0x7fff, 0x7fff, 0x03e0]
        m = Mesh(8, [(-1, (0, 0, 0))]).limb(self.QUAD, [(0, 1, 2, 3)])
        pak = m.pak([self.matset({(0, 0): {"alpha": alpha, "dif": dif, "amb": [0] * 6, "tex": [0, 0, 0, 0, 0, 9]}}, 6)])
        out = boss(self.MATSET + r"""
int main() {
    load(); play("set.nsbma");
    for (int f = 0; f < 6; f++) { frame(f); printf("%zu", g_list.size()); for (Packet *p : g_list) for (uint32_t w : p->w) printf(" %08x", w); printf("\n"); }
}
""", pak).splitlines()
        got = [[int(x, 16) for x in line.split()[1:]] for line in out]
        self.assertEqual([line.split()[0] for line in out], ["1", "1", "1", "1", "0", "1"], "drawn; alpha 0 is not")
        self.assertEqual([w[0] >> 24 for w in got if w], [0x2c, 0x2c, 0x2e, 0x2e, 0x28], "opaque, see-through, without texture")
        self.assertEqual(got[0][0] & 0xffffff, 0x808080)
        self.assertEqual(got[1][0] & 0xffff00, 0, "a red material")
        self.assertGreater(got[1][0] & 0xff, 0x70)
        self.assertEqual([got[f][4] >> 21 & 3 for f in (2, 3)], [0, 3], "a faint material is blended more weakly")
        self.assertEqual(got[5][0] & 0xffffff, 0x00ff00, "the colour of a face without texture")

    @reg(147, "textures that should scroll stand still")
    def test_REG_147_scroll(self):
        # a face of half a repeat over a texture of 64 that moves 8 texels a frame: every texel in its place, also over the edge
        m = Mesh(8, [(-1, (0, 0, 0))]).limb(self.QUAD, [(0, 1, 2, 3)], cull=0x1003)
        m.tails[0] = [struct.pack("<2h", u * 4, v * 4) for u, v in ((0, 32), (32, 32), (0, 0), (32, 0))]
        pak = m.pak([self.matset({(0, 0): {"a": [4096] * 9, "d": [4096] * 9, "e": [512 * i for i in range(9)], "f": [0] * 9}}, 9, 3)])
        pak = pak.replace(struct.pack("<BBHHHHH", 0, 0, 0, 0, 0, 256, 256), struct.pack("<BBHHHHH", 0, 0, 0, 0, 0, 64, 64), 1)
        boss(self.MATSET + r"""
int main() {
    load(); play("set.nsbma");
    for (int f = 0; f < 9; f++) {
        frame(f);
        memset(g_px, 0, sizeof g_px); memset(g_hits, 0, sizeof g_hits);
        gpuRun();
        int n = 0, x0 = 999, x1 = 0;
        for (int x = 0; x < 320; x++) if (g_px[120][x].drawn) { x0 = std::min(x0, x); x1 = std::max(x1, x); }
        for (int x = x0 + 1; x < x1; x++, n++) {
            const int want = ((x - x0) * 32 / (x1 - x0 + 1) + 8 * f) & 63;
            const int off = (g_px[120][x].u - want + 64) & 63;
            CHECK(g_px[120][x].drawn && (off <= 2 || off >= 62), "frame %d: pixel %d shows texel %d for %d", f, x - x0, g_px[120][x].u, want);
        }
        CHECK(n > 30, "frame %d: %d pixels", f, n);
    }
}
""", pak)

    @reg(121, "P19: the texture window that repeats a moving texture shows other texels, or is left on for the next face")
    def test_REG_121_moving_repeats(self):
        # a face over `span` repeats of a texture of 64 at (64, 128) of its page, moving 24 texels a frame. A limb with ready
        # texels (pack_boss.py LF_TEXELS) goes as one packet with the GPU's texture window, others are cut at the repeats. The
        # limb of ready texels starts 40 texels into a repeat
        for span, packets in ((3, 1), (5, 5)):
            m = Mesh(8, [(-1, (0, 0, 0))]).limb(self.QUAD, [(0, 1, 2, 3)], cull=0x1003)
            m.tails[0] = [struct.pack("<2h", u * 4, v * 4) for u, v in ((0, 32), (64 * span, 32), (0, 0), (64 * span, 0))]
            sections = m.sections
            if packets == 1:
                m.tails[0] = [struct.pack("<4B", u, v, 0, 0) for u, v in ((0, 32), (64 * span, 32), (0, 0), (64 * span, 0))]
                m.sections = lambda extra: [(t, d[:13] + struct.pack("<BH", 4, 40) if t == "MLIM" else d) for t, d in sections(extra)]
            pak = m.pak([self.matset({(0, 0): {"a": [4096] * 9, "d": [4096] * 9, "e": [1536 * (i % 8) for i in range(9)], "f": [0] * 9}}, 9, 3)])
            pak = pak.replace(struct.pack("<BBHHHHH", 0, 0, 0, 0, 0, 256, 256), struct.pack("<BBHHHHH", 0, 0, 0, 64, 128, 64, 64), 1)
            boss(self.MATSET + r"""
int main() {
    load(); play("set.nsbma");
    for (int f = 0; f < 8; f++) {
        frame(f);
        gpuRun();
        CHECK(!g_window, "frame %%d: the window stays on: %%05x", f, g_window);
        CHECK((int)g_list.size() <= %d + (%d > 1), "frame %%d: %%d packets", f, (int)g_list.size());
        int n = 0, x0 = 999, x1 = 0;
        for (int x = 0; x < 320; x++) if (g_px[120][x].drawn) { x0 = std::min(x0, x); x1 = std::max(x1, x); }
        for (int x = x0 + 1; x < x1; x++, n++) {
            const Pixel &p = g_px[120][x];
            const int want = ((x - x0) * 64 * %d / (x1 - x0 + 1) + 24 * f + %d) & 63, off = (p.u - want) & 63;
            CHECK(p.drawn && p.u >= 64 && p.u < 128 && p.v >= 128 && p.v < 192, "frame %%d: pixel %%d outside the texture: %%d, %%d", f, x - x0, p.u, p.v);
            CHECK(off <= 6 || off >= 58, "frame %%d: pixel %%d shows texel %%d for %%d", f, x - x0, p.u - 64, want);
        }
        CHECK(n > 30, "frame %%d: %%d pixels", f, n);
    }
}
""" % (packets, packets, span, 40 if packets == 1 else 0), pak)

    @reg(149, "materials without light are white instead of their own colour")
    def test_REG_149_own_colours(self):
        def draw(dif, lit, tails=None, extra=""):
            m = Mesh(8, [(-1, (0, 0, 0))]).limb(self.QUAD, [(0, 1, 2, 3)])
            m.mats[0] = (dif, 31 << 24 | lit)
            if tails:
                m.tails[0] = tails
            return packets(boss(r"""
int main() { load(); s_camEye[2] = 200 << 12; %s boss_model_pose(&g_m[0], nullptr); boss_model_draw(&g_m[0], 0); dump(); }
""" % extra, m.pak()))[0][1]
        w = draw(0xffffff84, 0)[0]          # A, R, G, B: the yellow of the impacts
        self.assertEqual(w >> 24, 0x2c)
        self.assertGreater(w & 0xff, (w >> 16 & 0xff) + 0x20, "the material's yellow")
        lit = draw(0xffffff84, 1 << 16, extra="g_work.lightOn = 1; g_work.light[0] = 5;")[0]
        self.assertNotEqual(lit, w, "a material in the light keeps the lit colour")
        cols = [0x001f, 0x03e0, 0x7c00, 0x7fff]
        p = draw(0xffffffff, 0, [struct.pack("<BBH", i, 0, c) for i, c in enumerate(cols)])
        self.assertEqual(p[0] >> 24, 0x3c, "painted corners are drawn shaded")
        self.assertEqual(len(p), 12)
        got = [p[i] & 0xffffff for i in (0, 3, 6, 9)]
        self.assertEqual([sum(1 << k for k in range(3) if g >> 8 * k & 0x40 or g >> 8 * k & 0x80) for g in got], [1, 2, 4, 7], [hex(g) for g in got])

    @reg(75, "jitter: a model's scale leaves too few bits of rotation")
    def test_REG_075_precision(self):
        # turned models of every scale, from the camera's distance in the arenas: each corner within a pixel of exact maths
        jobs = []
        for shift in range(5, 15):
            size = min(60, 32000 / (1 << shift))
            zoom = 60 / size
            v = [(x * size, y * size, z * size, 0) for x, y, z in ((-1, -1, 0), (1, -1, 0), (-1, 1, 0), (1, 1, .5))]
            m = Mesh(shift, [(-1, (0, 0, 0))]).limb(v, [(0, 1, 2, 3)])
            jobs.append((shift, m.pak(), struct.pack("<13d", zoom, *[c for p in v for c in p[:3]])))
        boss(r"""
static void model(const char *pak, const char *shape, int shift) {
    load(pak);
    s_camEye[2] = 260 << 12;
    double V[4][3], zoom;
    const std::vector<uint8_t> f = slurp(shape);
    memcpy(&zoom, f.data(), 8); memcpy(V, f.data() + 8, 96);
    double worst = 0;
    for (int a = 0; a < 90; a++) {
        gpuClear();
        const double t = a * 0.0137, c = cos(t), s = sin(t);
        const double R[9] = {c, s, 0, -s * c, c * c, s, s * s, -s * c, c};
        for (int i = 0; i < 9; i++) g_m[0].rot.m[i] = (int)lrint(R[i] * 4096);
        for (int i = 0; i < 3; i++) g_m[0].scale[i] = (int)lrint(zoom * 4096);
        boss_model_pose(&g_m[0], nullptr);
        CHECK(boss_model_draw(&g_m[0], 0) && g_list.size() == 1, "angle %d: not drawn", a);
        const uint32_t *w = g_list[0]->w.data();
        for (int k = 0; k < 4; k++) {
            double p[3];
            for (int i = 0; i < 3; i++) p[i] = zoom * (V[k][0] * R[i] + V[k][1] * R[3 + i] + V[k][2] * R[6 + i]);
            const double z = 260 - p[2], x = 160 + 208 * p[0] / z, y = 120 - 208 * p[1] / z;
            worst = std::max({worst, fabs(x - 0.5 - lo16(w[1 + k * 2])), fabs(y - 0.5 - (int16_t)(w[1 + k * 2] >> 16))});
        }
    }
    CHECK(worst < 1.6, "scale %d: a corner is %.2f pixels away", shift, worst);
}
int main() {
    char p[8], v[8];
    for (int s = 5; s < 15; s++) { snprintf(p, 8, "p%d", s); snprintf(v, 8, "v%d", s); model(p, v, s); }
}
""", data={k: x for s, pak, shape in jobs for k, x in ((f"p{s}", pak), (f"v{s}", shape))})

    @reg(121, "a limb in sight is left out, or its check costs without leaving any out")
    def test_REG_121_limb_balls(self):
        # the same models from many places, near and far, with and without the balls: the same packets in the same order
        m = grid(11)
        sec = dict(m.sections(()))
        pak = m.pak([("MLBB", pack_boss.limb_balls([sec["MDLH"]], [sec["MLIM"]], [sec["MVTX"]]))])
        boss(r"""
static std::vector<std::vector<uint32_t>> draw() {
    gpuClear();
    boss_ps1_model_draw_ex(&g_m[0], g_m[0].palette, &g_m[0].mdl_mtx, nullptr, 0);
    std::vector<std::vector<uint32_t>> r;
    for (Packet *p : g_list) { r.push_back(p->w); r.back().push_back((uint32_t)p->z); }
    return r;
}
static double rnd(double a, double b) { return a + (b - a) * (rand() & 0xffff) / 65536.0; }
int main() {
    load();
    int shown = 0;
    const Section *balls = findSec("MLBB");
    CHECK(balls, "no balls");
    for (int i = 0; i < 500; i++) {
        const double t = rnd(0, 6.283), u = rnd(-1.4, 1.4), c = cos(t), s = sin(t), a = cos(u), b = sin(u);
        const double R[9] = {c, s, 0, -s * a, c * a, b, s * b, -c * b, a};
        const double zoom = i % 3 == 0 ? rnd(.2, 1) : i % 3 == 1 ? rnd(1, 3) : 1;
        for (int k = 0; k < 9; k++) g_m[0].rot.m[k] = (int)lrint(R[k] * 4096);
        for (int k = 0; k < 3; k++) g_m[0].scale[k] = (int)lrint(zoom * 4096 * (i % 5 == 0 ? rnd(.5, 1.5) : 1));
        for (int k = 0; k < 3; k++) g_m[0].trans[k] = (int)lrint(rnd(-60, 60) * 4096);
        s_camEye[0] = s_camEye[1] = 0; s_camEye[2] = (int)lrint(rnd(-10, i & 1 ? 40 : 200) * 4096);
        g_m[0].posed = 0;
        boss_model_pose(&g_m[0], nullptr);
        const auto with = draw();
        char *tag = const_cast<char *>(&balls->tag[0]);
        *tag = 'X';
        const auto without = draw();
        *tag = 'M';
        CHECK(with == without, "view %d: %zu packets, %zu without the balls", i, with.size(), without.size());
        shown += !with.empty();
    }
    CHECK(shown > 125, "only %d views show anything", shown);
}
""", pak)

    @reg(121, "limbs drawn one after another by the assembly are not what the drawing code makes of each")
    def test_REG_121_limb_run(self):
        # every kind of material and limb mixed, near and far, while the colours, the lights, the blinking, the alpha and
        # the palette of the model change: drawn with srLimbRun (the model has balls) and without, the same packets
        rnd = random.Random(5)
        m = Mesh(9, [(-1, (0, 0, 0)), (0, (6, 4, -3))])
        kinds = (0, BACK, FRONT, BACK | 0x2000, 4 | BACK, 8, 16)    # (0x2000: see-through; 4, 8, 16 only tell materials apart)
        m.mats = {0: (0xffffffff, 31 << 24), BACK: (0x80ff40ff, 31 << 24 | 7 << 16 | 0x1234), FRONT: (0xff2080ff, 31 << 24 | 1 << 16),
                  BACK | 0x2000: (0xffffffff, 31 << 24), 4 | BACK: (0xffffffff, 12 << 24 | 7 << 16), 8: (0xffffffff, 0), 16: (0x4080c0ff, 31 << 24 | 7 << 16)}
        for i in range(42):
            c = [rnd.uniform(-w, w) for w in (26, 18, 40)]
            pal = i // 5 & 1
            n = rnd.choice((4, 9, 16))
            verts = [tuple(x + rnd.uniform(-9, 9) for x in c) + (rnd.randrange(2) if i % 11 == 7 else pal,) for _ in range(n)]
            faces = [rnd.sample(range(n), rnd.choice((3, 4))) for _ in range(8)]
            m.limb(verts, faces, cull=rnd.choice(kinds), node=i % 6, default=i % 5 != 4)
            m.tails[i] = [struct.pack("<BBH", rnd.randrange(256), rnd.randrange(256), rnd.randrange(0x8000)) for _ in range(n)]
        for i in range(42, 50):                 # the texture moves: ready texels, somewhere in the repeat
            c = [rnd.uniform(-w, w) for w in (26, 18, 40)]
            verts = [tuple(x + rnd.uniform(-9, 9) for x in c) + (i & 1,) for _ in range(9)]
            m.limb(verts, [rnd.sample(range(9), rnd.choice((3, 4))) for _ in range(8)], cull=0x1003, node=i % 6)
            m.tails[i] = [struct.pack("<4B", rnd.randrange(120), rnd.randrange(120), 0, 0) for _ in range(9)]
        sec = dict(m.sections(()))
        lim = bytearray(sec["MLIM"])
        for i in range(42, 50):
            struct.pack_into("<BH", lim, i * 16 + 13, 4, rnd.randrange(120) | rnd.randrange(120) << 8)
        for i in range(42):
            if i % 7:
                lim[i * 16 + 13] &= ~2      # one limb in seven is painted
        h = 2166136261
        for ch in b"p":
            h = (h ^ ch) * 16777619 & 0xffffffff
        swaps = b"".join(struct.pack("<IHBBHH", h, 0, mat, 0, file, 0) for mat, file in ((0, 1), (2, 1), (2, 2)))
        balls = pack_boss.limb_balls([sec["MDLH"]], [bytes(lim)], [sec["MVTX"]])
        full = [(t, bytes(lim) if t == "MLIM" else d) for t, d in m.sections([("MLBB", balls), ("MPLS", swaps)])]
        pak = write_pak(full, lambda d: b"".join(d[i:i + 8] + d[i + 14:i + 18] for i in range(0, len(d), 20)))
        boss(r"""
static std::vector<std::vector<uint32_t>> draw(const u8 *vis) {
    gpuClear();
    boss_ps1_model_draw_ex(&g_m[0], g_m[0].palette, &g_m[0].mdl_mtx, vis, 0);
    std::vector<std::vector<uint32_t>> r;
    for (Packet *p : g_list) { r.push_back(p->w); r.back().push_back((uint32_t)p->z); }
    return r;
}
static double rnd(double a, double b) { return a + (b - a) * (rand() & 0xffff) / 65536.0; }
int main() {
    load();
    size_t shown = 0;
    const Section *balls = findSec("MLBB");
    CHECK(balls && findSec("MPLS"), "no balls");
    for (int i = 0; i < 400; i++) {
        const double t = rnd(0, 6.283), u = rnd(-1.4, 1.4), c = cos(t), s = sin(t), a = cos(u), b = sin(u);
        const double R[9] = {c, s, 0, -s * a, c * a, b, s * b, -c * b, a};
        for (int k = 0; k < 9; k++) g_m[0].rot.m[k] = (int)lrint(R[k] * 4096);
        for (int k = 0; k < 3; k++) g_m[0].trans[k] = (int)lrint(rnd(-30, 30) * 4096);
        s_camEye[0] = s_camEye[1] = 0; s_camEye[2] = (int)lrint(rnd(0, i & 1 ? 50 : 160) * 4096);
        g_m[0].posed = 0;
        boss_model_pose(&g_m[0], nullptr);
        /* one thing at a time, and most pictures nothing */
        static const u16 light[2][3] = {{0x7fff, 0x1234, 0x03e0}, {0x001f, 0x1234, 0x03e0}};
        switch (i % 40) {
        case 3: boss_model_set_colors(g_m[0].res, 0x7c10, 0x0421, 0); break;
        case 7: boss_ps1_set_lights(light[0]); break;
        case 11: boss_ps1_set_lights(light[1]); break;
        case 14: boss_model_set_colors(g_m[0].res, 0x7c10, 0x0421, 0x7fff); break;
        case 17: boss_model_set_colors(g_m[0].res, 0x3def, 0x1084, 0); break;
        case 20: boss_ps1_set_palette(g_m[0].res, "p", 1); break;
        case 23: boss_ps1_set_palette(g_m[0].res, "p", 2); break;
        case 26: boss_ps1_set_lights(nullptr); break;
        case 29: s_w->modelAlpha[0] = 0; break;
        case 31: s_w->modelAlpha[0] = 9; break;
        case 33: s_w->modelAlpha[0] = 0xff; break;
        case 35: boss_ps1_set_palette(g_m[0].res, "p", 7); break;
        }
        u8 vis[64];
        for (int k = 0; k < 64; k++) vis[k] = (rand() >> 7 & 3) != 0;
        const u8 *v = i % 3 ? vis : nullptr;
        const auto with = draw(v);
        char *tag = const_cast<char *>(&balls->tag[0]);
        *tag = 'X';
        const auto without = draw(v);
        *tag = 'M';
        CHECK(with == without, "view %d: %zu packets, %zu without the run", i, with.size(), without.size());
        shown += with.size();
    }
    CHECK(shown > 4000, "only %zu packets in all", shown);
}
""", pak)

    @reg(121, "a pose put off to the second step of a picture is not the one its last step asked for")
    def test_REG_121_pose_put_off(self):
        m = Mesh(9, [(-1, (1, 2, 3)), (0, (10, 0, 0))]).limb([(0, 0, 0, 0), (9, 0, 0, 0), (0, 9, 0, 1)], [(0, 1, 2)])
        raw = dca([9], lambda f: [((f, 5, 5), ("q", [16384, 0, 0, 0]), (1, 1, 1)), ((-4 * f, 9, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        boss(r"""
int main() {
    load();
    const std::vector<uint8_t> a = slurp("a");
    static BossAnimRes res{}; static BossAnmObj anm{};
    res.bytes = (void *)a.data(); res.loaded = 1; res.count = 1; anm.res = &res;
    s_camEye[2] = 260 << 12;
    for (int k = 0; k < 2; k++) g_m[k].anm[0] = &anm;
    for (int f = 0; f < 8; f++) {
        anm.frame = f << 12;                       /* model 1: every pose made at once */
        boss_model_pose(&g_m[1], nullptr);
        dcm_mtx_t now, late;
        boss_model_joint_world(&g_m[1], 1, &now);
        g_srPoseLater = 1;                         /* model 0: put off, then asked for by the game or by the drawing */
        boss_model_pose(&g_m[0], nullptr);
        g_srPoseLater = 0;
        CHECK(g_m[0].posed == 2, "frame %d: not put off", f);
        boss_model_joint_world(&g_m[0], 1, &late);
        CHECK(!memcmp(&now, &late, sizeof now), "frame %d: the joint", f);
        gpuClear(); boss_model_draw(&g_m[0], 0);
        CHECK(!memcmp(g_pal[0], g_pal[1], sizeof g_pal[0]), "frame %d: the drawn pose", f);
        CHECK(g_list.size() == 1 && g_m[0].posed == 1, "frame %d: %zu packets", f, g_list.size());
    }
}
""", m.pak(), {"a": dani(raw, 1, False)})

    @reg(167, "Boss 7's rival does not blink after a hit: it is drawn in the pictures that hide it")
    def test_REG_167_rival_blinks(self):
        f = func(text("dreamcast/game/boss/boss7.c"), "static int boss7_model_draw(")
        out = run_cpp("""
#include <stdio.h>
#define BOSS_PS1_HW 1
typedef unsigned char u8; typedef unsigned short u16;
struct dcm_mtx_t {}; struct dcm_lights_t {}; struct BossModel { int posed; };
static dcm_lights_t s_lights_after; static u16 s_after_col, data_02074960[7][3][3]; static int g_drawn;
static void boss_ps1_set_lights(const u16 *) {}
static int boss_ps1_model_draw_ex(const BossModel *, const dcm_mtx_t *, const dcm_mtx_t *, const u8 *, int) { return ++g_drawn; }
""" + f + """
int main() {
    for (int posed = 0; posed < 3; posed++) { BossModel m = {posed}; g_drawn = 0; boss7_model_draw(&m, 0, 0, 0, 0, 0); printf("%d", g_drawn); }
}
""")
        self.assertEqual(out, "011")

    @reg(78, "Egg Libra broken: a joint is read after another model has overwritten the table")
    def test_REG_078_joints_of_two_models(self):
        m = Mesh(9, [(-1, (1, 2, 3)), (0, (10, 0, 0))]).limb([(0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 1)], [(0, 1, 2)])
        raw = dca([1], lambda f: [((5, 5, 5), ("q", [16384, 0, 0, 0]), (1, 1, 1)), ((-40, 9, 0), ("q", [16384, 0, 0, 0]), (1, 1, 1))])
        boss(r"""
int main() {
    load();
    const std::vector<uint8_t> d = slurp("d");
    static BossAnimRes ar; static BossAnmObj an;
    ar.bytes = (void *)d.data(); ar.loaded = 1; ar.count = 1;
    an.res = &ar; g_m[1].anm[0] = &an;
    dcm_mtx_t a, b, a2;
    boss_model_pose(&g_m[0], nullptr); boss_model_joint_world(&g_m[0], 1, &a);
    CHECK(boss_mtx_fx(&a, 3, 0) == 11 << 12, "joint of A at %d", boss_mtx_fx(&a, 3, 0));
    boss_model_pose(&g_m[1], nullptr); boss_model_joint_world(&g_m[1], 1, &b);
    CHECK(boss_mtx_fx(&b, 3, 0) == -35 << 12, "joint of B at %d", boss_mtx_fx(&b, 3, 0));
    boss_model_pose(&g_m[0], nullptr);                  /* already posed and still: returns early */
    boss_model_joint_world(&g_m[0], 1, &a2);
    CHECK(!memcmp(&a, &a2, sizeof a), "joint of A after B was posed: %d for %d", boss_mtx_fx(&a2, 3, 0), boss_mtx_fx(&a, 3, 0));
}
""", m.pak(), data={"d": dani(raw, 1, False)})

    @reg(82, "whole faces dropped close to the camera")
    def test_REG_082_near_plane(self):
        # a floor from far in front to behind the camera, then one wholly behind it, then one wholly in front
        def floor(z0, z1):
            m = Mesh(6, [(-1, (0, 0, 0))]).limb([(-60, -20, z0, 0), (60, -20, z0, 0), (-60, -20, z1, 0), (60, -20, z1, 0)],
                                                [(0, 1, 2, 3)])
            return packets(boss(r"""
int main() {
    load();
    s_camEye[2] = 100 << 12;
    boss_model_pose(&g_m[0], nullptr); boss_model_draw(&g_m[0], 0);
    dump();
}
""", m.pak()))
        self.assertTrue(floor(-200, 200), "a floor that passes under the camera is not drawn at all")
        self.assertFalse(floor(150, 200), "a floor behind the camera is drawn")
        self.assertEqual(len(floor(-200, -100)), 1, "a floor in front of the camera is one packet, drawn once")

    @reg(152, "cutscenes and boss fights are slow: floors out of sight are clipped")
    def test_REG_152_hidden_faces(self):
        # the arena's floor passes under the camera: what is to the side or behind costs its points once, no clipping
        def points(x, z0, z1):
            v, f = [], []
            for i in range(12):
                y = -20 - i
                v += [(x - 5, y, z0, 0), (x + 5, y, z0, 0), (x - 5, y, z1, 0), (x + 5, y, z1, 0)]
                f.append((i * 4, i * 4 + 1, i * 4 + 2, i * 4 + 3))
            m = Mesh(6, [(-1, (0, 0, 0))]).limb(v, f)
            out = boss(r"""
int main() {
    load();
    s_camEye[2] = 100 << 12;
    boss_model_pose(&g_m[0], nullptr);
    psyqo::GTE::Kernels::g_points = 0;
    boss_model_draw(&g_m[0], 0);
    printf("%ld %d\n", psyqo::GTE::Kernels::g_points, (int)g_list.size());
}
""", m.pak())
            return [int(q) for q in out.split()]
        for where in ((450, -200, 200), (-450, -200, 200), (0, 120, 200)):
            n, drawn = points(*where)
            self.assertEqual(drawn, 0, "it is in sight")
            self.assertLessEqual(n, 2 * 48, f"points transformed for 48 out of sight at {where}")
        self.assertGreater(points(0, -200, 200)[1], 12, "the floor under the camera is not repaired")

    @reg(150, "the final boss's sky is in bands of colour")
    def test_REG_150_eight_bit_page(self):
        m = Mesh(8, [(-1, (0, 0, 0))]).limb(self.QUAD, [(0, 1, 2, 3)])
        pak = m.pak()
        old = struct.pack("<BBHHHHH", 0, 0, 0, 0, 0, 256, 256)
        self.assertEqual(pak.count(old), 1)
        for how, bits in ((0, 0), (16, 1)):
            w = packets(boss(r"""
int main() { load(); s_camEye[2] = 200 << 12; boss_model_pose(&g_m[0], nullptr); boss_model_draw(&g_m[0], 0); dump(); }
""", pak.replace(old, old[:1] + bytes([how]) + old[2:])))[0][1]
            self.assertEqual(w[4] >> 23 & 3, bits, "the depth of the texture page")

    @reg(151, "thin dotted lines between the faces of a cutscene's sky")
    def test_REG_151_sky_seams(self):
        # skies of eight triangles round a point, some small and some far too large for the GPU: no pixel may stay empty
        m = Mesh(4, [(-1, (0, 0, 0))]).limb([(-1, 1, 0, 0), (1, 1, 0, 0), (-1, -1, 0, 0), (1, -1, 0, 0)], [(0, 1, 2, 3)])
        boss(r"""
static void put(uint8_t *v, double x, double y, double z) {
    const int16_t s[3] = {(int16_t)lrint(x * 16), (int16_t)lrint(y * 16), (int16_t)lrint(z * 16)};
    memcpy(v, s, 6);
}
int main() {
    load();
    s_camEye[2] = 200 << 12;
    srand(5);
    int split = 0, holes = 0;
    for (int n = 0; n < 60; n++) {
        gpuClear();
        boss_model_pose(&g_m[0], nullptr); boss_model_draw(&g_m[0], 0);     /* leaves its matrix loaded */
        gpuClear();
        static uint8_t v[9 * kVtxBytes];
        const double tx = (rand() % 200 - 100) / 200., ty = (rand() % 200 - 100) / 200.;
        for (int i = 0; i < 9; i++) {
            const double r = i ? (rand() % 2 ? 480 : 1000 + rand() % 600) : 0, a = (i - 1) * M_PI / 4 + (rand() % 100) / 400.;
            const double x = r * cos(a) + (i ? 0 : rand() % 60 - 30), y = r * sin(a) + (i ? 0 : rand() % 40 - 20);
            /* in front of the camera, tilted, and never nearer than 40 */
            put(v + i * kVtxBytes, x, y, std::min(160., x * tx * .4 + y * ty * .4));
        }
        s_splitSky = true; s_splitCull = 0; s_splitNear = 16; s_paint = false; s_before = 0;
        int drawn = 0;
        for (int i = 1; i <= 8; i++) {
            const uint8_t fe[8] = {3, 0, 0, 0, 0, (uint8_t)i, (uint8_t)(i % 8 + 1), 0};
            drawn += skySplitFace(v, fe, 0x24808080u, false, 0, 0);
        }
        gpuRun();
        split += drawn > 8;
        for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) holes += !g_px[y][x].drawn;
    }
    CHECK(split > 40, "only %d skies were cut", split);
    CHECK(holes == 0, "%d empty pixels", holes);
}
""", m.pak())

    @reg(83, "hands and feet through the body: too few depth steps in the transform scene")
    def test_REG_083_depth_steps(self):
        steps = func(text("ps1/render/cs3d_ps1.cpp"), "        while (s_depthFine < 7", ";\n")
        out = boss(r"""
int main() {
    int s_depthFine = 0;
    const int d = 60;                    /* the scene is about 25 units deep around a camera 60 away */
    %s
    for (int fine : {0, s_depthFine}) {
        g_boss_depth_fine = fine;
        int n = 0, last = -1;
        for (int z = 48 * 8; z <= 73 * 8; z++) { const int o = modelOtz(z, 0); CHECK(o >= last, "order"); n += o != last; last = o; }
        CHECK(last < 900, "in the sky's range: %%d", last);
        printf("%%d ", n);
    }
}
""" % steps)
        coarse, fine = map(int, out.split())
        self.assertLessEqual(coarse, 5)
        self.assertGreaterEqual(fine, 100, "depth steps for the characters")


if __name__ == "__main__":
    unittest.main()

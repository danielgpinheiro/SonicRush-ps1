"""Regression tests, level 3: the real 2D renderer files compiled for this computer, drawn by a small GPU (host/gpu.hh).

Every check looks at the pixels: which texel of which page a screen pixel shows, in which colour, in which order."""
import statistics
import struct
import unittest

from reglib import code, func, known_failure, re, reg, release, rpak, run_cpp, run_render, text

SPRITES = r"""
#include "gpu.hh"
#include "render/ps1_spr.cpp"
#include <math.h>
extern "C" {
DcpWorld g_dcp_world; ObjGlobals g_obj; ObjCamera g_obj_camera[3]; int g_ps1ModelSprites = 1; UiRes g_ui_res[UI_RES_COUNT]; s16 g_ui_bright_main;
s16 dcp_sin(u16 a) { return (s16)lround(4096 * sin((a >> 4) * M_PI / 2048)); }
s16 dcp_cos(u16 a) { return (s16)lround(4096 * cos((a >> 4) * M_PI / 2048)); }
int obj_palanim_anim(int) { return -1; }
static std::vector<ObjTrailQuad> g_trail;
int objects_trail_quads(ObjTrailQuad *q, int max) { int n = 0; for (auto &t : g_trail) if (n < max) q[n++] = t; return n; }
int ring_draw_count(void) { return 0; } int ring_draw_get(int, s32 *, s32 *, int *) { return 0; }
const ObjSprite *ring_draw_sprite(void) { return nullptr; } int ring_fx_max(void) { return 0; }
int ring_fx_get(int, const ObjSprite **) { return 0; }
static DsprImage g_img[1]; const DsprImage *spr_image(const ObjSprite *) { return g_img; }
void spr_init(ObjSprite *s, const ObjRes *r, u16 anim, u32 fl) { memset(s, 0, sizeof *s); s->res = r; s->anim = anim; s->flags = fl; }
void spr_process(ObjSprite *, void (*)(void *, const HboxEvent *), void *) {}
int ui_debug_sorted(const UiQuad ***) { return 0; } void ui_draw_tr(void) {}
static int g_resLoads, g_resFrees; static ObjRes *g_fxRes;
int obj_res_load(ObjRes *r, const char *, const char *, const char *) { g_resLoads++; if (!g_fxRes) return 1; *r = *g_fxRes; return 0; }
void obj_res_free(ObjRes *r) { g_resFrees++; r->loaded = 0; }
}
uint8_t g_srSector2k[2048];
bool sr_cdReadBlocking(uint32_t, uint32_t, void *) { return false; } bool sr_ftbFind(const char *, uint32_t *, uint32_t *) { return false; } bool sr_ftbNeed(const char *, uint32_t *, uint32_t *) { return false; }
namespace sr { bool cdPagesToVram(uint32_t, uint32_t, uint8_t *, const uint16_t *, const uint16_t *) { return false; }
void stageLendUiPage(bool) {} static bool g_cam;
bool bossCamProject24_8(int32_t x, int32_t y, int32_t z, int *sx, int *sy, int *otz, int32_t *sc) { *sx = x >> 8; *sy = y >> 8; *otz = 200 + (z >> 8); *sc = 4096; return g_cam; } }

static SprImgRec g_rec{}; static SprResRec g_res{}; static ObjRes g_ores{};
static ObjSprite sprite(int page, int u, int v, int w, int h, int ox, int oy) {
    g_rec = {(uint8_t)page, (uint8_t)u, (uint8_t)v, (uint8_t)(w - 1), (uint8_t)(h - 1), 0, 7};
    g_res = {0, 0, 1, 0, 0}; s_imgTab = &g_rec; s_ready = true;
    g_img[0].w = w; g_img[0].h = h; g_img[0].origin_x = ox; g_img[0].origin_y = oy;
    g_ores.loaded = 1; g_ores.images = g_img; g_ores.atlas = (decltype(g_ores.atlas))(void *)&g_res;
    ObjSprite s{}; s.res = &g_ores; s.sx = s.sy = 4096; return s;
}
static void draw(const ObjSprite &s, int x, int y, int camX = 0, int camY = 0, bool tint = true) {
    drawObjSpr(&s, x, y, 0, camX, camY, false, tint);
}
"""

STAGE = r"""
#include "gpu.hh"
#include "render/stage.cpp"
extern "C" {
ObjCamera g_obj_camera[3]; static ZfxLine g_lines[192];
int zonefx_bldy_level(void) { return 0; }
} namespace sr { void lowSlotStage() {} bool lowSlotIsBoss() { return false; } } extern "C" {
void zonefx_host_palettes(const uint16_t *, const uint16_t *, int) {} void zonefx_host_reinit_palettes(void) {}
void zonefx_init(struct Level *, int, int) {} void zonefx_update(void) {}
const ZfxLine *zonefx_lines(void) { return g_lines; } static int g_sky; int zonefx_sky_rows(void) { return g_sky; } const uint16_t *zonefx_palette(int) { return nullptr; }
}
/* a made-up stage: its backdrop's cell (x, y) uses character (y % 32) * 32 + x % 32 and colour row y / 32 + 2 * (x / 32),
 * so every screen pixel tells which backdrop pixel it shows */
static std::vector<uint8_t> g_bgmp;
static StagePack g_pack;
static void backdrop(int zone, int act, unsigned bw, unsigned bh, int flips = 0) {
    g_bgmp.assign(4 + bw * bh * 2, 0);
    uint16_t *m = (uint16_t *)g_bgmp.data(); m[0] = bw; m[1] = bh;
    for (unsigned y = 0; y < bh; y++) for (unsigned x = 0; x < bw; x++)
        m[2 + y * bw + x] = (uint16_t)((y % 32) * 32 + x % 32 | ((y / 32) + 2 * (x / 32)) << 12 | (flips ? ((x * 7 + y * 3) & 3) << 10 : 0));
    m[2] = 1;                                                /* character 0 is an empty cell */
    g_pack.zone = zone; g_pack.act = act; g_pack.count = 1;
    memcpy(g_pack.sections[0].tag, "BGMP", 5);
    g_pack.sections[0].data = g_bgmp.data(); g_pack.sections[0].size = g_bgmp.size();
    s_hasBgCh = s_zfxAttached = true;
}
static uint32_t g_occ[30]; static uint8_t g_solid[1024];     /* the characters of one colour: none, unless a test says so */
static void backdropRuns() { bgFindRuns((const uint16_t *)g_bgmp.data() + 2, ((uint16_t *)g_bgmp.data())[0], ((uint16_t *)g_bgmp.data())[1], g_solid); }
static void drawBackdrop(int camY = 0) { backdropRuns(); gpuClear(); drawBg(g_pack, 0, camY, 0, g_occ, g_occ); gpuRun(); }
static int bgRow(const Pixel &p) { return ((p.clut & 1) << 8) | p.v; }
static int bgCol(const Pixel &p) { return ((p.clut >> 1 & 1) << 8) | p.u; }
"""


class Sprites(unittest.TestCase):
    @reg(16, "wrong edge texels on a sprite, mirrored or not")
    def test_REG_016_every_pixel_of_a_sprite(self):
        run_render(SPRITES, r"""
int main() {
    const int sizes[] = {1, 2, 7, 8, 16, 31, 32, 63, 64, 100, 128, 200};
    for (int w : sizes) for (int h : {1, 8, 33, 128}) for (int fl = 0; fl < 4; fl++) for (int u0 : {0, 2, 254 - w}) {
        if (u0 + w > 254) continue;
        ObjSprite s = sprite(3, u0, 40, w, h, 5, 3);
        s.flags = (fl & 1 ? SPR_HFLIP : 0) | (fl & 2 ? SPR_VFLIP : 0);
        gpuClear(); draw(s, 60, 50); gpuRun();
        const int x0 = fl & 1 ? 60 - (w - 5) : 55, y0 = fl & 2 ? 50 - (h - 3) : 47;
        for (int y = 0; y < 256; y++) for (int x = 0; x < 320; x++) {
            const bool in = x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
            const Pixel &p = g_px[y][x];
            CHECK(p.drawn == in, "%dx%d flip %d: pixel %d,%d", w, h, fl, x, y);
            if (!in) continue;
            const int wu = u0 + (fl & 1 ? w - 1 - (x - x0) : x - x0), wv = 40 + (fl & 2 ? h - 1 - (y - y0) : y - y0);
            CHECK(p.v == wv, "%dx%d flip %d: row %d shows %d", w, h, fl, y - y0, p.v - 40);
            /* a mirrored picture at the page's first column cannot be exact, but must stay inside the picture */
            if ((fl & 1) && u0 == 0) CHECK(p.u < w && abs(p.u - wu) <= 1, "column %d shows %d of %d", x - x0, p.u, w);
            else CHECK(p.u == wu, "%dx%d flip %d at u %d: column %d shows %d", w, h, fl, u0, x - x0, p.u - u0);
            CHECK(p.page == (576 / 64) && p.clut == (499 << 6 | 7), "page %x colours %x", p.page, p.clut);
        }
    }
}""")

    @reg(35, "monitors without their icon: two sprite orders in one bucket")
    def test_REG_035_sprite_orders(self):
        run_render(SPRITES, r"""
int main() {
    int z[4][64];
    for (int prio = 0; prio < 4; prio++) for (int order = 0; order < 64; order++) {
        ObjSprite s = sprite(0, 0, 0, 16, 16, 0, 0);
        s.flags = (u32)prio << 17; s.order = order;
        gpuClear(); draw(s, 10, 10); z[prio][order] = g_list[0]->z;
    }
    for (int k = 1; k < 256; k++)
        CHECK(z[k / 64][k % 64] > z[(k - 1) / 64][(k - 1) % 64], "priority %d order %d is not behind the one before", k / 64, k % 64);
}""")

    @reg(42, "objects past x = 32,767 are missing")
    def test_REG_042_far_objects(self):
        run_render(SPRITES, r"""
int main() {
    for (int x : {100, 32700, 32767, 32768, 33000, 35000}) {
        ObjSprite s = sprite(0, 0, 0, 16, 16, 0, 0);
        gpuClear(); draw(s, x, 700, x - 100, 600); gpuRun();
        CHECK(g_px[100][100].drawn && !g_px[100][99].drawn, "sprite at x %d", x);
    }
}""")
        run_render(STAGE, r"""
int main() {
    static uint16_t m[2 + 600 * 2]; m[0] = 600; m[1] = 2; m[2 + 600 + 540] = 77;      /* block at x 34,560 */
    StageSection s{"LAYA", (const uint8_t *)m, sizeof m};
    CHECK(layerId(s, 600, 2, 540, 1) == 77 && layerId(s, 600, 2, 600, 0) == 0 && layerId(s, 600, 2, -1, 0) == 0, "block lookup");
}""")

    @reg(132, "the bosses' one-shot effects are missing")
    def test_REG_132_effects_in_the_arena(self):
        run_render(SPRITES, r"""
int main() {
    sprite(0, 0, 0, 16, 16, 0, 0); g_ores.n_anims = 3; g_fxRes = &g_ores; g_cam = true;
    ps1ObjectsDrawBoss(); CHECK(g_list.empty(), "something is drawn before the first effect");
    CHECK(ps1SprFx3dSpawn(nullptr, "fire", 3, 0, 0, 0, 0, 0) < 0, "an animation the sprite does not have");
    CHECK(ps1SprFx3dSpawn(nullptr, "fire", 1, 50 << 8, 60 << 8, 0, 0, 0) >= 0, "the effect is refused");
    ps1SprFx3dWater(nullptr, 100 << 8, 120 << 8, 0);
    ps1SprFx3dTick();
    gpuClear(); memset(g_px, 0, sizeof g_px); ps1ObjectsDrawBoss(); gpuRun();
    CHECK(g_list.size() == 2 && g_px[62][52].drawn && g_px[122][102].drawn, "%d effects drawn", (int)g_list.size());
    s_fx3d[0].spr.flags |= SPR_STOPPED; ps1SprFx3dTick();                          /* its animation has ended */
    gpuClear(); ps1ObjectsDrawBoss(); CHECK(g_list.size() == 1, "an ended effect stays");
    int n = 0; while (ps1SprFx3dSpawn(nullptr, "fire", 0, 0, 0, 0, 0, 0) >= 0 && n < 99) n++;
    CHECK(n < 99, "no limit");
    ps1SprFx3dFree(); gpuClear(); ps1ObjectsDrawBoss();
    CHECK(g_list.empty() && g_resFrees == g_resLoads - 0 && g_resFrees > 0, "after the act: %d drawn, %d of %d freed", (int)g_list.size(), g_resFrees, g_resLoads);
}""")

    @reg(45, "boost trail flat or too short")
    def test_REG_045_trail(self):
        run_render(SPRITES, r"""
static void apply(int *c) {                                     /* the blended colour of pixel 100,100 over c */
    unsigned mode = 0;
    for (Packet *p : g_list) for (size_t i = 0; i < p->w.size();) {
        if (p->w[i] >> 24 == 0xE1) { mode = p->w[i++] >> 5 & 3; continue; }
        const bool semi = p->w[i] >> 24 & 2; CHECK((p->w[i] >> 24 & ~2) == 0x28, "trail packet %08x", p->w[i]);
        for (int k = 0; k < 3; k++) {
            const int f = p->w[i] >> (8 * k) & 255;
            int v = !semi ? f : mode == 0 ? (c[k] + f) / 2 : mode == 1 ? c[k] + f : mode == 2 ? c[k] - f : c[k] + f / 4;
            c[k] = v < 0 ? 0 : v > 255 ? 255 : v;
        }
        i += 5;
    }
}
int main() {
    s_ready = true; static uint32_t hdr[64]; g_obj.hdr = (decltype(g_obj.hdr))hdr;
    const int bright[3] = {0x90, 0xC8, 0xF8};
    int last = 0;
    for (int a = 1; a < 32; a++) {
        ObjTrailQuad q{{90 << 8, 90 << 8, 130 << 8, 130 << 8}, {90 << 8, 130 << 8, 90 << 8, 130 << 8}, 0x7C40 /* blue */, (u8)a};
        g_trail = {q}; gpuClear(); ps1ObjectsDraw(0, 0); CHECK(!g_list.empty(), "alpha %d: nothing drawn", a);
        int c[3] = {bright[0], bright[1], bright[2]}; apply(c);
        const int f[3] = {0, 2 * 255 / 31, 255}; int want = 0, got = 0;
        for (int k = 0; k < 2; k++) { want += (bright[k] - f[k]) * a / 31; got += bright[k] - c[k]; }
        CHECK(got * 10 >= want * 5, "level %d of 31 over a bright sky: darker by %d, the original by %d", a, got, want);
        CHECK(got * 10 <= want * 14 + 240, "level %d of 31 is as strong as a full one: darker by %d, the original by %d", a, got, want);
        CHECK(got >= last - 24, "level %d is weaker than the one before", a);
        last = got;
    }
}""")

    @reg(47, "a white flash darkens the picture, fades stop at half")
    def test_REG_047_master_brightness(self):
        run_render(SPRITES, r"""
int main() {
    for (int br = -16; br <= 16; br++) for (int back : {0, 64, 128, 255}) {
        gpuClear(); ps1SprMasterBright(1, br); gpuRun();
        const Pixel &p = g_px[0][0]; int v = back;
        if (!br) { CHECK(g_list.empty(), "nothing to draw at 0"); continue; }
        CHECK(p.drawn && g_px[239][319].drawn, "brightness %d does not cover the screen", br);
        const int f = p.col & 255;
        v = !p.semi ? f : p.abr == 1 ? back + f : p.abr == 2 ? back - f : -1000;
        v = v == -1000 ? v : v < 0 ? 0 : v > 255 ? 255 : v;
        CHECK(br > 0 ? v >= back : v <= back && v >= 0, "brightness %d turns %d into %d", br, back, v);
        if (abs(br) == 16) CHECK(v == (br > 0 ? 255 : 0), "the end of the fade is %d", v);
        if (abs(br) == 8) CHECK(abs(v - (br > 0 ? back + (255 - back) / 2 : back / 2)) <= 128, "half way: %d", v);
    }
}""")

    @reg(48, "the underwater tint does not start at the water line")
    def test_REG_048_water_line(self):
        run_render(SPRITES, r"""
int main() {
    g_dcp_world.zone = 1; g_obj_camera[0].flags = 0x1000000u; g_obj_camera[0].water = 1000;
    for (int fl = 0; fl < 4; fl++) for (int y0 = 60; y0 <= 140; y0++) {            /* the line is at screen row 100 */
        ObjSprite s = sprite(2, 10, 20, 24, 32, 0, 0);
        s.flags = (fl & 1 ? SPR_HFLIP : 0) | (fl & 2 ? SPR_VFLIP : 0);
        gpuClear(); draw(s, 50 + (fl & 1 ? 24 : 0), 900 + y0 + (fl & 2 ? 32 : 0), 0, 900); gpuRun();
        for (int y = 0; y < 240; y++) {
            const Pixel &p = g_px[y][60];
            CHECK(p.drawn == (y >= y0 && y < y0 + 32) && g_hits[y][60] <= 1, "row %d of a sprite at %d", y, y0);
            if (!p.drawn) continue;
            CHECK(p.col == (y < 100 ? 0x808080u : 0x807C4Du), "row %d, line at 100: colour %06x", y, p.col);
            CHECK(p.v == 20 + (fl & 2 ? 31 - (y - y0) : y - y0), "row %d shows row %d", y - y0, p.v - 20);
        }
    }
    ObjSprite s = sprite(2, 10, 20, 24, 32, 0, 0);                                 /* rings, sparkles, the surface */
    gpuClear(); draw(s, 50, 1010, 0, 900, false); gpuRun(); CHECK(g_px[120][60].col == 0x808080, "untinted sprite");
}""")

    @reg(48, "the water surface is transparent or moves with the world")
    def test_REG_048_water_surface(self):
        run_render(SPRITES, r"""
int main() {
    static uint32_t hdr[64]; g_obj.hdr = (decltype(g_obj.hdr))hdr;
    g_dcp_world.zone = 1; g_obj_camera[0].flags = 0x1000000u; g_obj_camera[0].water = 1000;
    sprite(2, 0, 20, 64, 16, 0, 0); g_obj.res[OBJ_BAC_EFF_WATER] = g_ores; g_obj.res[OBJ_BAC_EFF_WATER].n_anims = 4;
    static Pixel first[320];
    for (int cam = 0; cam < 200; cam += 13) {
        gpuClear(); ps1ObjectsDraw(cam, 900); gpuRun();
        for (int x = 0; x < 320; x++) {
            const Pixel &p = g_px[104][x];
            CHECK(p.drawn && !p.semi && p.col == 0x808080, "camera %d: column %d is missing, transparent or tinted", cam, x);
            if (!cam) first[x] = p;
            CHECK(p.u == first[x].u, "camera %d: the surface moved with the world", cam);
        }
    }
}""")

    @reg(49, "rotated sprites skewed")
    def test_REG_049_rotated_corners(self):
        run_render(SPRITES, r"""
int main() {
    for (int rot = 0; rot < 256; rot++) for (int sc : {2048, 4096, 5000}) {
        ObjSprite s = sprite(1, 8, 8, 45, 31, 20, 9); s.rotscale = 1; s.rot = rot; s.sx = s.sy = sc;
        gpuClear(); draw(s, 160, 120); CHECK(g_list.size() == 1, "angle %d not drawn", rot);
        const auto &w = g_list[0]->w; int x[4], y[4];
        for (int k = 0; k < 4; k++) { x[k] = lo16(w[1 + 2 * k]); y[k] = lo16(w[1 + 2 * k] >> 16); }
        CHECK(x[3] == x[1] + x[2] - x[0] && y[3] == y[1] + y[2] - y[0], "angle %d: corners %d,%d %d,%d %d,%d %d,%d", rot,
              x[0], y[0], x[1], y[1], x[2], y[2], x[3], y[3]);
        gpuRun();
        for (int i = 0; i < 240; i++) for (int j = 0; j < 320; j++) if (g_px[i][j].drawn)
            CHECK(g_px[i][j].u >= 8 && g_px[i][j].u < 53 && g_px[i][j].v >= 8 && g_px[i][j].v < 39, "angle %d shows a neighbour", rot);
    }
}""")


class Stage(unittest.TestCase):
    @reg(21, "grey blocks or wrong pixels in the stage's tiles")
    def test_REG_021_block_pixels(self):
        run_render(STAGE, r"""
int main() {
    static uint8_t chr[65536]; static uint16_t blk[3 * 64], spr1[3 * 16];
    for (int i = 0; i < 65536; i++) chr[i] = 1 + (i * 31 + (i >> 8) * 7) % 255;
    for (int t = 0; t < 128; t++) blk[64 + t] = (uint16_t)(1 + (t * 37) % 1000 | (t % 4) << 10);
    /* block 2: a plain packed 2x2 group, and one whose four tiles are mirrored */
    const uint16_t plain[4] = {200, 201, 232, 233}, turned[4] = {300 | 1 << 10, 417 | 1 << 11, 35 | 3 << 10, 710 | 1 << 10};
    for (int k = 0; k < 4; k++) { blk[128 + (k >> 1) * 8 + (k & 1)] = plain[k]; blk[128 + (k >> 1) * 8 + 2 + (k & 1)] = turned[k]; }
    spr1[2] = 3;
    g_pack.numBlocks = 3; g_pack.count = 3;
    g_pack.sections[0] = {"BLKS", (uint8_t *)blk, sizeof blk}; g_pack.sections[1] = {"SPR1", (uint8_t *)spr1, sizeof spr1};
    g_pack.sections[2] = {"CHR0", chr, sizeof chr};
    s_emptyBits[0] = 1;
    static uint32_t out[1024];
    for (int b = 1; b < 3; b++) {
        /* the packet walk: every pixel from its tile, with the page in the word the GPU reads */
        const unsigned n = stageBlockC(g_pack, b, 40, 30, out, 1024);
        gpuClear(); uint32_t *p = sr::chainPrim(n + 1, 5); p[0] = kStageTexpage; memcpy(p + 1, out, n * 4); gpuRun();
        CHECK(texUploadBlock(g_pack, b, 17), "block upload");          /* the cached way: slot 17 = x 800, y 256 */
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
            const unsigned t = blk[b * 64 + (y / 8) * 8 + x / 8], c = t & 1023;
            const int u = (c % 32) * 8 + (t & 0x400 ? 7 - x % 8 : x % 8), v = (c / 32) * 8 + (t & 0x800 ? 7 - y % 8 : y % 8);
            const Pixel &q = g_px[30 + y][40 + x];
            CHECK(q.drawn && q.textured, "block %d pixel %d,%d is not drawn", b, x, y);
            CHECK((q.page & 0x1f) == 8 && (q.page >> 7 & 3) == 1, "block %d pixel %d,%d reads page %x", b, x, y, q.page);
            if ((t & 0xC00) && (c % 32 == 31 || c / 32 == 31)) continue;    /* the converter keeps these cells free */
            const bool edge = (t & 0x400 && c % 32 == 0) || (t & 0x800 && c / 32 == 0);  /* mirrored at the page's edge */
            CHECK(edge ? abs(q.u - u) <= 1 && abs(q.v - v) <= 1 : q.u == u && q.v == v, "block %d pixel %d,%d: %d,%d for %d,%d", b, x, y, q.u, q.v, u, v);
            const int got = g_vram[256 + y][800 + x / 2] >> (x & 1 ? 8 : 0) & 255;
            CHECK(got == chr[v * 256 + u], "block %d cached pixel %d,%d", b, x, y);
        }
    }
}""")

    @reg(36, "holes: more blocks on screen than cache cells")
    def test_REG_036_shared_cells(self):
        run_render(STAGE, r"""
int main() {
    static uint8_t chr[65536]; static uint16_t blk[80 * 64], map[2 + 80];
    for (int i = 0; i < 65536; i++) chr[i] = 1 + (i * 31 + (i >> 8) * 7) % 255;
    for (int b = 1; b < 80; b++) for (int t = 0; t < 64; t++) blk[b * 64 + t] = (uint16_t)(1 + (b * 131 + t * 37) % 1000 | (t + b) % 4 << 10);
    map[0] = 10; map[1] = 8; for (int i = 1; i < 80; i++) map[2 + i] = i;
    g_pack.numBlocks = 80; g_pack.count = 3;
    g_pack.sections[0] = {"BLKS", (uint8_t *)blk, sizeof blk}; g_pack.sections[1] = {"LAYA", (uint8_t *)map, sizeof map};
    g_pack.sections[2] = {"CHR0", chr, sizeof chr};
    for (int b = 1; b < 80; b++) s_blockBox[b] = 0x8000 | 7 << 6 | 7 << 9;
    memset(s_blockSlot, 0xFF, sizeof s_blockSlot);
    stageLendUiPage(true);                                          /* 24 cells, up to 30 blocks on screen */
    srand(1);
    for (int k = 0; k < 40; k++) {
        const int cx = 64 + rand() % 200, cy = 64 + rand() % 140;
        gpuClear(); stageDraw(g_pack, cx, cy, 0, false); gpuRun();
        CHECK(!g_srBlockMisses, "camera %d,%d: %d blocks without a cell", cx, cy, g_srBlockMisses);
        for (int sy = 0; sy < 240; sy += 3) for (int sx = 3; sx < 317; sx++) {
            const int x = cx + sx, y = cy + sy, b = map[2 + (y >> 6) * 10 + (x >> 6)], t = blk[b * 64 + (y / 8 % 8) * 8 + x / 8 % 8], c = t & 1023;
            const int want = chr[((c / 32) * 8 + (t & 0x800 ? 7 - y % 8 : y % 8)) * 256 + (c % 32) * 8 + (t & 0x400 ? 7 - x % 8 : x % 8)];
            const Pixel &p = g_px[sy][sx]; CHECK(p.drawn, "camera %d,%d: a hole at %d,%d", cx, cy, sx, sy);
            const int got = g_vram[((p.page >> 4 & 1) << 8) + p.v][((p.page & 15) << 6) + p.u / 2] >> (p.u & 1 ? 8 : 0) & 255;
            CHECK(got == want, "camera %d,%d: wrong pixel at %d,%d", cx, cy, sx, sy);
        }
    }
}""")

    @reg(37, "a band of the backdrop's bottom at the top of the screen")
    def test_REG_037_backdrop_rows(self):
        run_render(STAGE, r"""
int main() {
    const int maxY[9] = {48, 34, 48, 48, 48, 48, 48, 0, 48};
    for (int zone = 0; zone < 7; zone++) for (int act = 0; act < 2; act++) for (int y = 0; y <= maxY[zone]; y++) {
        backdrop(zone, act, 64, 64);
        for (int i = 0; i < 192; i++) g_lines[i] = {0, (uint16_t)(zone == 5 ? 48 : y)};
        drawBackdrop();
        int last = -1;
        for (int sy = 0; sy < 240; sy++) {
            CHECK(g_px[sy][8].drawn, "zone %d scroll %d: line %d is empty", zone + 1, y, sy);
            const int r = bgRow(g_px[sy][8]);
            CHECK(r < 256 + 48, "zone %d scroll %d: line %d shows row %d, the backdrop's bottom", zone + 1, y, sy, r);
            CHECK(last < 0 || r == last + 1 || sy <= 24, "zone %d scroll %d: line %d shows row %d after %d", zone + 1, y, sy, r, last);
            last = r;
        }
    }
}""")

    MIRRORED = r"""
int main() {
    for (int ox = 0; ox < 24; ox += 5) for (int oy = 0; oy < 16; oy += 3) {
        backdrop(2, 0, 64, 64, 1);
        for (int i = 0; i < 192; i++) g_lines[i] = {(uint16_t)(64 + ox), (uint16_t)(32 + oy)};
        drawBackdrop();
        const uint16_t *m = (const uint16_t *)g_bgmp.data() + 2;
        for (int sy = 24; sy < 200; sy++) for (int sx = 0; sx < 320; sx++) {
            const int bx = 64 + ox + sx, by = 32 + oy + sy - 24, e = m[(by >> 3) * 64 + (bx >> 3)], c = e & 1023;
            const int u = (c & 31) * 8 + (e & 0x400 ? 7 - (bx & 7) : bx & 7), v = (c >> 5) * 8 + (e & 0x800 ? 7 - (by & 7) : by & 7);
            const Pixel &p = g_px[sy][sx];
            CHECK(p.drawn && g_hits[sy][sx] == 1, "pixel %d,%d drawn %d times", sx, sy, g_hits[sy][sx]);
            const bool wrap = (!(e & 0x400) && (e & 0x800) && (c & 31) == 31) || (!(e & 0x800) && (e & 0x400) && (c >> 5) == 31);
            if (wrap != WRAP) continue;                             /* the far edge is 256, which wraps to 0: REG-133 */
            const bool edge = (e & 0x400 && !(c & 31)) || (e & 0x800 && !(c >> 5));
            CHECK(edge ? (p.u >> 3) == (u >> 3) && (p.v >> 3) == (v >> 3) : p.u == u && p.v == v, "pixel %d,%d: %d,%d for %d,%d", sx, sy, p.u, p.v, u, v);
        }
    }
}"""

    @reg(16, "mirrored backdrop tiles show a neighbour's edge")
    def test_REG_016_backdrop_tiles(self):
        run_render(STAGE, "#define WRAP 0", self.MIRRORED)

    @reg(133, "mirrored backdrop tiles in the last column or row of their page are drawn stretched")
    def test_REG_133_backdrop_tiles_at_the_page_end(self):
        run_render(STAGE, "#define WRAP 1", self.MIRRORED)

    WAVE = r"""
int main() {
    for (int wave = 1; wave <= 24; wave++) {
        backdrop(1, 0, 64, 64);
        for (int i = 0; i < 192; i++) g_lines[i] = {(uint16_t)((i + 24) / wave %% 3 * 2), 0};
        drawBackdrop();
        if (!(%s)) continue;
        for (int sy = 0; sy < LINES; sy++) for (int sx = 0; sx < 320; sx += 40)
            CHECK(g_px[sy][sx].drawn, "scroll changes every %%d rows: line %%d is black", wave, sy);
    }
}"""

    @reg(53, "black lines between wave strips")
    def test_REG_053_short_waves(self):
        run_render(STAGE, "#define LINES 208", self.WAVE % "wave <= 2 || wave == 8 || wave == 16")

    @reg(53, "black lines where wave strips are taller than 8 rows")
    def test_REG_053_tall_waves(self):
        run_render(STAGE, "#define LINES 240", self.WAVE % "true")

    def seam(self, zone):
        """how much the backdrop's colours change where it repeats, and at its strongest own edge"""
        s = rpak(release(f"iso/Z{zone}1.PAK").read_bytes())
        w, h = struct.unpack_from("<2H", s["BGMP"])
        ent = struct.unpack_from(f"<{w * h}H", s["BGMP"], 4)
        pal = struct.unpack("<256H", s["BGPL"][:512])

        def px(x, y):
            t = ent[(y >> 3) * w + (x >> 3)]
            i, j = x & 7 ^ (7 if t & 0x400 else 0), y & 7 ^ (7 if t & 0x800 else 0)
            b = s["BGCH"][((t >> 5 & 31) * 8 + j) * 128 + (t & 31) * 4 + (i >> 1)]
            n = b >> 4 if i & 1 else b & 15
            c = pal[(t >> 12) * 16 + n]
            return (c & 31, c >> 5 & 31, c >> 10 & 31) if n else None

        def step(x):
            d = [sum(abs(p - q) for p, q in zip(a, b)) for y in range(h * 8)
                 if (a := px(x, y)) and (b := px((x + 1) % (w * 8), y))]
            return statistics.mean(d) if d else 0
        steps = [step(x) for x in range(w * 8)]
        return w * 8, steps[-1], max(steps[:-1])

    @reg(38, "a seam in the backdrop")
    def test_REG_038_no_seam_in_the_other_zones(self):
        for z in (1, 3, 4, 6):
            width, seam, own = self.seam(z)
            self.assertTrue(width >= 320 + 192 or seam <= own,
                            f"zone {z}: {width} pixels wide, the step at its edge is {seam:.1f}, its strongest own edge {own:.1f}")

    @reg(38, "a seam at x = 256 in the backdrops 256 pixels wide")
    def test_REG_038_seam(self):
        """the fixed sky of zones 2, 5 and 7 fills the screen once, in its proportions, down to what scrolls below it"""
        run_render(STAGE, r"""
#include <math.h>
int main() {
    for (int zone : {1, 4, 6}) for (int flips = 0; flips < 2; flips++) for (int y0 : {0, 5, 34}) for (int n0 = 0; n0 <= 192; n0 += 12) {
        backdrop(zone, 0, 32, 64, flips); g_sky = n0;
        for (int i = 0; i < 192; i++) g_lines[i] = {(uint16_t)(i < n0 ? 0 : 77), (uint16_t)(i < n0 ? y0 : 30)};
        drawBackdrop();
        const int end = n0 == 0 ? 0 : n0 == 192 ? 240 : n0 + 24;
        for (int sy = 10; sy < 240; sy++) for (int sx = 0; sx < 320; sx++) {
            const Pixel &p = g_px[sy][sx]; CHECK(p.drawn && g_hits[sy][sx] == 1, "zone %d, %d lines: pixel %d,%d drawn %d times", zone + 1, end, sx, sy, g_hits[sy][sx]);
            if (flips) continue;                                     /* which texel: REG-133 */
            const double x = sy < end ? sx * .8 : sx + 77 & 255, y = sy < end ? y0 + sy * .8 : 30 + sy - 24;
            if (sy >= end && sy < 24) continue;
            CHECK(fabs(bgCol(p) - x) <= (sy < end ? 1.5 : 0), "zone %d, %d lines: pixel %d,%d shows column %d", zone + 1, end, sx, sy, bgCol(p));
            CHECK(fabs(bgRow(p) - y) <= (sy < end ? 1.5 : 0), "zone %d, %d lines: line %d shows %d", zone + 1, end, sy, bgRow(p));
        }
    }
}""")

    @reg(120, "the backdrop's runs of cells: another cell, a hole, or one drawn twice")
    def test_REG_120_backdrop_runs(self):
        """made-up maps of plain, solid, empty and mirrored cells, behind made-up opaque blocks, at every scroll"""
        run_render(STAGE, r"""
int main() {
    unsigned rnd = 1; auto pick = [&](unsigned n) { rnd = rnd * 1103515245u + 12345u; return (rnd >> 16) % n; };
    for (int t = 0; t < 160; t++) {
        const unsigned bw = t & 1 ? 32 : 64;
        backdrop(4, 0, bw, 64);
        uint16_t *m = (uint16_t *)g_bgmp.data() + 2;
        for (unsigned c = 0; c < 1024; c++) g_solid[c] = c % 32 >= 28 ? 0x80 | (c & 3 ? c % 4 : 0) : 0;
        for (unsigned i = 0; i < bw * 64; ) {                    /* runs of 1..40 cells of one kind */
            const unsigned kind = pick(6), c = pick(1024), pal = pick(16), len = 1 + pick(kind < 3 ? 40 : 6);
            for (unsigned k = 0; k < len && i < bw * 64; k++, i++)
                m[i] = (uint16_t)(kind == 0 ? 0 : kind == 1 ? (c & ~31u) | 28 | (c & 3) | pal << 12 :
                                  ((c + k) & 1023) | pal << 12 | (kind == 2 ? (1 + pick(3)) << 10 : 0));
        }
        for (int c = 0; c < 256; c++) s_bgRgb24[0][c] = 0x10000 + c;
        const int sx = pick(512), sy = pick(400);
        for (int i = 0; i < 192; i++) g_lines[i] = {(uint16_t)sx, (uint16_t)sy};
        uint32_t lo[30], hi[30];
        for (int r = 0; r < 30; r++) {
            const unsigned a = pick(41), b = a + pick(41 - a);
            uint64_t h = t % 4 == 0 ? 0 : t % 4 == 3 ? ~0ull : ((1ull << (b - a)) - 1) << a;
            if (pick(5) == 0) h |= 1ull << pick(40);
            lo[r] = (uint32_t)h; hi[r] = (uint32_t)(h >> 32) & 0xff;
        }
        backdropRuns(); gpuClear(); drawBg(g_pack, 0, 0, 0, lo, hi); gpuRun();
        int cells = 0;
        for (int y = 24; y < 240; y++) for (int x = 0; x < 320; x++) {
            const int bx = (x + sx) & (bw * 8 - 1), by = (y - 24 + sy) & 511;
            const unsigned e = m[(by >> 3) * bw + (bx >> 3)], c = e & 1023;
            const bool hidden = (x < 256 ? lo[y >> 3] >> (x >> 3) : hi[y >> 3] >> ((x >> 3) - 32)) & 1;
            const Pixel &p = g_px[y][x];
            const bool empty = c == 0 || g_solid[c] == 0x80;
            CHECK(g_hits[y][x] <= 1, "map %d: pixel %d,%d drawn %d times", t, x, y, g_hits[y][x]);
            if (empty) { CHECK(!p.drawn, "map %d: pixel %d,%d is an empty cell and is drawn", t, x, y); continue; }
            if (!p.drawn) { CHECK(hidden, "map %d: hole at %d,%d (cell %x)", t, x, y, e); continue; }
            cells++;
            if (g_solid[c]) continue;
            CHECK((p.u >> 3) == (c & 31) && (p.v >> 3) == (c >> 5) && p.clut == (497u << 6 | e >> 12),
                  "map %d: pixel %d,%d shows character %d of colours %x, not %d of %d", t, x, y, (p.v >> 3) * 32 + (p.u >> 3), p.clut, c, e >> 12);
            if (!(e & 0xc00)) CHECK((p.u & 7) == (bx & 7) && (p.v & 7) == (by & 7), "map %d: pixel %d,%d shows texel %d,%d", t, x, y, p.u & 7, p.v & 7);
        }
        CHECK(t % 4 == 3 || cells > 5000, "map %d: only %d pixels", t, cells);
    }
}""")

    @reg(120, "a backdrop with more runs than the table holds is not drawn")
    def test_REG_120_backdrop_table(self):
        room = int(re.search(r"kBgRuns = (\d+);  /\* the stages", text("ps1/render/stage.cpp"))[1])
        blocks = int(re.search(r"kBlocks = (\d+)u;", text("ps1/render/stage.cpp"))[1])
        for z in range(1, 8):
            for a in (1, 2):
                s = rpak(release(f"iso/Z{z}{a}.PAK").read_bytes())
                w, h = struct.unpack_from("<2H", s["BGMP"])
                ent = struct.unpack_from(f"<{w * h}H", s["BGMP"], 4)

                def one(c):
                    px = {s["BGCH"][((c >> 5) * 8 + j) * 128 + (c & 31) * 4 + i] for j in range(8) for i in range(4)}
                    b = px.pop()
                    return b & 15 if not px and b >> 4 == b & 15 else None
                solid = [one(c) for c in range(1024)]
                runs = 0
                for y in range(h):
                    before = None
                    for x, e in enumerate(ent[y * w:y * w + w]):
                        c = e & 1023
                        if c == 0:
                            now, joins = "empty", before == "empty"
                        elif solid[c] is not None:
                            now, joins = ("one", solid[c], e >> 12), before == ("one", solid[c], e >> 12)
                        else:                                   # the next picture cell must follow in the page, or go before
                            step = -1 if e & 0x400 else 1
                            now, joins = ("cell", e), before == ("cell", e - step) and c % 32 != 0
                        runs += not joins
                        before = now
                self.assertLessEqual(runs, room, f"zone {z} act {a}")
                self.assertLess(len(s["BLKS"]) // 128, blocks, f"zone {z} act {a}")

    @reg(58, "Mirage Road's heat haze is blocky")
    def test_REG_058_haze(self):
        run_render(STAGE, r"""
#include <math.h>
int main() {
    for (int t = 0; t < 96; t += 7) {
        backdrop(2, 0, 64, 64);                                  /* zonefx.c bg_zone3_lines */
        for (int i = 0; i < 192; i++) {
            const double c = 2 * M_PI * i / 24;
            g_lines[i] = {(uint16_t)(40 + (int)floor(2 * sin(2 * M_PI * t / 96 - c))), (uint16_t)(9 + (int)floor(sin(2 * M_PI * t / 144 - c)))};
        }
        drawBackdrop();
        for (int sy = 24; sy < 216; sy++) for (int sx = 0; sx < 320; sx += 7) {
            const Pixel &p = g_px[sy][sx]; const ZfxLine &l = g_lines[sy - 24];
            CHECK(p.drawn && g_hits[sy][sx] == 1, "line %d drawn %d times", sy, g_hits[sy][sx]);
            CHECK(abs(bgCol(p) - (l.x + sx)) <= 3 && abs(bgRow(p) - (l.y + sy - 24)) <= 3, "line %d: %d,%d for %d,%d", sy, bgCol(p), bgRow(p), l.x + sx, l.y + sy - 24);
        }
    }
}""")


class Menus(unittest.TestCase):
    """composition units are 640x480 on a 320x240 screen: scale 2.0 is one DS pixel per screen pixel, less drops rows"""

    def small(self, name, function=""):
        src = code(f"dreamcast/game/menus/{name}.c")
        src = re.sub(r"#if defined\(SRUSH_PS1\)(.*?)#else.*?#endif", r"\1", src, flags=re.S)
        if function:
            src = src[src.index(function):]
            src = src[:src.index("\n}\n")]
        calls = re.findall(r"mn_comp_add\(((?:[^;]|/\*.*?\*/)*?)\);", src)
        self.assertTrue(calls, f"{name}: no layout found, update this test")
        return [c for c in calls if (m := re.search(r"MNF\(([\d.]+)f\),[^,]*,[^,]*$", c)) and float(m.group(1)) < 2]

    @reg(27, "menu text cannot be read: a panel drawn at less than one pixel per pixel")
    def test_REG_027_panels_at_full_size(self):
        self.assertIn("#define MN_PS1_PANEL MNF(2.0f)", text("dreamcast/game/menus/mn_internal.h"))
        for name in ("mn_options", "mn_records", "mn_results", "mn_title", "mn_titlemenu", "mn_timeattack", "mn_tryagain"):
            self.assertEqual(self.small(name), [], name)

    @reg(143, "character select: a white box with hard edges behind the dial and the name")
    def test_REG_143_no_white_base(self):
        src = code("dreamcast/game/menus/mn_psel.c")
        src = src[src.index("static void PlayerSelect_Compose(void) {"):]
        hidden = re.findall(r"mn_comp_add\(0, MNI\(0x36\),[^;]*?, ([^,;]+), 0\);", src[src.index("#if defined(SRUSH_PS1)"):src.index("#else")])
        self.assertEqual(len(hidden), 2, "the dial and its plate were not found, update this test")
        for h in hidden:
            self.assertTrue(eval(h) & 1 << 2, f"BG2, the white base of the DS screen, is drawn (hidden layers: {h})")

    @reg(156, "character select: the figure is drawn a second time, twice as big")
    def test_REG_156_one_3d_region(self):
        run_cpp("""
#include <stdio.h>
#include <stdlib.h>
struct MnRegion { int engine, hide_bg; }; struct { int n; MnRegion r[8]; } g_mn_comp;
""" + func(text("ps1/render/mn_ps1.cpp"), "bool is3DRegion(") + """
int main() {
    /* BG0 is the 3D picture: hidden, the dial, the plate; the other screen has its own */
    g_mn_comp = {5, {{0, 1}, {0, 0}, {0, 4}, {1, 1}, {1, 0}}};
    int n = 0;
    for (int i = 0; i < 5; i++) if (is3DRegion(&g_mn_comp.r[i])) n += 1 << i;
    printf("3D regions %x\\n", n);
    return n != (1 << 1 | 1 << 4);
}""")

    @reg(28, "Battle Play's character select and the time-select box too small to read")
    def test_REG_028_two_screens_left(self):
        self.assertEqual(self.small("mn_timeselect"), [])
        # pictures only: the regions without sprites (every text of these screens is a sprite) and the dial's rows 8..0x81
        small = [c for c in self.small("mn_psel", "static void PlayerSelect_ComposeVs(void) {")
                 if not c.endswith(", 1") and not c.startswith("e, MNI(0x36), MNI(0x08), MNI(0xca), MNI(0x81),")]
        self.assertEqual(small, [])


if __name__ == "__main__":
    unittest.main()

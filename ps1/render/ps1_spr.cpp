/* P05/P09: PS1 BAC Sprite Atlas, VFS0 loader, and 1:1 Dreamcast obj_draw + ui_draw GPU backend. */
#pragma GCC optimize("O2")
#include "render/ps1_spr.hh"
#include "srbuild.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <psyqo/gpu.hh>
#include "debug_overlay.h"
#include "gpu_chain.hh"
#include "platform/cdread.hh"
#include "render/boss_ps1.hh"
#include "render/stage.hh"

extern "C" {
#include "player/dcp_player.h"
#include "objects/obj_internal.h"
#include "ui/ui_internal.h"
int ui_debug_sorted(const UiQuad ***out);
extern int g_ps1ModelSprites;
}

extern psyqo::GPU *g_ps1GPU;

namespace {

using namespace sr;

/* 14 disjoint 256x256 4bpp VRAM pages (64x256 words each), conflict-free with:
 *   FB0/FB1 (0..319, 0..495), BGCH (448..511, 0..255), Stage block cache (768..895, 0..511),
 *   3D player models (896..1023, 0..255), 3D stage gimmicks (960..1023, 256..511). */
constexpr unsigned kMaxSprPages = 14;
constexpr uint16_t kPageX[kMaxSprPages] = {320, 384, 512, 576, 640, 704, 320, 384, 448, 512, 576, 640, 704, 896};
constexpr uint16_t kPageY[kMaxSprPages] = {  0,   0,   0,   0,   0,   0, 256, 256, 256, 256, 256, 256, 256, 256};

/* CLUT slots: rows 499..504 at x=0..319 (6 rows * 20 CLUTs/row = 120 CLUTs; Leaf Storm uses 46). */
constexpr uint16_t kClutBaseY = 499;
constexpr unsigned kClutsPerRow = 20;

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
inline uint32_t xy(int x, int y) { return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x; }
inline uint32_t uv(uint32_t u, uint32_t v) { return ((v & 0xffu) << 8) | (u & 0xffu); }
/* One texture axis as the GPU walks it from the quad's first vertex (docs/ports/rsdk-common/29 §18): it samples at the
 * pixel's top-left and leaves out the far edge, so a mirrored axis at 1:1 runs start+n-1 .. start-1 (exact). Scaled or
 * rotated quads can't be exact with integer UVs: both ends stay inside the image (no neighbouring atlas texel). */
inline void uvAxis(uint32_t start, uint32_t n, bool flip, bool exact, uint32_t &a, uint32_t &b) {
    uint32_t end = start + n;
    if (end > 255u) end = 255u;
    if (!exact) {
        a = flip ? end - 1u : start;
        b = flip ? start : end - 1u;
    } else if (!flip) {
        a = start;
        b = end;
    } else {
        a = end - 1u;
        b = start ? start - 1u : start;
    }
}
/* Page 14: the time-shared UI background page (title card / results art, tools/ps1/pack_uibg.py): the stage block
 * cache's (768,0) in acts (lent while the art shows), the free boss page (960,256) in boss stages. */
constexpr unsigned kUiBgPage = 14;
uint16_t s_uiPageX = 768, s_uiPageY = 0;
/* Pages 15..18: the navigator of the boss fights (NAVI_T / NAVI_C.PAK, tools/ps1/pack_navi.py) in pages the boss leaves
 * free; its images: 0..5 = UI_RES_NAVI 1..6 (balloon, messages), 6 = image 7 (the box), from 7 on the face frames. */
constexpr unsigned kNaviPage = 15, kNaviPages = 4, kNaviClut = 60, kNaviImgs = 7 + 50;
uint16_t s_naviX[kNaviPages], s_naviY[kNaviPages];
struct NaviImg { uint8_t page, u, v, w_m1, h_m1, ox, oy, clut; };
NaviImg s_navi[kNaviImgs];
unsigned s_naviN = 0;
inline uint32_t pageAttr(unsigned p) {
    unsigned x, y;
    if (p >= kNaviPage) { x = s_naviX[p - kNaviPage]; y = s_naviY[p - kNaviPage]; }
    else if (p == kUiBgPage) { x = s_uiPageX; y = s_uiPageY; }
    else { x = kPageX[p]; y = kPageY[p]; }
    return (uint32_t)(x / 64u) | (y ? (1u << 4) : 0u);
}
inline uint32_t clutAttr(unsigned c) {
    const unsigned row = c / kClutsPerRow, col = c % kClutsPerRow;
    return ((uint32_t)(kClutBaseY + row) << 6) | (uint32_t)col;
}

struct SprResRec {
    uint32_t idHash;
    uint16_t firstImg, numImgs;
    uint16_t firstAnimClut, numAnims;
};
struct SprImgRec {
    uint8_t page, u, v, w_m1, h_m1, flags;
    uint16_t clutIdx;
};

const uint8_t *s_vfs;
uint32_t s_vfsSz;
const SprResRec *s_resTab;
const SprImgRec *s_imgTab;
const uint16_t *s_animClutTab;
uint32_t s_numRes, s_numImgs, s_numAnimCluts;
uint16_t s_gaugeCluts[7];
bool s_ready;

const SprResRec *findRes(const char *id) {
    if (!s_ready || !id || !id[0]) return nullptr;
    const uint32_t h = fnv1a(id);
    for (uint32_t i = 0; i < s_numRes; i++)
        if (s_resTab[i].idHash == h) return &s_resTab[i];
    return nullptr;
}

/* Emit a textured quad (POLY_FT4, supports arbitrary H/V flip, scale, semi-transparency, color mod). */
void emitQuadFT4(int otZ, int x0, int y0, int x1, int y1, unsigned pg, unsigned cl,
                 uint32_t u0, uint32_t v0, uint32_t u1, uint32_t v1, uint32_t bgr, bool semi, unsigned abr = 0) {
    if (x1 <= 0 || x0 >= 320 || y1 <= 0 || y0 >= g_srViewH) return;
    if (otZ < 1) otZ = 1;
    else if (otZ > 1020) otZ = 1020;
    uint32_t *p = chainPrim(9, otZ);
    if (!p) return;
    const uint32_t cmd = semi ? 0x2E000000u : 0x2C000000u;
    const uint32_t clutHi = clutAttr(cl) << 16;
    const uint32_t pageHi = (pageAttr(pg) | (semi ? ((abr & 3u) << 5) : 0u)) << 16;
    p[0] = cmd | (bgr & 0x00ffffffu);
    p[1] = xy(x0, y0); p[2] = clutHi | uv(u0, v0);
    p[3] = xy(x1, y0); p[4] = pageHi | uv(u1, v0);
    p[5] = xy(x0, y1); p[6] = uv(u0, v1);
    p[7] = xy(x1, y1); p[8] = uv(u1, v1);
}

void emitQuadFT4Free(int otZ, const int xs[4], const int ys[4], unsigned pg, unsigned cl,
                     uint32_t u0, uint32_t v0, uint32_t u1, uint32_t v1, uint32_t bgr, bool semi) {
    if ((xs[0] < 0 && xs[1] < 0 && xs[2] < 0 && xs[3] < 0) ||
        (xs[0] >= 320 && xs[1] >= 320 && xs[2] >= 320 && xs[3] >= 320) ||
        (ys[0] < 0 && ys[1] < 0 && ys[2] < 0 && ys[3] < 0) ||
        (ys[0] >= g_srViewH && ys[1] >= g_srViewH && ys[2] >= g_srViewH && ys[3] >= g_srViewH))
        return;
    if (otZ < 1) otZ = 1;
    else if (otZ > 1020) otZ = 1020;
    uint32_t *p = chainPrim(9, otZ);
    if (!p) return;
    const uint32_t cmd = semi ? 0x2E000000u : 0x2C000000u;
    const uint32_t clutHi = clutAttr(cl) << 16;
    const uint32_t pageHi = (pageAttr(pg) | (semi ? (0u << 5) : 0u)) << 16;
    /* xs/ys order: 0=TL, 1=TR, 2=BR, 3=BL -> PS1 Z-order: 0, 1, 3, 2 */
    p[0] = cmd | (bgr & 0x00ffffffu);
    p[1] = xy(xs[0], ys[0]); p[2] = clutHi | uv(u0, v0);
    p[3] = xy(xs[1], ys[1]); p[4] = pageHi | uv(u1, v0);
    p[5] = xy(xs[3], ys[3]); p[6] = uv(u0, v1);
    p[7] = xy(xs[2], ys[2]); p[8] = uv(u1, v1);
}

/* abr: the PS1 blend of a semi-transparent tile (0 B/2+F/2, 1 B+F, 2 B-F, 3 B+F/4), set by its own E1 word (a flat
 * rectangle takes the draw mode's ABR; the page base stays the BG char page the stage's tiles use). */
void emitTileFlat(int otZ, int x, int y, int w, int h, uint32_t bgr, bool semi, unsigned abr = 0) {
    if (w <= 0 || h <= 0 || x + w <= 0 || x >= 320 || y + h <= 0 || y >= g_srViewH) return;
    if (otZ < 1) otZ = 1;
    else if (otZ > 1020) otZ = 1020;
    uint32_t *p = chainPrim(semi ? 4 : 3, otZ);
    if (!p) return;
    if (semi) *p++ = 0xE1000007u | ((abr & 3u) << 5);
    p[0] = (semi ? 0x62000000u : 0x60000000u) | (bgr & 0x00ffffffu);
    p[1] = xy(x, y);
    p[2] = ((uint32_t)(uint16_t)h << 16) | (uint32_t)(uint16_t)w;
}

/* Exact DS 10-band OT mapping with all 64 OAM orders (0..63) distinct per priority:
 * BG1=1020, OBJ prio3=950..1013, LayerB=940, OBJ prio2=870..933,
 * 3D=160..860, OBJ prio1=90..153, LayerA=85, OBJ prio0=20..83, HUD=10 */
constexpr int kObjPrioZ[4] = {20, 90, 870, 950};

void drawObjSprAt(const ObjSprite *s, int32_t px, int32_t py, int vflipExtra, int32_t camX, int32_t camY,
                  bool bac3d, bool allowWaterTint) {
    if (!s || s->hidden || !s->res || !s->res->loaded) return;
    const DsprImage *img = spr_image(s);
    if (!img) return;
    const SprResRec *rr = reinterpret_cast<const SprResRec *>(s->res->atlas);
    if (!rr) return;
    const unsigned imIdx = (unsigned)(img - s->res->images);
    if (imIdx >= rr->numImgs) return;
    const SprImgRec &ir = s_imgTab[rr->firstImg + imIdx];
    const unsigned w = (unsigned)ir.w_m1 + 1u;
    const unsigned h = (unsigned)ir.h_m1 + 1u;

    unsigned cl = ir.clutIdx;
    if (s->palanim && rr->numAnims) {
        const int an = obj_palanim_anim(s->palanim);
        if (an >= 0 && (unsigned)an < rr->numAnims) {
            const uint16_t ov = s_animClutTab[rr->firstAnimClut + (unsigned)an];
            if (ov != 0xFFFFu) cl = ov;
        }
    }

    const bool hf = (s->flags & SPR_HFLIP) != 0;
    const bool vf = (((s->flags & SPR_VFLIP) != 0) ^ (vflipExtra != 0));
    const bool semi = (s->flags & 0x400u) != 0;

    int32_t sx = s->screen ? px : (px - camX);
    int32_t sy = s->screen ? py : (py - camY);
    if (s->ppos != nullptr) {
        sx += (s->ppos[0][0] >> 8);
        sy += (s->ppos[0][1] >> 8);
    }

    /* Water Palace underwater tint (ZFX_TINT_ARGB: R*0.60, G*0.97, B*1.00 -> 0x807C4D) on the part of the sprite
     * below the water line, as DC obj_draw.c spr_quad (the line splits a sprite that crosses it) */
    const uint32_t bgr = 0x808080u;
    int32_t waterSy = 0x7fff;
    if (allowWaterTint && !s->screen && g_dcp_world.zone == 1 &&
        (g_obj_camera[0].flags & 0x1000000u) && !(g_obj_camera[0].flags & 0x2000000u))
        waterSy = (int32_t)g_obj_camera[0].water - camY;

    const int prio = (int)((s->flags >> 17) & 3u);
    const int order = s->order > 63 ? 63 : (int)s->order;
    const int otZ = bac3d ? (500 + (order >> 1)) : (kObjPrioZ[prio] + order);

    const bool exact = !s->rotscale;
    uint32_t u0, u1, v0, v1;
    uvAxis(ir.u, w, hf, exact, u0, u1);
    uvAxis(ir.v, h, vf, exact, v0, v1);

    const int x0 = (int)(hf ? (sx - ((int32_t)w - img->origin_x)) : (sx - img->origin_x));
    const int y0 = (int)(vf ? (sy - ((int32_t)h - img->origin_y)) : (sy - img->origin_y));

    if (s->rotscale) {
        const u16 a16 = (u16)((u32)s->rot << 8);
        const int32_t cs = dcp_cos(a16), sn = dcp_sin(a16);
        const int32_t scx = s->sx, scy = s->sy;
        const int32_t cx[4] = {x0 - sx, x0 + (int)w - sx, x0 + (int)w - sx, x0 - sx};
        const int32_t cy[4] = {y0 - sy, y0 - sy, y0 + (int)h - sy, y0 + (int)h - sy};
        int xs[4], ys[4];
        for (int k = 0; k < 4; k++) {
            if (k == 2) continue;
            const int32_t rx = (cx[k] * scx) >> 12;
            const int32_t ry = (cy[k] * scy) >> 12;
            xs[k] = (int)(sx + ((rx * cs - ry * sn) >> 12));
            ys[k] = (int)(sy + ((rx * sn + ry * cs) >> 12));
        }
        /* the fourth corner of an exact parallelogram (D = B + C - A; rounding it on its own shears the texture
         * along the GPU's triangle diagonal, docs/ports/rsdk-common/29 §18) */
        xs[2] = xs[1] + xs[3] - xs[0];
        ys[2] = ys[1] + ys[3] - ys[0];
        emitQuadFT4Free(otZ, xs, ys, ir.page, cl, u0, v0, u1, v1, sy >= waterSy ? 0x807C4Du : bgr, semi);
        return;
    }

    if (y0 + (int)h <= waterSy) {
        emitQuadFT4(otZ, x0, y0, x0 + (int)w, y0 + (int)h, ir.page, cl, u0, v0, u1, v1, bgr, semi);
    } else if (y0 >= waterSy) {
        emitQuadFT4(otZ, x0, y0, x0 + (int)w, y0 + (int)h, ir.page, cl, u0, v0, u1, v1, 0x807C4Du, semi);
    } else {
        /* split at the line: the top `cut` screen rows show texture rows v .. v+cut-1 (vflip: the last `cut` rows) */
        const unsigned cut = (unsigned)(waterSy - y0);
        uint32_t ta, tb, ba, bb;
        if (!vf) {
            uvAxis(ir.v, cut, false, true, ta, tb);
            uvAxis(ir.v + cut, h - cut, false, true, ba, bb);
        } else {
            uvAxis(ir.v + (h - cut), cut, true, true, ta, tb);
            uvAxis(ir.v, h - cut, true, true, ba, bb);
        }
        emitQuadFT4(otZ, x0, y0, x0 + (int)w, waterSy, ir.page, cl, u0, ta, u1, tb, bgr, semi);
        emitQuadFT4(otZ, x0, waterSy, x0 + (int)w, y0 + (int)h, ir.page, cl, u0, ba, u1, bb, 0x807C4Du, semi);
    }
}

void drawObjSpr(const ObjSprite *s, int32_t px, int32_t py, int vflipExtra, int32_t camX, int32_t camY,
                bool bac3d, bool allowWaterTint = true) {
    if (s->multi != nullptr && s->n_multi > 1) {
        for (int i = 0; i < s->n_multi; i++)
            drawObjSprAt(s, s->multi[i][0], s->multi[i][1], vflipExtra, camX, camY, bac3d, allowWaterTint);
        return;
    }
    drawObjSprAt(s, px, py, vflipExtra, camX, camY, bac3d, allowWaterTint);
}

ObjSprite s_waterSpr;
int s_waterSprOk = -1;

}  // namespace

extern "C" {

int ps1_vfs_owns(const void *p) {
    if (!s_vfs || !p) return 0;
    const uintptr_t a = (uintptr_t)p;
    const uintptr_t lo = (uintptr_t)s_vfs;
    return (a >= lo && a < lo + s_vfsSz) ? 1 : 0;
}

int ps1_vfs_load(const char *path, uint8_t **out, uint32_t *size) {
    if (out) *out = nullptr;
    if (size) *size = 0;
    if (!s_vfs || s_vfsSz < 4 || !path) return -1;
    /* Strip leading "/cd/" or "./" if present */
    const char *p = path;
    if (p[0] == '/' && p[1] == 'c' && p[2] == 'd' && p[3] == '/') p += 4;
    else if (p[0] == '.' && p[1] == '/') p += 2;
    else if (p[0] == '/') p += 1;

    const uint32_t want = fnv1a(p);
    const uint32_t cnt = le32(s_vfs);
    for (uint32_t i = 0; i < cnt; i++) {
        const uint8_t *e = s_vfs + 4 + i * 12;
        if (le32(e) == want) {
            const uint32_t off = le32(e + 4), sz = le32(e + 8);
            if (off <= s_vfsSz && sz <= s_vfsSz - off) {
                if (out) *out = const_cast<uint8_t *>(s_vfs + off);
                if (size) *size = sz;
                return 0;
            }
        }
    }
    return -1;
}

int ps1_obj_draw_upload(ObjRes *r, const char *id) {
    if (!r) return 0;
    r->atlas = const_cast<SprResRec *>(findRes(id));
    return r->atlas != nullptr ? 1 : 0;
}

void ps1_obj_draw_release(ObjRes *r) {
    if (r) r->atlas = nullptr;
}

/* UIBG.BIN entry of a title-card / results background id (tools/ps1/pack_uibg.py ENTRY_IDS), -1 for others */
static int uiBgIndex(const char *id) {
    if (!id) return -1;
    if (id[0] == 'c' && id[1] == 'l' && id[2] == 'd' && id[3] == 'm' && id[4] == '_' && id[6] == 0)
        return (id[5] == '0') ? 18 : (id[5] == '1') ? 19 : -1;
    if (!(id[0] == 't' && id[1] == 'c' && id[2] == 'b' && id[3] == 'g' && id[4] == '_')) return -1;
    int n = 0;
    for (const char *c = id + 5; *c; c++) {
        if (*c < '0' || *c > '9') return -1;
        n = n * 10 + (*c - '0');
    }
    if (n >= 6 && n <= 14) return n - 6;
    if (n >= 16 && n <= 24) return n - 16 + 9;
    return -1;
}

static int s_uiBgCur = -1;
/* a new stage's VRAM replaces whatever background was loaded */
void ps1UiBgForget(void) { s_uiBgCur = -1; sr::stageLendUiPage(false); }
bool g_ps1UiBgBoss = false; /* core.cpp: the stage is a 3D boss stage (art goes to (960,256)) */

static uint8_t s_uiBgSlot; /* the picture's second CLUT slot, the first is two further */
/* `n` sectors of the picture have come: 16 rows each; row 255 carries the CLUTs, not texels */
__attribute__((optimize("Os"))) static bool uiBgSink(void *, uint8_t *data, uint32_t sec, uint32_t n) {
    sr::chainWait(); /* the GPU may still be drawing the previous frame (double-buffered chain) */
    const bool last = sec + n == 16;
    const uint32_t rows = n * 16 - (last ? 1 : 0);
    sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(data),
                           {.pos = {{.x = (int16_t)s_uiPageX, .y = (int16_t)(s_uiPageY + sec * 16)}},
                            .size = {{.w = 64, .h = (int16_t)rows}}});
    for (unsigned k = 0; last && k < 2; k++) {
        const unsigned slot = s_uiBgSlot + (k ? 0u : 2u);
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(data + rows * 128u + 32 * k),
                               {.pos = {{.x = (int16_t)((slot % kClutsPerRow) * 16u),
                                         .y = (int16_t)(kClutBaseY + slot / kClutsPerRow)}},
                                .size = {{.w = 16, .h = 1}}});
    }
    return true;
}

/* Load one background into the UI page + its CLUT slots (116..119); false if the disc has no UIBG.BIN. */
__attribute__((optimize("Os"))) static bool uiBgLoad(int idx, const char *id) {
    if (idx == s_uiBgCur) return true;
    uint32_t lba = 0, size = 0;
    if (!sr_ftbNeed("UIBG.BIN", &lba, &size) || size < (uint32_t)(idx + 1) * 32768u) return false;
    s_uiPageX = g_ps1UiBgBoss ? 960 : 768;
    s_uiPageY = g_ps1UiBgBoss ? 256 : 0;
    if (!g_ps1UiBgBoss) sr::stageLendUiPage(true);
    const bool cldm = id[0] == 'c';
    const uint32_t first = lba + (uint32_t)idx * 16u;
    s_uiBgSlot = cldm ? 116 : 117;
    /* in one read, through 4 KiB of the heap: a read of one sector costs 8 vblanks, one of 16 costs 14 (REG-173) */
    void *const ring = malloc(2 * 2048);
    bool ok = ring && sr_cdStream(first, 16, ring, 2, uiBgSink, nullptr);
    free(ring);
    if (!ring) {
        ok = true;
        for (unsigned sec = 0; ok && sec < 16; sec++)
            ok = sr_cdReadBlocking(first + sec, 1, g_srSector2k) && uiBgSink(nullptr, g_srSector2k, sec, 1);
    }
    if (!ok) return false;
    SR_DBG(sr_dbgVramMark((int)s_uiPageX, (int)s_uiPageY, 64, 256));
    s_uiBgCur = idx;
    return true;
}

int ps1_ui_res_upload(UiRes *r) {
    if (!r) return 0;
    r->atlas = const_cast<SprResRec *>(findRes(r->id));
    const int bg = uiBgIndex(r->id);
    if (r->atlas && bg >= 0 && !uiBgLoad(bg, r->id)) r->atlas = nullptr;
    return r->atlas != nullptr ? 1 : 0;
}

void ps1_ui_res_release(UiRes *r) {
    if (!r) return;
    if (r->atlas && uiBgIndex(r->id) == s_uiBgCur && s_uiBgCur >= 0) {
        s_uiBgCur = -1;
        if (!g_ps1UiBgBoss) sr::stageLendUiPage(false);
    }
    r->atlas = nullptr;
}

}  // extern "C"

namespace sr {

__attribute__((optimize("Os"))) uint32_t ps1SprUpload(const uint8_t *pak, uint32_t size) {
    s_ready = false;
    s_vfs = nullptr; s_vfsSz = 0;
    if (!pak || size < 32 || pak[0] != 'R' || pak[1] != 'P' || pak[2] != 'A' || pak[3] != 'K') return 0;
    const unsigned n = le16(pak + 6);
    const uint8_t *sppg = nullptr, *spcl = nullptr;
    uint32_t sppgSz = 0, spclSz = 0;
    uint32_t residentEnd = 0;
    bool hasVfs = false, hasStbl = false;

    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = pak + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if (off > size || len > size - off) return 0;
        if (memcmp(e, "VFS0", 4) == 0) { hasVfs = true; if (off + len > residentEnd) residentEnd = off + len; }
        else if (memcmp(e, "STBL", 4) == 0) { hasStbl = true; if (off + len > residentEnd) residentEnd = off + len; }
        else if (memcmp(e, "SPPG", 4) == 0) { sppg = pak + off; sppgSz = len; }
        else if (memcmp(e, "SPCL", 4) == 0) { spcl = pak + off; spclSz = len; }
    }
    if (!hasVfs || !hasStbl || !sppg || !spcl) return 0;

    /* Upload 4bpp pages (SPPG) to the 13 free VRAM page slots */
    const unsigned nPages = sppgSz / 32768u;
    for (unsigned i = 0; i < nPages && i < kMaxSprPages; i++) {
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(sppg + i * 32768u),
                               {.pos = {{.x = (int16_t)kPageX[i], .y = (int16_t)kPageY[i]}},
                                .size = {{.w = 64, .h = 256}}});
        SR_DBG(sr_dbgVramMark((int)kPageX[i], (int)kPageY[i], 64, 256));
    }
    /* Upload 16-color BGR555 CLUTs (SPCL) to rows 499..504 (x=0..319, 20 CLUTs/row) */
    const unsigned nCluts = spclSz / 32u;
    for (unsigned i = 0; i < nCluts && i < 120u; i++) {
        const unsigned row = i / kClutsPerRow, col = i % kClutsPerRow;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(spcl + i * 32u),
                               {.pos = {{.x = (int16_t)(col * 16u), .y = (int16_t)(kClutBaseY + row)}},
                                .size = {{.w = 16, .h = 1}}});
        SR_DBG(sr_dbgVramMark((int)(col * 16u), (int)(kClutBaseY + row), 16, 1));
    }
    return residentEnd;
}

__attribute__((optimize("Os"))) bool ps1SprBind(const uint8_t *resBuf, uint32_t resEnd) {
    s_ready = false;
    s_vfs = nullptr; s_vfsSz = 0;
    if (!resBuf || resEnd < 32 || resBuf[0] != 'R' || resBuf[1] != 'P' || resBuf[2] != 'A' || resBuf[3] != 'K') return false;
    const unsigned n = le16(resBuf + 6);
    const uint8_t *stbl = nullptr;
    uint32_t stblSz = 0;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = resBuf + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if (memcmp(e, "VFS0", 4) == 0 && off <= resEnd && len <= resEnd - off) {
            s_vfs = resBuf + off; s_vfsSz = len;
        } else if (memcmp(e, "STBL", 4) == 0 && off <= resEnd && len <= resEnd - off) {
            stbl = resBuf + off; stblSz = len;
        }
    }
    if (!s_vfs || !stbl || stblSz < 28) return false;
    s_numRes = le32(stbl + 0);
    s_numImgs = le32(stbl + 4);
    s_numAnimCluts = le32(stbl + 8);
    for (int k = 0; k < 7; k++) s_gaugeCluts[k] = le16(stbl + 12 + k * 2);
    s_resTab = reinterpret_cast<const SprResRec *>(stbl + 28);
    s_imgTab = reinterpret_cast<const SprImgRec *>(s_resTab + s_numRes);
    s_animClutTab = reinterpret_cast<const uint16_t *>(s_imgTab + s_numImgs);
    s_ready = true;
    return true;
}

__attribute__((optimize("Os"))) bool ps1SprUploadFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resDst, uint32_t resCap,
                        uint8_t *scratch32k, uint32_t *outResEnd) {
    s_ready = false;
    s_vfs = nullptr; s_vfsSz = 0;
    s_waterSprOk = -1;
    ps1UiBgForget();
    if (!resDst || !scratch32k || pakSize < 2048) return false;
    if (!sr_cdReadBlocking(pakLba, 1, scratch32k)) return false;
    if (scratch32k[0] != 'R' || scratch32k[1] != 'P' || scratch32k[2] != 'A' || scratch32k[3] != 'K') return false;

    const unsigned n = le16(scratch32k + 6);
    uint32_t resEnd = 0, sppgOff = 0, sppgSz = 0, spclOff = 0, spclSz = 0;
    bool hasVfs = false, hasStbl = false;
    for (unsigned i = 0; i < n && 32u + (i + 1u) * 16u <= 2048u; i++) {
        const uint8_t *e = scratch32k + 32u + i * 16u;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if (off > pakSize || len > pakSize - off) return false;
        if (memcmp(e, "VFS0", 4) == 0) { hasVfs = true; if (off + len > resEnd) resEnd = off + len; }
        else if (memcmp(e, "STBL", 4) == 0) { hasStbl = true; if (off + len > resEnd) resEnd = off + len; }
        else if (memcmp(e, "SPPG", 4) == 0) { sppgOff = off; sppgSz = len; }
        else if (memcmp(e, "SPCL", 4) == 0) { spclOff = off; spclSz = len; }
    }
    const uint32_t resAligned = (resEnd + 2047u) & ~2047u;
    if (!hasVfs || !hasStbl || !sppgSz || !spclSz || resAligned > resCap) return false;

    if (!sr_cdReadBlocking(pakLba, resAligned >> 11, resDst)) return false;

    const unsigned nPages = sppgSz / 32768u;
    if (!sr::cdPagesToVram(pakLba + (sppgOff >> 11), nPages < kMaxSprPages ? nPages : kMaxSprPages, scratch32k, kPageX,
                           kPageY))
        return false;
    for (unsigned i = 0; i < nPages && i < kMaxSprPages; i++)
        SR_DBG(sr_dbgVramMark((int)kPageX[i], (int)kPageY[i], 64, 256));

    const uint32_t clSectors = (spclSz + 2047u) >> 11;
    if (clSectors == 0 || clSectors > 16) return false;
    if (!sr_cdReadBlocking(pakLba + (spclOff >> 11), clSectors, scratch32k)) return false;
    const unsigned nCluts = spclSz / 32u;
    for (unsigned i = 0; i < nCluts && i < 120u; i++) {
        const unsigned row = i / kClutsPerRow, col = i % kClutsPerRow;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k + i * 32u),
                               {.pos = {{.x = (int16_t)(col * 16u), .y = (int16_t)(kClutBaseY + row)}},
                                .size = {{.w = 16, .h = 1}}});
        SR_DBG(sr_dbgVramMark((int)(col * 16u), (int)(kClutBaseY + row), 16, 1));
    }
    if (outResEnd) *outResEnd = resAligned;
    return ps1SprBind(resDst, resEnd);
}

void ps1NaviForget() { s_naviN = 0; }

__attribute__((optimize("Os"))) bool ps1NaviFromCd(int chara, int lang, const uint16_t *px, const uint16_t *py,
                                                    unsigned pages, uint8_t *scratch32k) {
    uint32_t lba = 0, size = 0;
    s_naviN = 0;
    if (!sr_ftbNeed(chara ? "NAVI_C.PAK" : "NAVI_T.PAK", &lba, &size) || !sr_cdReadBlocking(lba, 1, scratch32k)) return false;
    if (memcmp(scratch32k, "NVBF", 4) != 0) return false;
    const uint8_t *h = scratch32k + 4;
    if (le16(h + 6) > pages) h += 8;          /* the final boss: the variant with fewer faces */
    const unsigned table = le16(h), langs = le16(h + 2), common = le16(h + 4), n = le16(h + 6);
    if (n > pages || n > kNaviPages) return false;
    for (unsigned i = 0; i < n; i++) { s_naviX[i] = px[i]; s_naviY[i] = py[i]; SR_DBG(sr_dbgVramMark(px[i], py[i], 64, 256)); }
    if (!cdPagesToVram(lba + langs + 16u * (unsigned)lang, 1, scratch32k, px, py) ||
        !cdPagesToVram(lba + common, n - 1, scratch32k, px + 1, py + 1) || !sr_cdReadBlocking(lba + table, 1, scratch32k))
        return false;
    const unsigned imgs = scratch32k[0], cluts = scratch32k[1];
    if (imgs > kNaviImgs || kNaviClut + cluts > 116u) return false;      /* 116..119: the title card's */
    memcpy(s_navi, scratch32k + 4, imgs * sizeof(NaviImg));
    for (unsigned i = 0; i < cluts; i++) {
        const unsigned c = kNaviClut + i;
        gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k + 4 + imgs * sizeof(NaviImg) + 32u * i),
                      {.pos = {{.x = (int16_t)(c % kClutsPerRow * 16u), .y = (int16_t)(kClutBaseY + c / kClutsPerRow)}},
                       .size = {{.w = 16, .h = 1}}});
    }
    s_naviN = imgs;
    return true;
}

void ps1ObjectsDraw(int32_t camX, int32_t camY, int view) {
    if (!s_ready || !g_obj.hdr) return;

    /* 1. All live stage objects, enemies, gimmicks, effects, decorations */
    for (Obj *o = g_obj.head; o; o = o->next) {
        if (!o->used || (o->h.obj_flags & 4)) continue;
        const bool is3d = (o->bac3d != 0);
        /* DC obj_draw: the ring sparkles (ring BAC), 3D stand-ins and model objects stay untinted underwater */
        const bool isModel = o->model != nullptr || (o->kind == OBJK_GIMMICK && o->prm && o->prm->type == 0x7a);
        const bool tint = !is3d && !isModel && !(o->has_spr && o->spr.res == &g_obj.res[OBJ_BAC_RING]);
        if (o->has_sprA) drawObjSpr(&o->sprA, o->sprA.x, o->sprA.y, 0, camX, camY, false, tint);
        const bool suppressStandIn = (!g_ps1ModelSprites && o->model != nullptr);
        if (o->has_spr && !suppressStandIn && (is3d || !(o->spr.flags & 0x80000u))) {
            const bool alt = view >= 0 && o->has_vs_alt && !(o->vs_touched & (1 << view));
            drawObjSpr(alt ? &o->vs_alt : &o->spr, o->spr.x, o->spr.y, 0, camX, camY, is3d, tint);
        }
        for (int i = 0; i < o->n_xspr; i++) {
            const ObjSprite *xs = o->xspr[i];
            if (!xs || !xs->res) continue;
            drawObjSpr(xs, xs->x, xs->y, 0, camX, camY, false, tint);
        }
    }

    /* 1b. Water Palace animated water surface (ac_eff_water.bac anim 3 every 0x40 px along water line) */
    if (g_dcp_world.zone == 1 && (g_obj_camera[0].flags & 0x1000000u) && !(g_obj_camera[0].flags & 0x2000000u)) {
        if (s_waterSprOk < 0) {
            s_waterSprOk = 0;
            if (g_obj.res[OBJ_BAC_EFF_WATER].loaded && g_obj.res[OBJ_BAC_EFF_WATER].n_anims > 3) {
                spr_init(&s_waterSpr, &g_obj.res[OBJ_BAC_EFF_WATER], 3, SPR_LOOP); /* DC: opaque, OAM prio 0 */
                s_waterSpr.order = 0x15;
                s_waterSprOk = 1;
            }
        }
        if (s_waterSprOk) {
            if (view <= 0) spr_process(&s_waterSpr, nullptr, nullptr);
            /* DC zonefx water_surface: screen-fixed copies at cam - 0x20 + n * 0x40 over the view, drawn when the line
             * is within 3 px of the view */
            const int32_t wy = (int32_t)g_obj_camera[0].water;
            const int32_t sy = wy - camY;
            if (sy >= -3 && sy <= g_srViewH + 3) {
                for (int32_t x = -0x20; x < 320; x += 0x40)
                    drawObjSprAt(&s_waterSpr, camX + x, wy, 0, camX, camY, false, false);
            }
        }
    }

    /* 2. Boost ribbon trail (EffTrail_Draw: semi-transparent colored quads behind Sonic) */
    ObjTrailQuad tq[48];
    const int nq = objects_trail_quads(tq, view >= 0 ? 48 : 24); /* DC asks for 24; both players' in a battle */
    for (int i = 0; i < nq; i++) {
        if (view >= 0) {
            const int32_t x = (tq[i].x[0] >> 8) - camX, y = (tq[i].y[0] >> 8) - camY;
            if (x < -128 || x > 448 || y < -128 || y > 368) continue; /* the rival's, elsewhere */
        }
        const u16 c = tq[i].bgr555;
        uint32_t r = ((c & 0x1fu) * 255u) / 31u;
        uint32_t g = (((c >> 5) & 0x1fu) * 255u) / 31u;
        uint32_t b = (((c >> 10) & 0x1fu) * 255u) / 31u;
        /* DC: polygon alpha a/31, B(1-a) + F a. PS1 has fixed blends: a >= 24 opaque, a >= 12 B/2+F/2; the faint
         * end takes two quads, B - a(K-F) then + a(F-K), with K a middling bright background. Adding a F alone (as
         * it was) shows nothing on a light sky: the ribbon looked about half as long (RV-96). */
        const int a = tq[i].alpha & 0x1f;
        if (a == 0) continue;
        uint32_t v[4];
        /* ObjTrailQuad is already in strip Z-order: 0=node.b, 1=node.a, 2=next.b, 3=next.a */
        for (int k = 0; k < 4; k++) v[k] = xy((tq[i].x[k] >> 8) - camX, (tq[i].y[k] >> 8) - camY);
        if (a >= 12) {
            uint32_t *p = chainPrim(6, 540);
            if (!p) break;
            p[0] = 0xE1000007u; /* blend mode 0 for the flat quad; page base kept at the BG page */
            p[1] = 0x28000000u | (a >= 24 ? 0u : 0x02000000u) | (b << 16) | (g << 8) | r; /* POLY_F4 */
            for (int k = 0; k < 4; k++) p[2 + k] = v[k];
            continue;
        }
        uint32_t sub = 0, add = 0;
        const int f[3] = {(int)r, (int)g, (int)b};
        for (int k = 0; k < 3; k++) {
            const int d = (f[k] - 0xA0) * a / 31;
            if (d < 0) sub |= (uint32_t)-d << (8 * k);
            else add |= (uint32_t)d << (8 * k);
        }
        uint32_t *p = chainPrim(12, 540);
        if (!p) break;
        p[0] = 0xE1000047u; /* B - F */
        p[1] = 0x2A000000u | sub;
        p[6] = 0xE1000027u; /* B + F */
        p[7] = 0x2A000000u | add;
        for (int k = 0; k < 4; k++) p[2 + k] = p[8 + k] = v[k];
    }

    /* 3. Spinning world rings + scattered rings (never tinted underwater, matching DS) */
    const ObjSprite *rs = ring_draw_sprite();
    if (rs) {
        const int nr = ring_draw_count();
        for (int i = 0; i < nr; i++) {
            s32 rx, ry; int vf;
            if (ring_draw_get(i, &rx, &ry, &vf))
                drawObjSpr(rs, rx >> 8, ry >> 8, vf, camX, camY, false, false);
        }
    }

    /* 4. Ring pickup sparkles */
    const int nfx = ring_fx_max();
    for (int i = 0; i < nfx; i++) {
        const ObjSprite *fs = nullptr;
        if (ring_fx_get(i, &fs) && fs)
            drawObjSpr(fs, fs->x, fs->y, 0, camX, camY, false, false);
    }
}

namespace {
constexpr unsigned kFx3dRes = 5, kFx3dMax = 8; /* Boss 7 uses 4 of them, Water Palace's boss 1 */
struct Fx3d {
    ObjSprite spr; /* res: used */
    s32 x, y, z;
};
ObjRes s_fxRes[kFx3dRes];
Fx3d s_fx3d[kFx3dMax];
}  // namespace

__attribute__((optimize("Os"))) int ps1SprFx3dSpawn(void *, const char *bac, s32 anim, s32 x, s32 y, s32 z, u32 flags, s32) {
    ObjRes *r = s_fxRes;
    while (r < s_fxRes + kFx3dRes && r->loaded && strcmp(r->id, bac)) r++;
    if (r == s_fxRes + kFx3dRes) return -1;
    if (!r->loaded && (obj_res_load(r, g_obj.spr_dir, g_obj.obj_dir, bac) != 0 || !r->atlas)) return -1;
    if (anim >= r->n_anims) return -1;
    for (unsigned i = 0; i < kFx3dMax; i++) {
        Fx3d &f = s_fx3d[i];
        if (f.spr.res) continue;
        spr_init(&f.spr, r, (u16)anim, flags & OBJ_FX3D_FACE_RIGHT ? SPR_HFLIP : 0);
        f.x = x; f.y = y; f.z = z;
        return (int)i;
    }
    return -1;
}

__attribute__((optimize("Os"))) void ps1SprFx3dWater(void *, s32 x, s32 y, s32 z) { /* objects_fx3d_water */
    const bool right = g_obj.n_players > 0 && g_obj.players[0].p && (g_obj.players[0].p->disp_flags & 1);
    ps1SprFx3dSpawn(nullptr, "act__ac_eff_water_3d", 2, x, y, z, right ? OBJ_FX3D_FACE_RIGHT : 0, 0);
}

__attribute__((optimize("Os"))) void ps1SprFx3dTick() { /* spr3d_tick */
    for (Fx3d &f : s_fx3d) {
        if (!f.spr.res) continue;
        spr_process(&f.spr, nullptr, nullptr);
        if (f.spr.flags & SPR_STOPPED) f.spr.res = nullptr;
    }
}

__attribute__((optimize("Os"))) void ps1SprFx3dFree() {
    for (Fx3d &f : s_fx3d) f.spr.res = nullptr;
    for (ObjRes &r : s_fxRes)
        if (r.loaded) obj_res_free(&r);
}

void ps1ObjectsDrawBoss() {
    if (!s_ready) return;

    auto drawSpr3d = [&](const ObjSprite *s, int32_t x24_8, int32_t y24_8, int32_t z24_8, int vfExtra) {
        if (!s || s->hidden || !s->res || !s->res->loaded) return;
        const DsprImage *img = spr_image(s);
        if (!img) return;
        const SprResRec *rr = reinterpret_cast<const SprResRec *>(s->res->atlas);
        if (!rr) return;
        const unsigned imIdx = (unsigned)(img - s->res->images);
        if (imIdx >= rr->numImgs) return;
        const SprImgRec &ir = s_imgTab[rr->firstImg + imIdx];
        int sx = 0, sy = 0, otz = 200;
        int32_t scQ12 = 4096;
        if (!bossCamProject24_8(x24_8, y24_8, z24_8, &sx, &sy, &otz, &scQ12)) return;
        if (scQ12 < 512) scQ12 = 512;
        if (scQ12 > 16384) scQ12 = 16384;
        const int w = (int)(((int64_t)((int)ir.w_m1 + 1) * scQ12) >> 12);
        const int h = (int)(((int64_t)((int)ir.h_m1 + 1) * scQ12) >> 12);
        if (w <= 0 || h <= 0) return;
        const int ox = (int)(((int64_t)img->origin_x * scQ12) >> 12);
        const int oy = (int)(((int64_t)img->origin_y * scQ12) >> 12);
        const bool hf = (s->flags & SPR_HFLIP) != 0;
        const bool vf = (((s->flags & SPR_VFLIP) != 0) ^ (vfExtra != 0));
        const bool semi = (s->flags & 0x400u) != 0;
        uint32_t u0, u1, v0, v1;
        uvAxis(ir.u, ir.w_m1 + 1u, hf, true, u0, u1);
        uvAxis(ir.v, ir.h_m1 + 1u, vf, true, v0, v1);
        const int x0 = hf ? (sx - (w - ox)) : (sx - ox);
        const int y0 = vf ? (sy - (h - oy)) : (sy - oy);
        emitQuadFT4(otz, x0, y0, x0 + w, y0 + h, ir.page, ir.clutIdx, u0, v0, u1, v1, 0x808080u, semi);
    };

    /* 1. Boss rings (static & scattered) projected into 3D arena space */
    const ObjSprite *rs = ring_draw_sprite();
    if (rs) {
        const int nr = ring_draw_count();
        for (int i = 0; i < nr; i++) {
            s32 rx, ry; int vf;
            if (ring_draw_get(i, &rx, &ry, &vf))
                drawSpr3d(rs, rx, ry, 0, vf);
        }
    }
    /* 2. Ring pickup sparkles */
    const int nfx = ring_fx_max();
    for (int i = 0; i < nfx; i++) {
        const ObjSprite *fs = nullptr;
        if (ring_fx_get(i, &fs) && fs)
            drawSpr3d(fs, fs->x << 8, fs->y << 8, 0, 0);
    }
    /* 3. The objects of the arena, then the bosses' one-shot effects */
    for (Obj *o = g_obj.head; o; o = o->next) {
        if (!o->used || (o->h.obj_flags & 4) || (o->h.disp_flags & 0x20u)) continue;
        if (o->has_spr && o->spr.res && o->spr.res->loaded && !o->spr.hidden)
            drawSpr3d(&o->spr, o->h.x, o->h.y, o->h.z, 0);
    }
    for (const Fx3d &f : s_fx3d)
        if (f.spr.res) drawSpr3d(&f.spr, f.x, f.y, f.z, 0);
}

void ps1SprDrawByName(const char *bacId, int imgIdx, int scrX, int scrY, int ox, int oy,
                      int32_t scaleXQ12, int32_t scaleYQ12, int otZ, bool hflip, bool semi, uint32_t bgr) {
    if (!s_ready || !bacId || imgIdx < 0) return;
    const SprResRec *rr = findRes(bacId);
    if (!rr || (unsigned)imgIdx >= rr->numImgs) return;
    const SprImgRec &ir = s_imgTab[rr->firstImg + (unsigned)imgIdx];
    const int iw = (int)ir.w_m1 + 1;
    const int ih = (int)ir.h_m1 + 1;
    const int w = (int)(((int64_t)iw * scaleXQ12) >> 12);
    const int h = (int)(((int64_t)ih * scaleYQ12) >> 12);
    if (w <= 0 || h <= 0) return;
    const int sox = (int)(((int64_t)ox * scaleXQ12) >> 12);
    const int soy = (int)(((int64_t)oy * scaleYQ12) >> 12);
    const bool exact1 = scaleXQ12 == 4096 && scaleYQ12 == 4096;
    uint32_t u0, u1, vA, vMax;
    uvAxis(ir.u, (uint32_t)iw, hflip, exact1, u0, u1);
    uvAxis(ir.v, (uint32_t)ih, false, exact1, vA, vMax);
    const int x0 = hflip ? (scrX - (w - sox)) : (scrX - sox);
    const int y0 = scrY - soy;
    emitQuadFT4(otZ, x0, y0, x0 + w, y0 + h, ir.page, ir.clutIdx, u0, vA, u1, vMax, bgr, semi);
}

/* DS master brightness mag/16 toward white (up) or black (down): additive / subtractive grey of mag*16, the
 * nearest PS1 blends (the old B/2+F/2 grey darkened a white fade and halved every black step, RV-23) */
void ps1SprMasterBright(int otZ, int16_t br) {
    if (br == 0) return;
    const uint32_t mag = (uint32_t)(br < 0 ? -br : br);
    if (mag >= 16) {
        emitTileFlat(otZ, 0, 0, 320, 240, br > 0 ? 0xffffffu : 0x000000u, false);
    } else {
        const uint32_t v = mag * 16u;
        emitTileFlat(otZ, 0, 0, 320, 240, (v << 16) | (v << 8) | v, true, br > 0 ? 1u : 2u);
    }
}

void ps1SprTileFlat(int otZ, int x, int y, int w, int h, uint32_t bgr, bool semi, unsigned abr) {
    emitTileFlat(otZ, x, y, w, h, bgr, semi, abr);
}

void ps1UiDraw(int screenFlash) {
    if (!s_ready) return;
    ui_draw_tr(); /* runs Dreamcast's exact sort_quads() painter's order! */
    ps1UiEmit(screenFlash, true);
}

void ps1UiEmit(int screenFlash, bool bright) {
    if (!s_ready) return;
    const UiQuad **sorted = nullptr;
    const int n = ui_debug_sorted(&sorted);
    /* Push UI quads in reverse (front-to-back) into OT bucket 20:
     * chainPrim prepends to the bucket head, so i=0 (background) ends up at head (drawn first)
     * and i=n-1 (foreground) ends up at tail (drawn last) — exact painter's order for any n! */
    /* The title-card / results background and everything sorted behind it go to bucket 16, so the 3D close-up
     * (bucket 13, core.cpp drawPlayerModel) lands between them and the card's sprites (10), as on the DC. */
    int lastBg = -1;
    for (int i = 0; i < n; i++)
        if (sorted[i] && (sorted[i]->tex == UI_RES_TCBG || sorted[i]->tex == UI_RES_CLDMBG)) lastBg = i;
    for (int i = n - 1; i >= 0; i--) {
        const UiQuad *q = sorted[i];
        if (!q) continue;
        const int otZ = i <= lastBg ? 16 : 10;

        /* UiQuad coordinates are already in 320x240 PS1 screen px (integer, zero float) */
        const int x0 = (int)q->x;
        const int y0 = (int)q->y;
        const int w  = (int)q->w;
        const int h  = (int)q->h;
        const uint32_t alpha = (q->argb >> 24) & 0xffu;
        if (alpha < 8) continue;
        /* DC alpha a/255 -> nearest PS1 blend: >= 0xd8 opaque, >= 0x60 B/2+F/2, below that B + aF (additive with the
         * colour premultiplied by a: exact for small a, no darkening of the scene behind) */
        const bool semi = alpha < 0xd8;
        const unsigned abr = alpha >= 0x60 ? 0u : 1u;
        const uint32_t pm = (semi && abr == 1) ? alpha : 255u;
        uint32_t r = (q->argb >> 16) & 0xffu, g = (q->argb >> 8) & 0xffu, b = q->argb & 0xffu;
        if (pm != 255u) { r = r * pm / 255u; g = g * pm / 255u; b = b * pm / 255u; }

        if (q->tex < 0) {
            const uint32_t bgr = (b << 16) | (g << 8) | r;
            emitTileFlat(otZ, x0, y0, w, h, bgr, semi, abr);
            continue;
        }
        if (q->tex == UI_TEX_FACE || (q->tex == UI_RES_NAVI && q->image > 0)) {
            const unsigned k = q->tex == UI_TEX_FACE ? 7u + (unsigned)q->image : (unsigned)q->image - 1u;
            if (k >= s_naviN) continue;
            const NaviImg &m = s_navi[k];
            const int nx = x0 + m.ox, ny = y0 + m.oy, nw = m.w_m1 + 1, nh = m.h_m1 + 1;   /* one texel a pixel */
            emitQuadFT4(otZ, nx, ny, nx + nw, ny + nh, kNaviPage + m.page, kNaviClut + m.clut, m.u, m.v, m.u + (uint32_t)nw,
                        m.v + (uint32_t)nh, ((b >> 1) << 16) | ((g >> 1) << 8) | (r >> 1), semi, abr);
            continue;
        }
        if (q->tex >= UI_RES_COUNT) continue;
        const UiRes *ur = &g_ui_res[q->tex];
        const SprResRec *rr = reinterpret_cast<const SprResRec *>(ur->atlas);
        if (!rr || q->image < 0 || (unsigned)q->image >= rr->numImgs) continue;

        const SprImgRec &ir = s_imgTab[rr->firstImg + (unsigned)q->image];
        const int iw = (int)ir.w_m1 + 1;
        const int ih = (int)ir.h_m1 + 1;

        unsigned cl = ir.clutIdx;
        if (q->variant >= UI_VAR_GAUGE0 && q->variant < UI_VAR_GAUGE0 + 7) {
            cl = s_gaugeCluts[q->variant - UI_VAR_GAUGE0];
        }

        /* Sub-rect & flip mapping relative to DC UiImage rect (supports clipped bars/BG pieces + H/V flips) */
        const UiImage &im = ur->images[q->image];
        int du0 = (int)q->u0 - im.x;
        int du1 = (int)q->u1 - im.x;
        int dv0 = (int)q->v0 - im.y;
        int dv1 = (int)q->v1 - im.y;
        if (du0 < 0) du0 = 0; else if (du0 > iw) du0 = iw;
        if (du1 < 0) du1 = 0; else if (du1 > iw) du1 = iw;
        if (dv0 < 0) dv0 = 0; else if (dv0 > ih) dv0 = ih;
        if (dv1 < 0) dv1 = 0; else if (dv1 > ih) dv1 = ih;
        /* a mirrored sub-rect (u0 > u1) runs from its far edge: keep both ends inside the image (scaled quads) */
        uint32_t u0, u1, v0, v1;
        if (du0 <= du1) uvAxis(ir.u + (uint32_t)du0, (uint32_t)(du1 - du0), false, true, u0, u1);
        else uvAxis(ir.u + (uint32_t)du1, (uint32_t)(du0 - du1), true, false, u0, u1);
        if (dv0 <= dv1) uvAxis(ir.v + (uint32_t)dv0, (uint32_t)(dv1 - dv0), false, true, v0, v1);
        else uvAxis(ir.v + (uint32_t)dv1, (uint32_t)(dv0 - dv1), true, false, v0, v1);

        /* PS1 GPU modulation: 0x80 = 1.0x brightness */
        const uint32_t mr = (r >> 1), mg = (g >> 1), mb = (b >> 1);
        const uint32_t mod = (q->variant == UI_VAR_DIM) ? 0x404040u : ((mb << 16) | (mg << 8) | mr);
        emitQuadFT4(otZ, x0, y0, x0 + w, y0 + h, ir.page, cl, u0, v0, u1, v1, mod, semi, abr);
    }

    /* Master brightness fade (white/black overlay during Title Card GO! flash & fades) */
    if (bright) ps1SprMasterBright(1, g_ui_bright_main);

    /* Screen flash (OBJ_FX_SCREEN_FLASH: mine / Kuragen bomb white flash fading over 16 frames) */
    if (screenFlash > 0) {
        const uint32_t v = (uint32_t)(screenFlash > 16 ? 16 : screenFlash) * 15u;
        emitTileFlat(2, 0, 0, 320, 240, (v << 16) | (v << 8) | v, true, 1u); /* DC: white at alpha v: additive */
    }
}

}  // namespace sr

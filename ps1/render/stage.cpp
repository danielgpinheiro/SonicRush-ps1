/* P05: stage pack parsing, VRAM uploads and the C reference layer/BG walk. */
#pragma GCC optimize("O2")
#include "render/stage.hh"

#include <stddef.h>
#include <stdint.h>

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/xprintf.h>

#include "debug_overlay.h"
#include "gpu_chain.hh"
#include "platform/arena.hh"

/* in the region shared with the boss runtime (overlay.ld): only for what a 2D stage uses, from stageUpload() on */
#ifdef __mips__
#define STAGE_WORK __attribute__((section(".bss.stagework"), aligned(4)))
#else   /* the test programs */
#define STAGE_WORK __attribute__((aligned(4)))
#endif

#if SR_CORE && SR_MODEL_BENCH
extern "C" {
#include "objects/objects.h"
#include "zonefx/zonefx.h"
void zonefx_host_palettes(const uint16_t *map_pal, const uint16_t *bg_pals, int n);
void zonefx_host_reinit_palettes(void);
}
#endif

extern psyqo::GPU *g_ps1GPU;
volatile uint32_t g_srBenchBgWords, g_srBenchLayerBlocks, g_srBenchLayerWords;

namespace {

using namespace sr;

constexpr uint32_t kStageTexpage = 0xE1000000u | 8u | (1u << 7); /* x 512, 8bpp: even page base */
constexpr uint32_t kStageClut = (496u << 6) | (0u >> 4);
constexpr uint32_t kStageTintClut = (507u << 6) | (0u >> 4); /* row 507: Water Palace tinted map CLUT */
constexpr uint32_t kBgTexpage = 0xE1000000u | 7u; /* x 448, 4bpp */
constexpr uint32_t kStagePageAttr = kStageTexpage & 0xffffu;
constexpr uint32_t kBgPageAttr = kBgTexpage & 0xffffu;
constexpr uint32_t kBgClut = (497u << 6) | (0u >> 4);
constexpr uint32_t kBgTintClut = (498u << 6) | (0u >> 4);

/* Keep CHRE/CHRO in normal RAM (never in Scratchpad 0x1F800000..0x1F8001FF which pm1/limb_hot.S uses!). */
static uint8_t s_emptyBits[128];
static uint8_t s_opaqueBits[128];
static uint8_t s_blockOpaque[256]; /* 1 bit per block (up to 2048 blocks): 1 if all 64 tiles opaque */
constexpr unsigned kBlocks = 1024u; /* the tables' places; the stages have 618 blocks at the most (REG-120) */
static uint16_t s_blockBox[kBlocks] STAGE_WORK;  /* tight non-empty 8x8 tile bbox: bit15=nonempty, [2:0]=x0, [5:3]=y0, [8:6]=w-1, [11:9]=h-1 */

constexpr int kScreenW = 320;
constexpr int kLayerZ[2] = {940, 85}; /* layer B behind OBJ prio2, layer A between OBJ prio1 & prio0 */
constexpr int kBgZ = 1020;
/* The backdrop's map as runs of cells that one packet draws, row after row, made when the stage is loaded (the map itself
 * does not stay in memory). A word a run:
 *   bits 0-19   the first cell's place in the page and its colour row, as they stand in a packet (u, v << 8, colours << 16);
 *               of a run of one colour, that colour (bits 0-7)
 *   bits 20-25  the run's last column
 *   bits 26-29  what is not a plain run: mirrored in x, in y, one colour, nothing to draw */
constexpr unsigned kBgRows = 64;
#ifdef __mips__
constexpr unsigned kBgRuns = 2440;  /* the stages need 2,427 at the most (REG-120) */
#else
constexpr unsigned kBgRuns = 4096;  /* made-up maps */
#endif
constexpr uint32_t kRunTex = 0xFFFFFu, kRunFlipX = 1u << 26, kRunFlipY = 1u << 27, kRunSolid = 1u << 28, kRunEmpty = 1u << 29;
static uint32_t s_bgRun[kBgRuns] STAGE_WORK;
static uint16_t s_bgRow[kBgRows] STAGE_WORK; /* a row's first run */
static uint8_t s_bgHalf[kBgRows] STAGE_WORK; /* the run that holds column 32, counted from the row's first */
static unsigned s_bgW, s_bgH;                /* the map's cells; 0: no backdrop */
static uint32_t s_bgRgb24[2][256] STAGE_WORK;  /* live 24-bit GP0 TILE colors: [0]=normal BG1, [1]=water BG1 */
static uint16_t s_bgPal[256];
static uint32_t s_backdropBgr;
static bool s_hasBgCh;

inline uint32_t ps1Bgr555ToRgb24(uint16_t c) {
    return (((uint32_t)(c & 0x7C00u)) << 9) | (((uint32_t)(c & 0x03E0u)) << 6) | (((uint32_t)(c & 0x001Fu)) << 3);
}

#if SR_CORE && SR_MODEL_BENCH
/* 1:1 Dreamcast zonefx palette state (stored in DC ARGB1555 so zonefx.c formulas run unmodified!). */
constexpr unsigned kMaxBgPals = 17; /* 1 base BGPL + up to 16 BGAP alternate palettes (Zone 4 = 16) */
static uint16_t s_zfxMapPal[256];
static uint16_t s_zfxBgPals[kMaxBgPals][256] STAGE_WORK;
static int s_zfxNumBgPals;
static uint16_t s_zfxSent[4][256] STAGE_WORK;
static uint8_t s_zfxSentOk[4];
static uint16_t s_zfxGen[4];   /* zonefx_palette_gen of what was sent */
static bool s_zfxAttached;
static int s_zfxZone = -1;

inline uint16_t ps1ToDc1555(uint16_t c) {
    const uint16_t r = c & 0x1fu, g = (c >> 5) & 0x1fu, b = (c >> 10) & 0x1fu;
    return (uint16_t)((c & 0x8000u) | (r << 10) | (g << 5) | b);
}
inline uint16_t dcToPs1Bgr(uint16_t c, bool transparent) {
    if (transparent) return 0x0000u;
    const uint16_t r = (c >> 10) & 0x1fu, g = (c >> 5) & 0x1fu, b = c & 0x1fu;
    return (uint16_t)(0x8000u | (b << 10) | (g << 5) | r);
}
#endif

/* P05b: one 64x64 8bpp texture per block, composed from the resident CHR0 page and uploaded once.
 * The layer pass then queues one variable-size sprite (plus its texture-page command) per block. */
constexpr unsigned kVramSlots = 32;
constexpr unsigned kVramPageX = 768;
constexpr uint32_t kVramPage0 = 0xE1000000u | (kVramPageX / 64u) | (1u << 7); /* 8bpp */
constexpr uint32_t kVramPage1 = kVramPage0 | (1u << 4);                       /* y 256 */
static uint16_t s_texKey[kVramSlots]; /* 0 = empty, else block id + 1 */
static uint8_t s_blockSlot[kBlocks] STAGE_WORK;     /* O(1) block id -> VRAM slot (0..31), or 0xFF if uncached */
static uint8_t s_texNext;
static uint16_t s_texWords[64 * 32] STAGE_WORK;

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline bool tagIs(const StageSection &s, const char *t) {
    return s.tag[0] == t[0] && s.tag[1] == t[1] && s.tag[2] == t[2] && s.tag[3] == t[3];
}
inline bool emptyChar(unsigned c) {
    return (s_emptyBits[c >> 3] >> (c & 7)) & 1;
}
inline bool opaqueChar(unsigned c) {
    return (s_opaqueBits[c >> 3] >> (c & 7)) & 1;
}
inline uint32_t xy(int x, int y) { return ((uint32_t)(y & 0xffff) << 16) | (uint32_t)(x & 0xffff); }
inline uint32_t uv(uint32_t u, uint32_t v) { return ((v & 0xff) << 8) | (u & 0xff); }
inline uint32_t clutuv(uint32_t clut, uint32_t u, uint32_t v) { return (clut << 16) | uv(u, v); }

uint32_t *spr8(uint32_t *p, uint32_t color, int x, int y, uint32_t u, uint32_t v, uint32_t clut) {
    p[0] = 0x74000000u | (color & 0xffffff);
    p[1] = xy(x, y);
    p[2] = clutuv(clut, u, v);
    return p + 3;
}
uint32_t *spr16(uint32_t *p, uint32_t color, int x, int y, uint32_t u, uint32_t v, uint32_t clut) {
    p[0] = 0x7C000000u | (color & 0xffffff);
    p[1] = xy(x, y);
    p[2] = clutuv(clut, u, v);
    return p + 3;
}
/* Single flat textured quad (POLY_FT4, 9 words vs 14 for two tris). */
uint32_t *quad8(uint32_t *p, uint32_t color, int x, int y, uint32_t u, uint32_t v, bool hf, bool vf,
                uint32_t clut, uint32_t page) {
    (void)color;
    /* mirrored axes run u+7 .. u-1 (the GPU leaves out the far edge; docs/ports/rsdk-common/29 §18) */
    const uint32_t u0 = hf ? u + 7 : u, u1 = hf ? (u ? u - 1 : u) : u + 8;
    const uint32_t v0 = vf ? v + 7 : v, v1 = vf ? (v ? v - 1 : v) : v + 8;
    p[0] = 0x2C808080u;
    p[1] = xy(x, y);         p[2] = clutuv(clut, u0, v0);
    p[3] = xy(x + 8, y);     p[4] = (page << 16) | uv(u1, v0);
    p[5] = xy(x, y + 8);     p[6] = uv(u0, v1);
    p[7] = xy(x + 8, y + 8); p[8] = uv(u1, v1);
    return p + 9;
}

unsigned blockWalk(const StagePack &pack, unsigned blockId, int baseX, int baseY, uint32_t *out, unsigned maxWords,
                   uint32_t color) {
    if (blockId == 0 || blockId >= pack.numBlocks) return 0;
    const StageSection *blk = stageSection(pack, "BLKS");
    const StageSection *spr = stageSection(pack, "SPR1");
    if (!blk || !spr || blockId * 128u + 128u > blk->size || blockId * 2u + 2u > spr->size) return 0;
    const uint8_t *tiles = blk->data + blockId * 128;
    const uint16_t flags = le16(spr->data + blockId * 2);
    uint32_t *p = out;
    const uint32_t *end = out + maxWords;
    unsigned char seen[8] = {}; /* row mask of cells inside a packed SPRT_16 */
    for (int ty = 0; ty < 8; ty++) {
        int tx = 0;
        while (tx < 8) {
            if (seen[ty] & (1u << tx)) { tx++; continue; }
            const uint16_t w = le16(tiles + (ty * 8 + tx) * 2);
            const unsigned ch = w & 0x3FF;
            const bool hf = (w & 0x400) != 0, vf = (w & 0x800) != 0;
            const bool quad = ((tx & 1) == 0 && (ty & 1) == 0 && ((flags >> ((ty >> 1) * 4 + (tx >> 1))) & 1)) != 0;
            if (quad && tx < 7 && ty < 7) {
                const uint16_t b0 = w;
                const uint16_t b1 = le16(tiles + (ty * 8 + tx + 1) * 2);
                const uint16_t b2 = le16(tiles + ((ty + 1) * 8 + tx) * 2);
                const uint16_t b3 = le16(tiles + ((ty + 1) * 8 + tx + 1) * 2);
                const unsigned c0 = b0 & 0x3FF;
                if (emptyChar(c0) && emptyChar(b1 & 0x3FF) && emptyChar(b2 & 0x3FF) && emptyChar(b3 & 0x3FF)) {
                    seen[ty] |= 3u << tx;
                    seen[ty + 1] |= 3u << tx;
                    tx += 2;
                    continue;
                }
                const uint32_t u = (c0 % 32) * 8, v = (c0 / 32) * 8;
                if (b0 & 0xC00) {
                    /* A flipped packed quad is four cells; a 16x16 rectangle cannot flip. */
                    const uint16_t qw[4] = {b0, b1, b2, b3};
                    for (int k = 0; k < 4; k++) {
                        const unsigned qc = qw[k] & 0x3FF;
                        if (emptyChar(qc)) continue;
                        const uint32_t qu = (qc % 32) * 8, qv = (qc / 32) * 8;
                        const int qx = baseX + tx * 8 + (k & 1) * 8;
                        const int qy = baseY + ty * 8 + (k >> 1) * 8;
                        if (qw[k] & 0xC00) {
                            if (p + 9 > end) return (unsigned)(p - out);
                            p = quad8(p, color, qx, qy, qu, qv, (qw[k] & 0x400) != 0, (qw[k] & 0x800) != 0,
                                      kStageClut, kStagePageAttr);
                        } else {
                            if (p + 3 > end) return (unsigned)(p - out);
                            p = spr8(p, color, qx, qy, qu, qv, kStageClut);
                        }
                    }
                } else {
                    p = spr16(p, color, baseX + tx * 8, baseY + ty * 8, u, v, kStageClut);
                }
                seen[ty] |= 3u << tx;
                seen[ty + 1] |= 3u << tx;
                tx += 2;
                continue;
            }
            if (emptyChar(ch)) { tx++; continue; }
            if (hf || vf) {
                if (p + 9 > end) return (unsigned)(p - out);
                p = quad8(p, color, baseX + tx * 8, baseY + ty * 8, (ch & 31) << 3, (ch >> 5) << 3, hf, vf,
                          kStageClut, kStagePageAttr);
                tx++;
                continue;
            }
            /* Coalesce a horizontal run of unflipped, contiguous 8bpp chars. */
            unsigned run = 1;
            while (tx + (int)run < 8 && (ch % 32) + run < 32) {
                const int tx2 = tx + run;
                if (seen[ty] & (1u << tx2)) break;
                if ((tx2 & 1) == 0 && ((flags >> ((ty >> 1) * 4 + (tx2 >> 1))) & 1)) break;
                const uint16_t w2 = le16(tiles + (ty * 8 + tx2) * 2);
                const unsigned c2 = w2 & 0x3FF;
                if ((w2 & 0xC00) || c2 != ((ch + run) & 0x3FF) || emptyChar(c2)) break;
                run++;
            }
            if (run > 1) {
                if (p + 4 > end) return (unsigned)(p - out);
                p[0] = 0x64808080u;
                p[1] = xy(baseX + tx * 8, baseY + ty * 8);
                p[2] = clutuv(kStageClut, (ch % 32) * 8, (ch / 32) * 8);
                p[3] = (8u << 16) | (run * 8u);
                p += 4;
            } else {
                if (p + 3 > end) return (unsigned)(p - out);
                p = spr8(p, color, baseX + tx * 8, baseY + ty * 8, (ch % 32) * 8, (ch / 32) * 8, kStageClut);
            }
            tx += run;
        }
    }
    return (unsigned)(p - out);
}

/* the layer's block id at (x,y), or 0 outside the map */
inline unsigned layerId(const StageSection &sec, unsigned w, unsigned h, int bx, int by) {
    if (bx < 0 || by < 0 || (unsigned)bx >= w || (unsigned)by >= (unsigned)h) return 0;
    const uint32_t off = 4 + ((uint32_t)by * w + (uint32_t)bx) * 2;
    if (off + 2 > sec.size) return 0;
    return le16(sec.data + off);
}

/* ZoneFx: Water Palace's under-water tint and Night Carnival's bank-0 neon pulse.  The DS palettes are BGR555;
 * the tint is ZoneFx_Zone2_TintPalette's r - 10 / g - 1 (r * 3 / 5 on the 5-bit channel). */
static const int8_t s_sin[64] = {
    0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 32, 34, 36, 38, 39,
    40, 39, 38, 36, 34, 32, 30, 27, 24, 21, 18, 15, 12, 9, 6, 3,
    0, -3, -6, -9, -12, -15, -18, -21, -24, -27, -30, -32, -34, -36, -38, -39,
    -40, -39, -38, -36, -34, -32, -30, -27, -24, -21, -18, -15, -12, -9, -6, -3,
};

__attribute__((optimize("Os"))) static void buildTintPalette(const StagePack &pack) {
    const StageSection *pl = stageSection(pack, "BGPL");
    if (!pl || pl->size < 512) return;
    uint16_t tint[256];
    for (unsigned i = 0; i < 256; i++) {
        const uint16_t c = le16(pl->data + i * 2);
        const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        tint[i] = (uint16_t)((c & 0x8000) | ((r * 3) / 5) | ((g ? g - 1 : 0) << 5) | (b << 10));
        s_bgRgb24[1][i] = ps1Bgr555ToRgb24(tint[i]);
    }
    sr::gpuUploadVram(tint, {.pos = {{.x = 0, .y = 498}}, .size = {{.w = 256, .h = 1}}});
    SR_DBG(sr_dbgVramMark(0, 498, 256, 1));
}

static void animateNeon(const StagePack &pack, unsigned frame) {
    if (pack.zone != 3 || !s_bgPal[0]) return;
    const unsigned phase = (frame >> 2) & 7;
    const unsigned scale = 8 + phase; /* 8..15/8, the neon's slow pulse */
    uint16_t bank[16];
    for (unsigned i = 0; i < 16; i++) {
        const uint16_t c = s_bgPal[i];
        const unsigned r = ((c & 31) * scale) >> 3, g = (((c >> 5) & 31) * scale) >> 3,
                       b = (((c >> 10) & 31) * scale) >> 3;
        bank[i] = (uint16_t)((c & 0x8000) | (r > 31 ? 31 : r) | ((g > 31 ? 31 : g) << 5) |
                             ((b > 31 ? 31 : b) << 10));
        s_bgRgb24[0][i] = ps1Bgr555ToRgb24(bank[i]);
    }
    sr::gpuUploadVram(bank, {.pos = {{.x = 0, .y = 497}}, .size = {{.w = 16, .h = 1}}});
}

struct BgOut {
    ChainSpan &bg;
    uint32_t *p, *pEnd;
    /* a command of n words: its place in the open node, or in a new one */
    bool room(unsigned n) {
        if (!space(n + 1)) return false;
        if (p > bg.last(n)) p = bg.cut(p);
        return true;
    }
    bool space(unsigned need) {
        if (p + need <= pEnd) return true;
        sr::chainSpanEnd(bg, (unsigned)(p - bg.data));
        bg = sr::chainSpanBegin(240, kBgZ);
        if (!bg.frag) return false;
        p = bg.data;
        pEnd = p + 240;
        return true;
    }
};

/* One textured quad of the backdrop: screen x0..x1, y0..y1 shows nu x nv texels at u, v of the page, mirrored by the map
 * entry's bits 0x400 / 0x800. A mirrored axis runs from its last texel to one before its first (GPU far-edge rule). */
static inline bool bgQuadPut(BgOut &o, int x0, int x1, int y0, int y1, unsigned u, unsigned nu, unsigned v, unsigned nv,
                             unsigned e, uint32_t clut) {
    if (!o.room(9)) return false;
    uint32_t u0 = u, u1 = u + nu, v0 = v, v1 = v + nv;
    if (e & 0x400u) { u0 = u1 - 1u; u1 = u ? u - 1u : 0u; }
    if (e & 0x800u) { v0 = v1 - 1u; v1 = v ? v - 1u : 0u; }
    if (u1 > 255u) u1 = 255u;
    if (v1 > 255u) v1 = 255u;
    uint32_t *p = o.p;
    const uint32_t xl = (uint32_t)x0 & 0xffffu, xr = (uint32_t)x1 & 0xffffu, yt = (uint32_t)y0 << 16, yb = (uint32_t)y1 << 16;
    v0 <<= 8;
    v1 <<= 8;
    p[0] = 0x2C808080u;
    p[1] = yt | xl; p[2] = clut | v0 | u0;
    p[3] = yt | xr; p[4] = (kBgPageAttr << 16) | v0 | u1;
    p[5] = yb | xl; p[6] = v1 | u0;
    p[7] = yb | xr; p[8] = v1 | u1;
    o.p = p + 9;
    return true;
}

/* A corner has 8-bit places, so a far edge at 256 would read 0 (REG-133): the last texel then gets a quad of its own. */
__attribute__((noinline, optimize("Os"))) static bool bgQuadEdge(BgOut &o, int x0, int x1, int y0, int y1, unsigned u, unsigned nu,
                                                                unsigned v, unsigned nv, unsigned e, uint32_t clut) {
    const bool cutU = !(e & 0x400u) && u + nu == 256u, cutV = !(e & 0x800u) && v + nv == 256u && nv > 1u;
    const int xm = cutU ? x1 - (x1 - x0) / (int)nu : x1, ym = cutV ? y1 - (y1 - y0) / (int)nv : y1;
    for (int j = 0; j < (cutV ? 2 : 1); j++) {
        const int ya = j ? ym : y0, yb = j ? y1 : ym;
        const unsigned va = j ? 255u : v, n = j ? 1u : cutV ? nv - 1u : nv;
        if (!bgQuadPut(o, x0, xm, ya, yb, u, cutU ? nu - 1u : nu, va, n, e, clut)) return false;
        if (cutU && !bgQuadPut(o, xm, x1, ya, yb, 255u, 1u, va, n, e, clut)) return false;
    }
    return true;
}

static inline bool bgQuad(BgOut &o, int x0, int x1, int y0, int y1, unsigned u, unsigned nu, unsigned v, unsigned nv, unsigned e,
                          uint32_t clut) {
    if (u + nu == 256u || v + nv == 256u) return bgQuadEdge(o, x0, x1, y0, y1, u, nu, v, nv, e, clut);
    return bgQuadPut(o, x0, x1, y0, y1, u, nu, v, nv, e, clut);
}

/* the characters of one colour: 0x80 | its index, else 0 */
__attribute__((noinline, optimize("Os"))) static void bgFindSolid(const uint8_t *page, uint8_t *solid) {
    for (unsigned c = 0; c < 1024u; c++) {
        const uint8_t *base = page + ((c >> 5) * 8u) * 128u + (c & 31u) * 4u;
        const uint32_t want = (base[0] & 0x0Fu) * 0x11111111u;
        bool same = true;
        for (unsigned py = 0; py < 8u && same; py++) same = *reinterpret_cast<const uint32_t *>(base + py * 128u) == want;
        solid[c] = same ? (uint8_t)(0x80u | (want & 15u)) : 0;
    }
}

/* the runs of a backdrop map of bw x bh cells; how many */
__attribute__((noinline, optimize("Os"))) static unsigned bgFindRuns(const uint16_t *map, unsigned bw, unsigned bh, const uint8_t *solid) {
    unsigned n = 0;
    s_bgW = s_bgH = 0;
    if (!bw || !bh || bw > 64u || bh > kBgRows || (bw & (bw - 1u)) || (bh & (bh - 1u))) return 0;
    for (unsigned ty = 0; ty < bh; ty++, map += bw) {
        s_bgRow[ty] = (uint16_t)n;
        s_bgHalf[ty] = 0;
        for (unsigned tx = 0, len; tx < bw; tx += len) {
            const unsigned e = map[tx], c = e & 0x3FFu, one = solid[c];
            uint32_t run = (c & 31u) << 3 | (c >> 5) << 11 | (e >> 12) << 16;
            len = 1;
            if (c == 0) {
                run = kRunEmpty;
                while (tx + len < bw && (map[tx + len] & 0x3FFu) == 0) len++;
            } else if (one) {
                run = (one & 15u) ? kRunSolid | (e >> 12) << 4 | (one & 15u) : kRunEmpty;
                while (tx + len < bw && (map[tx + len] & 0x3FFu) && solid[map[tx + len] & 0x3FFu] == one &&
                       (map[tx + len] >> 12) == (e >> 12)) len++;
            } else if (e & 0x400u) { /* from right to left in the page; its first column alone (the quad's far edge, bgQuadPut) */
                run |= kRunFlipX | ((e & 0x800u) ? kRunFlipY : 0u);
                while (tx + len < bw && (c & 31u) > len && map[tx + len] == e - len && !solid[c - len]) len++;
            } else {
                if (e & 0x800u) run |= kRunFlipY;
                while (tx + len < bw && (c & 31u) + len < 32u && map[tx + len] == e + len && !solid[c + len]) len++;
            }
            if (n == kBgRuns) {
                printf("SRUSH stage: the backdrop needs more than %u runs\n", n);
                return 0;
            }
            if (tx <= 32u && 32u < tx + len) s_bgHalf[ty] = (uint8_t)(n - s_bgRow[ty]);
            s_bgRun[n++] = run | (tx + len - 1u) << 20;
        }
    }
    s_bgW = bw;
    s_bgH = bh;
    return n;
}

/* a mirrored run's part: n cells from its cell `skip` on */
__attribute__((noinline)) static bool bgMirrored(BgOut &o, uint32_t run, unsigned skip, unsigned n, int x0, int x1, int y0, int y1,
                                                 int vSub, int rows, uint32_t clut) {
    const unsigned u5 = (run >> 3) & 31u, u = (run & kRunFlipX) ? u5 - skip - n + 1u : u5 + skip;
    /* upside down, the strip's first line is the tile's row 7 - vSub */
    const unsigned v = ((run >> 8) & 0xF8u) + (unsigned)((run & kRunFlipY) ? 8 - vSub - rows : vSub);
    return bgQuad(o, x0, x1, y0, y1, u << 3, n << 3, v, (unsigned)rows,
                  ((run & kRunFlipX) ? 0x400u : 0u) | ((run & kRunFlipY) ? 0x800u : 0u), clut + (run & 0xF0000u));
}

/* Emit one horizontal BG1 tile slice covering screen rows [sy0, sy0 + stripH) from tilemap row ty,
 * starting at sub-tile V offset vSub (0..7, vSub + stripH <= 8) with horizontal scroll rowX.
 * Skips the runs completely occluded behind opaque LAYA/LAYB stage blocks! */
__attribute__((optimize("O2"))) static void emitBgTileStrip(ChainSpan &bg, unsigned &bgUsed, int sy0, int stripH, int ty, int vSub,
                                                            int rowX, uint32_t clutBase, const uint32_t occLo[30],
                                                            const uint32_t occHi[30]) {
    const int offX = rowX & 7;

    /* the columns 0..40 that can be seen: a column off the 8-pixel grid shows two cells */
    int r0 = sy0 >> 3;
    int r1 = (sy0 + stripH - 1) >> 3;
    if (r0 < 0) r0 = 0;
    if (r1 > 29) r1 = 29;
    const uint32_t mLo = occLo[r0] & occLo[r1], mHi = occHi[r0] & occHi[r1];
    const bool masked = (mLo | mHi) != 0;
    uint32_t seeLo = ~0u, seeHi = 0x1FFu;
    if (masked) {
        if (offX == 0) {
            seeLo = ~mLo;
            seeHi = ~mHi & 0xFFu;
        } else {
            /* col 0 -> cell 0; col k (1..39) -> cell k-1 & cell k; col 40 -> cell 39 */
            seeLo = ~((mLo & 1u) | (mLo & (mLo << 1)));
            seeHi = ~((mHi & ((mHi << 1) | (mLo >> 31)) & 0xFFu) | (((mHi >> 7) & 1u) << 8)) & 0x1FFu;
        }
        if (!(seeLo | seeHi)) return;
    }

    /* a run takes 4 words at the most, a mirrored one asks for its own; a header for each 13 words or more */
    constexpr unsigned kStripWords = 41u * 4u + 16u;
    uint32_t *p = bg.data + bgUsed;
    if (bgUsed + kStripWords > 240u) {
        sr::chainSpanEnd(bg, bgUsed);
        bg = sr::chainSpanBegin(240, kBgZ);
        if (!bg.frag) return;
        p = bg.data;
    }
    const unsigned bw = s_bgW;
    const uint32_t *const row = s_bgRun + s_bgRow[ty], *run = row;
    unsigned tx = (unsigned)(rowX >> 3) & (bw - 1u), start = 0;
    if (tx >= 32u) {
        run += s_bgHalf[ty];
        if (run != row) start = ((run[-1] >> 20) & 63u) + 1u;
    }
    for (unsigned last; (last = (*run >> 20) & 63u) < tx; run++) start = last + 1u;
    const uint32_t yTop = (uint32_t)sy0 << 16, hWord = (uint32_t)stripH << 16;
    const uint32_t tex0 = (clutBase << 16) + ((uint32_t)vSub << 8);
    const uint32_t single = stripH == 8 ? 8u : 0u; /* the width that has a packet of its own */
    uint32_t tex = tex0 + ((tx - start) << 3);     /* the first run may begin off the screen */
    unsigned left = offX ? 41u : 40u;
    uint32_t *last = bg.last(4);
    int x = -offX;
    for (;;) {
        const uint32_t e = *run++;
        const unsigned end = ((e >> 20) & 63u) + 1u;
        unsigned n = end - tx;
        if (n > left) n = left;
        const uint32_t w = n << 3;
        if (masked && n < 32u) {
            const unsigned col = (unsigned)(x + 7) >> 3;
            const uint32_t see = col == 0 ? seeLo : col < 32u ? (seeLo >> col) | (seeHi << (32u - col)) : seeHi >> (col - 32u);
            if (!(see << (32u - n))) goto next;
        }
        if (p > last && !(e & kRunEmpty)) {
            p = bg.cut(p);
            last = bg.last(4);
        }
        if (!(e >> 26)) {
            p[1] = yTop | ((uint32_t)x & 0xffffu);
            p[2] = tex + (e & kRunTex);
            if (w == single) {
                p[0] = 0x74808080u;
                p += 3;
            } else {
                p[0] = 0x64808080u;
                p[3] = hWord | w;
                p += 4;
            }
        } else if (e & kRunSolid) { /* one colour: an untextured GP0 TILE (3 words) */
            p[0] = 0x60000000u | s_bgRgb24[clutBase == kBgTintClut ? 1 : 0][e & 0xFFu];
            p[1] = yTop | ((uint32_t)x & 0xffffu);
            p[2] = hWord | w;
            p += 3;
        } else if (!(e & kRunEmpty)) {
            BgOut o{bg, p, bg.data + 240};
            if (!bgMirrored(o, e, (tex - tex0) >> 3, n, x, x + (int)w, sy0, sy0 + stripH, vSub, stripH, clutBase << 16) ||
                !o.space(left * 4u + 16u)) return;
            p = o.p;
            last = bg.last(4);
        }
    next:
        x += (int)w;
        left -= n;
        if (!left) break;
        tex = tex0;
        tx = end;
        if (tx == bw) {
            tx = 0;
            run = row;
        }
    }
    bgUsed = (unsigned)(p - bg.data);
}

/* A strip of the fixed sky, stretched: columns of 8 texels are 10 pixels wide, srcH rows of tilemap row ty from its row
 * vSub fill sy0..sy1. */
__attribute__((noinline, optimize("O2"))) static void emitBgSkyStrip(ChainSpan &bg, unsigned &bgUsed, int sy0, int sy1, int ty,
                                                                    int vSub, int srcH, const uint32_t occLo[30],
                                                                    const uint32_t occHi[30]) {
    uint32_t lo = 0xFFFFFFFFu, hi = 0xFFu;
    for (int r = sy0 >> 3; r <= (sy1 - 1) >> 3; r++) {
        lo &= occLo[r];
        hi &= occHi[r];
    }
    uint32_t hidden = 0; /* column c: pixels 10c .. 10c + 9 */
    if (lo | hi) {
        for (unsigned c = 0; c < 32u; c++) {
            const unsigned a = (c * 10u) >> 3, b = (c * 10u + 9u) >> 3;
            if (((a < 32u ? lo >> a : hi >> (a - 32u)) & (b < 32u ? lo >> b : hi >> (b - 32u))) & 1u) hidden |= 1u << c;
        }
        if (hidden == ~0u) return;
    }
    const uint32_t *run = s_bgRun + s_bgRow[ty];
    BgOut o{bg, bg.data + bgUsed, bg.data + 240};
    const uint32_t yt = (uint32_t)sy0 << 16, yb = (uint32_t)sy1 << 16;
    for (unsigned tx = 0, end; tx < 32u; tx = end) {
        const uint32_t e = *run++;
        end = ((e >> 20) & 63u) + 1u;
        if (e & kRunEmpty) continue;
        unsigned a = tx, b = end < 32u ? end : 32u;
        if (hidden) {
            while (a < b && (hidden >> a & 1u)) a++;
            while (a < b && (hidden >> (b - 1u) & 1u)) b--;
            if (a == b) continue;
        }
        const uint32_t xl = a * 10u, xr = b * 10u;
        if (e & kRunSolid) {
            if (!o.room(3)) return;
            o.p[0] = 0x60000000u | s_bgRgb24[0][e & 0xFFu];
            o.p[1] = yt | xl;
            o.p[2] = ((uint32_t)(sy1 - sy0) << 16) | (xr - xl);
            o.p += 3;
            continue;
        }
        const unsigned u0 = (e & 0xF8u) + ((a - tx) << 3), u1 = u0 + ((b - a) << 3);
        const unsigned v0 = (e & 0xF800u) + ((unsigned)vSub << 8), v1 = v0 + ((unsigned)srcH << 8);
        if (e & (kRunFlipX | kRunFlipY) || u1 == 256u || v1 == 0x10000u) {
            if (!bgMirrored(o, e, a - tx, b - a, (int)xl, (int)xr, sy0, sy1, vSub, srcH, kBgClut << 16)) return;
            continue;
        }
        if (!o.room(9)) return;
        uint32_t *p = o.p;
        p[0] = 0x2C808080u;
        p[1] = yt | xl; p[2] = (kBgClut << 16) + (e & 0xF0000u) + v0 + u0;
        p[3] = yt | xr; p[4] = (kBgPageAttr << 16) | v0 | u1;
        p[5] = yb | xl; p[6] = v1 | u0;
        p[7] = yb | xr; p[8] = v1 | u1;
        o.p = p + 9;
    }
    bgUsed = (unsigned)(o.p - bg.data);
}

extern "C" int g_zfx_rows;
int g_zfx_rows = 192; /* zonefx.c makes this many rows of Water Palace's wave */
/* BG1: 8x8 4bpp tiles with exact 1:1 Dreamcast zonefx_lines() per-band / wave scroll & dual CLUTs. */
void drawBg(const StagePack &pack, int camX, int camY, unsigned frame,
            const uint32_t occLo[30], const uint32_t occHi[30]) {
#if !(SR_CORE && SR_MODEL_BENCH)
    animateNeon(pack, frame);
#endif
    const int kScreenH = g_srViewH, row0 = g_srViewRow; /* row0: DS screen row of line 0 (zonefx_lines) */
    if (!s_bgW || !s_hasBgCh) return;
    const unsigned bgW = s_bgW * 8u, bgH = s_bgH * 8u;
    if (uint32_t *tp = sr::chainPrim(1, 1021)) *tp = kBgTexpage;
    ChainSpan bg = sr::chainSpanBegin(240, kBgZ);
    if (!bg.frag) return;
    unsigned bgUsed = 0;
#if SR_CORE && SR_MODEL_BENCH
    if (s_zfxAttached) {
        g_zfx_rows = row0 + kScreenH < 192 ? row0 + kScreenH : 192;
        const ZfxLine *zl = zonefx_lines();
        const bool waterOn = (pack.zone == 1) && (g_obj_camera[0].flags & 0x1000000u) &&
                             !(g_obj_camera[0].flags & 0x2000000u);
        int waterY = kScreenH;
        if (waterOn) {
            waterY = (int)g_obj_camera[0].water - camY;
            if (waterY < 0) waterY = 0;
            else if (waterY > kScreenH) waterY = kScreenH;
        }
        int sy = 0;
        /* The fixed sky of zones 2, 5 and 7 is one picture as wide as the DS screen: 256 pixels, with an edge there when it
         * repeats (REG-038). As the Dreamcast version (g_bg_zoom, engine/level.c) it is stretched by 5/4. What scrolls
         * below it was made to repeat. */
        if (s_bgW == 32u && zonefx_sky_rows() > 0) {
            int end = zonefx_sky_rows() >= 192 ? kScreenH : zonefx_sky_rows() - row0;
            if (end > kScreenH) end = kScreenH;
            const int t0 = (int)zl[0].y + (row0 < 0 ? 0 : row0 + 11);
            for (int r = 0, h; sy < end; r += h) {
                const int t = (t0 + r) & (int)(bgH - 1u);
                h = 8 - (t & 7);
                int y1 = ((r + h) * 5) >> 2;
                if (y1 > end) {
                    y1 = end;
                    h = ((end - sy) * 4 + 4) / 5;
                }
                emitBgSkyStrip(bg, bgUsed, sy, y1, t >> 3, t & 7, h, occLo, occHi);
                if (!bg.frag) return;
                sy = y1;
            }
        }

        /* The view is 24 rows taller than the DS screen on each side and the backdrop's y starts at 0: rows above its top
         * wrapped to the bottom of the map (RV-89: a dark green band over Leaf Storm). Zones 1 and 4 (y 0..48, a picture
         * 512 rows tall) scroll half as far, which stays inside it; zone 6 (y 48, clouds end at row 240) sits at the
         * top; elsewhere a row above the top repeats the first 8 rows (sky). */
        const bool halfY = row0 < 0 && (pack.zone == 0 || pack.zone == 3 || (pack.zone == 8 && pack.act == 0));
        const bool topY = row0 < 0 && pack.zone == 5;
        const auto line = [&](int r) -> const ZfxLine & {
            const int d = r + row0;
            return zl[d < 0 ? 0 : d > 191 ? 191 : d];
        };
        /* Water Palace under water, Mirage Road's haze: every line has its own scroll. Strips of up to 8 lines, in step with
         * the tile rows, take the scroll of their middle line. */
        const bool hasWave = (pack.zone == 1 || pack.zone == 2 || (pack.zone == 7 && pack.act == 1));
        for (int end; sy < kScreenH; sy = end) {
            const bool under = sy >= waterY;
            const int stop = under ? kScreenH : waterY;
            const ZfxLine a = line(sy);
            const auto lineY = [&](int r) {
                const int y = (int)line(r).y;
                return (halfY ? (y >> 1) - row0 : topY ? -row0 : y) + row0;
            };
            end = sy + 1;
            while (end < stop && line(end).x == a.x && line(end).y == a.y) end++;
            int from = sy, dy = lineY(sy);
            if (hasWave && end - sy < 8 && end < stop) {
                /* the wave moves up and down by 2 rows at the most: that much, a strip stays on its tile row */
                const int off = (dy + sy) & 7;
                if (off <= 2) dy -= off;
                else if (off >= 6) dy += 8 - off;
                end = sy + (off <= 2 || off >= 6 ? 8 : 8 - off);
                if (end > stop) end = stop;
                from = (sy + end) >> 1;
            }
            const int x0 = (int)(line(from).x & (bgW - 1u));
            for (int q = sy, h; q < end; q += h) { /* cut at the tile rows */
                int t = dy + q;
                t = t < 0 ? t & 7 : t & (int)(bgH - 1u);
                h = 8 - (t & 7);
                if (q + h > end) h = end - q;
                emitBgTileStrip(bg, bgUsed, q, h, t >> 3, t & 7, x0, under ? kBgTintClut : kBgClut, occLo, occHi);
                if (!bg.frag) return;
            }
        }
        sr::chainSpanEnd(bg, bgUsed);
        g_srBenchBgWords = bgUsed;
        return;
    }
#endif

    int bgX = 0, bgY = 0;
    const int mapH = (int)pack.heightPx > 256 ? (int)pack.heightPx : 256;
    if (pack.zone == 1) {
        bgX = (camX >> 4);
        bgY = (camY * 34) / (mapH - 192);
    } else if (pack.zone == 3) {
        bgX = camX / 18;
        bgY = (camY * 48) / (mapH - 192);
    } else {
        bgX = camX / 14;
        bgY = (camY * 48) / (mapH - 192);
    }
    if (bgX < 0) bgX = 0;
    if (bgY < 0) bgY = 0;
    const int offY = bgY & 7;
    const int baseTy = (bgY >> 3);
    for (int row = 0; row * 8 - offY < kScreenH; row++) {
        const int sy = row * 8 - offY;
        const bool water = pack.zone == 1 && sy >= 140;
        int rowX = bgX;
        uint32_t clutBase = kBgClut;
        if (water) {
            clutBase = kBgTintClut;
            rowX += (int)s_sin[((sy * 3 + (int)frame * 5) >> 3) & 63] >> 3;
        }
        const int ty = (baseTy + row) & (int)(s_bgH - 1);
        emitBgTileStrip(bg, bgUsed, sy, 8, ty, 0, rowX, clutBase, occLo, occHi);
        if (!bg.frag) return;
    }
    sr::chainSpanEnd(bg, bgUsed);
    g_srBenchBgWords = bgUsed;
}

}  // namespace

namespace sr {

const StageSection *stageSection(const StagePack &pack, const char *tag) {
    for (unsigned i = 0; i < pack.count; i++)
        if (tagIs(pack.sections[i], tag)) return &pack.sections[i];
    return nullptr;
}

__attribute__((optimize("Os"))) bool stageParse(StagePack &out, const uint8_t *image, uint32_t size) {
    out = {};
    s_bgW = 0; /* a boss stage has no backdrop and is not uploaded */
    if (!image || size < 32 || image[0] != 'R' || image[1] != 'P' || image[2] != 'A' || image[3] != 'K') return false;
    if (le16(image + 4) != 1) return false;
    const unsigned count = le16(image + 6);
    if (count == 0 || count > 32) return false;
    if (le32(image + 8) != size || 32 + count * 16 > size) return false;
    out.image = image;
    out.size = size;
    out.count = count;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *e = image + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if ((off & 2047) || off < 32 + count * 16 || off > size || len > size - off) return false;
        StageSection &s = out.sections[i];
        for (int k = 0; k < 4; k++) s.tag[k] = (char)e[k];
        s.tag[4] = 0;
        s.data = image + off;
        s.size = len;
    }
    const StageSection *info = stageSection(out, "INFO");
    if (!info || info->size < 36) return false;
    const uint8_t *p = info->data;
    out.stage = p[0];
    out.zone = p[1];
    out.act = p[2];
    out.flags = p[3];
    out.blocksW = le16(p + 4);
    out.blocksH = le16(p + 6);
    out.numBlocks = le16(p + 8);
    out.numChars = le16(p + 10);
    out.regionCols = p[12];
    out.regionRows = p[13];
    out.objects = le32(p + 16);
    out.rings = le32(p + 20);
    out.decor = le32(p + 24);
    out.widthPx = le32(p + 28);
    out.heightPx = le32(p + 32);
    return out.blocksW && out.blocksH && out.numBlocks;
}

/* once a stage: for size (this file is -O2; the resident image has little room) */
__attribute__((optimize("Os"))) bool stageUpload(StagePack &pack) {
    lowSlotStage();
    s_bgW = 0; /* no backdrop until its runs are made */
    for (unsigned i = 0; i < kVramSlots; i++) s_texKey[i] = 0;
    for (unsigned i = 0; i < kBlocks; i++) s_blockSlot[i] = 0xFFu;
    s_texNext = 0;
    const StageSection *vram = stageSection(pack, "VRAM");
    if (!vram || (vram->size % 16)) return false;
    for (uint32_t off = 0; off + 16 <= vram->size; off += 16) {
        const uint8_t *e = vram->data + off;
        char tag[5] = {(char)e[0], (char)e[1], (char)e[2], (char)e[3], 0};
        unsigned x = le16(e + 4), y = le16(e + 6), w = le16(e + 8), h = le16(e + 10);
        if (tag[0] == 'C' && tag[1] == 'H' && tag[2] == 'R') continue; /* P05b composes 64x64 blocks directly from RAM CHR0 -> frees (320..447, 0..255) for BAC sprites! */
        if (tag[0] == 'C' && tag[1] == 'L' && tag[2] == 'U') { x = 0; y = 496; } /* row 496: 256-color stage CLUT (below FB1 y=256..495!) */
        if (tag[0] == 'B' && tag[1] == 'G' && tag[2] == 'P') { x = 0; y = 497; } /* row 497: 16x16-color BG1 CLUTs */
        const StageSection *src = stageSection(pack, tag);
        if (!src || w == 0 || h == 0 || x + w > 1024 || y + h > 512) continue;
        if (w * h * 2 > src->size) continue;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(src->data),
                               {.pos = {{.x = (int16_t)x, .y = (int16_t)y}},
                                .size = {{.w = (int16_t)w, .h = (int16_t)h}}});
        SR_DBG(sr_dbgVramMark((int)x, (int)y, (int)w, (int)h));
    }
    const StageSection *e = stageSection(pack, "CHRE"), *o = stageSection(pack, "CHRO");
    if (e && e->size >= 128)
        for (unsigned i = 0; i < 128; i++) s_emptyBits[i] = e->data[i];
    else
        for (unsigned i = 0; i < 128; i++) s_emptyBits[i] = 0;
    const StageSection *bgpl = stageSection(pack, "BGPL");
    if (bgpl && bgpl->size >= 512) {
        for (unsigned i = 0; i < 256; i++) {
            s_bgPal[i] = le16(bgpl->data + i * 2);
            s_bgRgb24[0][i] = ps1Bgr555ToRgb24(s_bgPal[i]);
            s_bgRgb24[1][i] = s_bgRgb24[0][i];
        }
    }
    const StageSection *bgpt = stageSection(pack, "BGPT");
    s_backdropBgr = (bgpt && bgpt->size >= 4) ? le32(bgpt->data) : 0u;
    const StageSection *bgch = stageSection(pack, "BGCH");
    s_hasBgCh = (bgch != nullptr);
    const StageSection *bgmp = stageSection(pack, "BGMP");
    if (bgch && bgch->data && bgch->size >= 32768u && bgmp && bgmp->data && bgmp->size >= 4) {
        const unsigned bw = le16(bgmp->data), bh = le16(bgmp->data + 2);
        uint8_t *solid = reinterpret_cast<uint8_t *>(s_texWords); /* free until the first block is drawn */
        bgFindSolid(bgch->data, solid);
        if (bgmp->size >= 4 + bw * bh * 2) bgFindRuns(reinterpret_cast<const uint16_t *>(bgmp->data + 4), bw, bh, solid);
    }
    if (pack.zone == 1) buildTintPalette(pack);
#if SR_CORE && SR_MODEL_BENCH
    s_zfxAttached = false;
    for (int k = 0; k < 4; k++) s_zfxSentOk[k] = 0;
    const StageSection *clut = stageSection(pack, "CLUT");
    for (unsigned i = 0; i < 256; i++)
        s_zfxMapPal[i] = (clut && clut->size >= 512) ? ps1ToDc1555(le16(clut->data + i * 2)) : 0;
    s_zfxNumBgPals = 0;
    if (bgpl && bgpl->size >= 512) {
        for (unsigned i = 0; i < 256; i++) s_zfxBgPals[0][i] = ps1ToDc1555(le16(bgpl->data + i * 2));
        s_zfxNumBgPals = 1;
        const StageSection *bgap = stageSection(pack, "BGAP");
        if (bgap && bgap->size >= 2) {
            unsigned extra = le16(bgap->data);
            if (extra > kMaxBgPals - 1u) extra = kMaxBgPals - 1u;
            for (unsigned p = 0; p < extra && 2u + (p + 1u) * 512u <= bgap->size; p++) {
                const uint8_t *src = bgap->data + 2u + p * 512u;
                for (unsigned i = 0; i < 256; i++) s_zfxBgPals[1 + p][i] = ps1ToDc1555(le16(src + i * 2));
                s_zfxNumBgPals = (int)(2 + p);
            }
        }
    }
#endif
    if (o && o->size >= 128)
        for (unsigned i = 0; i < 128; i++) s_opaqueBits[i] = o->data[i];
    else
        for (unsigned i = 0; i < 128; i++) s_opaqueBits[i] = 0;
    for (unsigned i = 0; i < 256; i++) s_blockOpaque[i] = 0;
    for (unsigned i = 0; i < kBlocks; i++) s_blockBox[i] = 0;
    const StageSection *blk = stageSection(pack, "BLKS");
    if (blk && blk->data) {
        const unsigned maxB = pack.numBlocks < kBlocks ? pack.numBlocks : kBlocks;
        for (unsigned b = 1; b < maxB && (b + 1u) * 128u <= blk->size; b++) {
            const uint8_t *t = blk->data + b * 128u;
            bool allOp = true;
            unsigned x0 = 8, y0 = 8, x1 = 0, y1 = 0;
            for (unsigned ty = 0; ty < 8u; ty++) {
                for (unsigned tx = 0; tx < 8u; tx++) {
                    const unsigned ch = le16(t + (ty * 8u + tx) * 2u) & 0x3FFu;
                    if (!opaqueChar(ch)) allOp = false;
                    if (!emptyChar(ch)) {
                        if (tx < x0) x0 = tx;
                        if (ty < y0) y0 = ty;
                        if (tx + 1u > x1) x1 = tx + 1u;
                        if (ty + 1u > y1) y1 = ty + 1u;
                    }
                }
            }
            if (allOp) s_blockOpaque[b >> 3] |= (uint8_t)(1u << (b & 7));
            if (x0 < x1) {
                s_blockBox[b] = (uint16_t)(0x8000u | x0 | (y0 << 3) | ((x1 - x0 - 1u) << 6) | ((y1 - y0 - 1u) << 9));
            }
        }
    }
    return true;
}

uint32_t stageBackdropBgr() {
    uint32_t col = (s_backdropBgr == 0x00ff00ffu) ? 0x000000u : s_backdropBgr;
#if SR_CORE && SR_MODEL_BENCH
    if (s_zfxAttached && s_zfxZone == 3) {
        int evy = zonefx_bldy_level();
        if (evy > 0) {
            if (evy > 16) evy = 16;
            uint32_t r = col & 0xffu, g = (col >> 8) & 0xffu, b = (col >> 16) & 0xffu;
            r -= (r * (uint32_t)evy) >> 4;
            g -= (g * (uint32_t)evy) >> 4;
            b -= (b * (uint32_t)evy) >> 4;
            col = (b << 16) | (g << 8) | r;
        }
    }
#endif
    return col & 0x00ffffffu;
}

void stageZoneFxAttach(int zone, int act) {
#if SR_CORE && SR_MODEL_BENCH
    /* Exact order: zonefx_init() zeroes s_base, so zonefx_host_palettes() MUST run AFTER it! */
    s_zfxZone = zone;
    zonefx_init(nullptr, zone, act);
    if (lowSlotIsBoss()) s_zfxNumBgPals = 0;   /* a boss act: no 2D background */
    zonefx_host_palettes(s_zfxMapPal, s_zfxNumBgPals > 0 ? s_zfxBgPals[0] : nullptr, s_zfxNumBgPals);
    zonefx_host_reinit_palettes();
    zonefx_update();
    for (int k = 0; k < 4; k++) s_zfxSentOk[k] = 0;
    s_zfxAttached = true;
#else
    (void)zone; (void)act;
#endif
}

void stageZoneFxSync(const StagePack &pack) {
#if SR_CORE && SR_MODEL_BENCH
    if (!s_zfxAttached) return;
    static const int16_t kRow[4] = {496, 497, 507, 498};
    const int nPal = (pack.zone == 1) ? 4 : 2;
    uint16_t tmp[256];
    for (int k = 0; k < nPal; k++) {
        const uint16_t *src = zonefx_palette(k);
        if (!src) continue;
        const uint16_t gen = zonefx_palette_gen(k);
        if (s_zfxSentOk[k] && gen == s_zfxGen[k]) continue;
        s_zfxGen[k] = gen;
        unsigned lo = 256, hi = 0;
        if (!s_zfxSentOk[k]) {
            lo = 0; hi = 256;
        } else {
            const uint32_t *a32 = reinterpret_cast<const uint32_t *>(s_zfxSent[k]);
            const uint32_t *b32 = reinterpret_cast<const uint32_t *>(src);
            for (unsigned i = 0; i < 128u; i++) {
                if (a32[i] != b32[i]) {
                    if ((i << 1) < lo) lo = i << 1;
                    hi = (i << 1) + 2u;
                }
            }
        }
        if (lo >= hi) continue;
        lo &= ~15u;
        hi = (hi + 15u) & ~15u;
        if (hi > 256u) hi = 256u;
        const bool isBg = (k == 1 || k == 3);
        const int bgBank = (k == 3) ? 1 : 0;
        for (unsigned i = lo; i < hi; i++) {
            s_zfxSent[k][i] = src[i];
            const bool tr = isBg ? ((i & 15u) == 0u) : (i == 0u);
            const uint16_t ps1c = dcToPs1Bgr(src[i], tr);
            tmp[i - lo] = ps1c;
            if (isBg) s_bgRgb24[bgBank][i] = ps1Bgr555ToRgb24(ps1c);
        }
        sr::chainWait();
        sr::gpuUploadVram(tmp, {.pos = {{.x = (int16_t)lo, .y = kRow[k]}}, .size = {{.w = (int16_t)(hi - lo), .h = 1}}});
        if (!s_zfxSentOk[k]) {
            SR_DBG(sr_dbgVramMark(0, kRow[k], 256, 1));
            s_zfxSentOk[k] = 1;
        }
    }
#else
    (void)pack;
#endif
}

unsigned stageBlockC(const StagePack &pack, unsigned blockId, int baseX, int baseY, uint32_t *out, unsigned maxWords) {
    return blockWalk(pack, blockId, baseX, baseY, out, maxWords, 0x808080);
}

extern "C" unsigned srStageBlockFallback(const StagePack *pack, unsigned blockId, int baseX, int baseY,
                                         uint32_t *out, unsigned maxWords) {
    return pack ? stageBlockC(*pack, blockId, baseX, baseY, out, maxWords) : 0;
}

static inline unsigned texFind(unsigned id) {
    if (id < kBlocks) {
        const uint8_t sl = s_blockSlot[id];
        return sl < kVramSlots ? (unsigned)sl : kVramSlots;
    }
    for (unsigned i = 0; i < kVramSlots; i++)
        if (s_texKey[i] == (uint16_t)(id + 1)) return i;
    return kVramSlots;
}

static void texSetSlot(unsigned slot, unsigned id) {
    const uint16_t prev = s_texKey[slot];
    if (prev && (unsigned)(prev - 1) < kBlocks) s_blockSlot[prev - 1] = 0xFFu;
    s_texKey[slot] = (uint16_t)(id + 1);
    if (id < kBlocks) s_blockSlot[id] = (uint8_t)slot;
}

/* Slots lent to the UI (stageLendUiPage): never allocated while lent. */
static uint32_t s_lentMask;

static unsigned texAlloc(unsigned id, uint32_t pinMask) {
    for (unsigned i = 0; i < kVramSlots; i++)
        if (!s_texKey[i] && !(s_lentMask & (1u << i))) { texSetSlot(i, id); return i; }
    pinMask |= s_lentMask;
    for (unsigned tries = 0; tries < kVramSlots; tries++) {
        const unsigned i = s_texNext++ & (kVramSlots - 1);
        if ((pinMask & (1u << i)) == 0) {
            texSetSlot(i, id);
            return i;
        }
    }
    return kVramSlots; /* every slot is in use this frame: texShare */
}

/* The part of a cell the screen shows, in its pixels: a block at the left edge shows its right side only. */
struct TexNeed {
    int8_t u0, v0, u1, v1;
    void add(const TexNeed &o) {
        if (o.u0 < u0) u0 = o.u0;
        if (o.v0 < v0) v0 = o.v0;
        if (o.u1 > u1) u1 = o.u1;
        if (o.v1 > v1) v1 = o.v1;
    }
};
static TexNeed s_texNeed[kVramSlots];   /* of the block in each pinned cell, this frame */
static uint16_t s_texGuest[kVramSlots]; /* id + 1 of the second block in a cell, this frame only */

/* The title card and the results cover the stage: they borrow the block-cache cells of x 768..831, y 0..255
 * (slots 0,1,4,5,8,9,12,13 = one 4bpp texture page at (768,0)) for their background art (ps1_spr.cpp). */
void stageLendUiPage(bool lend) {
    constexpr uint32_t kUiMask = (1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) | (1u << 8) | (1u << 9) |
                                 (1u << 12) | (1u << 13);
    if (lend) {
        for (unsigned i = 0; i < kVramSlots; i++) {
            if (!(kUiMask & (1u << i)) || !s_texKey[i]) continue;
            const uint16_t prev = s_texKey[i];
            if ((unsigned)(prev - 1) < kBlocks) s_blockSlot[prev - 1] = 0xFFu;
            s_texKey[i] = 0;
        }
        s_lentMask = kUiMask;
    } else {
        s_lentMask = 0;
    }
}

/* Compose the block directly into s_texWords using 32-bit word ops (little-endian PS1: 4 pixels/word). */
static bool texUploadBlock(const StagePack &pack, unsigned id, unsigned slot, const TexNeed &part = {0, 0, 64, 64}) {
    const StageSection *blk = stageSection(pack, "BLKS");
    const StageSection *chr = stageSection(pack, "CHR0");
    if (!blk || !chr || chr->size < 65536 || id * 128u + 128u > blk->size) return false;
    const uint8_t *tiles = blk->data + id * 128;
    const uint8_t *chrPage = chr->data;
    uint32_t *dstWords = reinterpret_cast<uint32_t *>(s_texWords);
    for (unsigned i = 0; i < 1024; i++) dstWords[i] = 0;
    uint8_t *dstBytes = reinterpret_cast<uint8_t *>(s_texWords);
    for (unsigned ty = 0; ty < 8; ty++) {
        for (unsigned tx = 0; tx < 8; tx++) {
            const uint16_t w = le16(tiles + (ty * 8 + tx) * 2);
            const unsigned ch = w & 0x3FF;
            if (emptyChar(ch)) continue;
            const bool hf = (w & 0x400) != 0, vf = (w & 0x800) != 0;
            const uint8_t *src = chrPage + ((ch >> 5) << 11) + ((ch & 31) << 3);
            if (!hf) {
                for (unsigned py = 0; py < 8; py++) {
                    const uint32_t *s32 = reinterpret_cast<const uint32_t *>(src + ((vf ? 7 - py : py) << 8));
                    uint32_t *d32 = dstWords + (((ty << 3) + py) << 4) + (tx << 1);
                    d32[0] = s32[0];
                    d32[1] = s32[1];
                }
            } else {
                for (unsigned py = 0; py < 8; py++) {
                    const uint8_t *sr = src + ((vf ? 7 - py : py) << 8);
                    uint8_t *dr = dstBytes + (((ty << 3) + py) << 6) + (tx << 3);
                    dr[0] = sr[7]; dr[1] = sr[6]; dr[2] = sr[5]; dr[3] = sr[4];
                    dr[4] = sr[3]; dr[5] = sr[2]; dr[6] = sr[1]; dr[7] = sr[0];
                }
            }
        }
    }
    const unsigned page = slot >> 4, cell = slot & 15;
    const int x = (int)kVramPageX + (int)(cell & 3) * 32;
    const int y = (int)page * 256 + (int)(cell >> 2) * 64;
    const unsigned w = (unsigned)(part.u1 - part.u0) >> 1, h = (unsigned)(part.v1 - part.v0);
    if (w < 32u) /* the part's rows, one after the other */
        for (unsigned r = 0; r < h; r++)
            for (unsigned i = 0; i < w; i++) s_texWords[r * w + i] = s_texWords[((unsigned)part.v0 + r) * 32u + ((unsigned)part.u0 >> 1) + i];
    else if (part.v0)
        for (unsigned i = 0; i < h * 32u; i++) s_texWords[i] = s_texWords[(unsigned)part.v0 * 32u + i];
    sr::chainWait();
    sr::gpuUploadVram(s_texWords,
                           {.pos = {{.x = (int16_t)(x + (part.u0 >> 1)), .y = (int16_t)(y + part.v0)}},
                            .size = {{.w = (int16_t)w, .h = (int16_t)h}}});
    SR_DBG(sr_dbgVramMark(x, y, 32, 64));
    return true;
}

uint32_t g_srBlockMisses; /* blocks not drawn: more on screen than cells, and no cell to share */

/* More blocks on screen than cells (36 at the most, in 4 places of the game; 24 cells are left under the title card): a
 * block takes the part of another one's cell that the screen does not show. What the screen cuts off at the left edge is
 * what it shows at the right one, so the blocks of the two edges go together. */
__attribute__((noinline, optimize("Os"))) static bool texGuestIn(const StagePack &pack, unsigned id, TexNeed n) {
    n.u0 = (int8_t)((n.u0 + 3) & ~3);
    n.u1 = (int8_t)(n.u1 & ~3);
    if (n.u0 >= n.u1) return true; /* 1 to 3 pixels at the edge of the screen */
    for (unsigned i = 0; i < kVramSlots && g_srViewH == 240; i++) { /* a second view may need the other part */
        const TexNeed &o = s_texNeed[i];
        if ((s_lentMask & (1u << i)) || s_texGuest[i] || o.u1 <= o.u0) continue;
        if (n.u0 < o.u1 && o.u0 < n.u1 && n.v0 < o.v1 && o.v0 < n.v1) continue;
        if (!texUploadBlock(pack, id, i, n)) return false;
        s_texGuest[i] = (uint16_t)(id + 1);
        s_blockSlot[id] = (uint8_t)i;
        return true;
    }
    return false;
}

/* A block that no cell has room for: another one becomes a guest and leaves its cell. */
__attribute__((noinline, optimize("Os"))) static void texShare(const StagePack &pack, unsigned id, const TexNeed &n) {
    if (texGuestIn(pack, id, n)) return;
    for (unsigned i = 0; i < kVramSlots; i++) {
        const unsigned key = s_texKey[i];
        if ((s_lentMask & (1u << i)) || s_texGuest[i] || !key || key > kBlocks || !texGuestIn(pack, key - 1u, s_texNeed[i])) continue;
        s_texKey[i] = 0; /* its block has another cell now */
        texSetSlot(i, id);
        s_texNeed[i] = n;
        texUploadBlock(pack, id, i);
        return;
    }
    g_srBlockMisses++;
}

static void texFrameBegin() {
    for (unsigned i = 0; i < kVramSlots; i++) {
        s_texNeed[i] = {64, 64, 0, 0};
        if (!s_texGuest[i]) continue; /* a shared cell holds no whole block */
        s_blockSlot[s_texGuest[i] - 1] = 0xFFu;
        if (s_texKey[i] && s_texKey[i] <= kBlocks) s_blockSlot[s_texKey[i] - 1] = 0xFFu;
        s_texGuest[i] = s_texKey[i] = 0;
    }
}

bool g_srStageHidden;
void stageDraw(const StagePack &pack, int camX, int camY, unsigned frame, bool second) {
    const int kScreenH = g_srViewH;
    static uint32_t pinMask; /* the cells this frame draws from: the second view keeps the first one's */
    g_srBenchLayerBlocks = 0;
    g_srBenchLayerWords = 0;
    if (!second) stageZoneFxSync(pack);
    const StageSection *la = stageSection(pack, "LAYA");
    const StageSection *lb = stageSection(pack, "LAYB");
    const unsigned laW = (la && la->data && la->size >= 4) ? le16(la->data) : 0u;
    const unsigned laH = (la && la->data && la->size >= 4) ? le16(la->data + 2) : 0u;
    const bool laValid = (laW && laH && la->size >= 4 + laW * laH * 2);
    /* what this picture draws, back layer first: at most 7 x 5 blocks of either layer */
    struct Seen {
        uint16_t id;
        int16_t dx, dy;
        uint8_t ox, oy, bw, bh;
    } seen[72];
    unsigned nseen = 0, nback = 0;
    unsigned ids[64]; /* the blocks that no cell holds */
    TexNeed need[64];
    unsigned nids = 0;
    if (!second) {
        texFrameBegin();
        pinMask = 0;
    }
    uint32_t occLo[30] = {};
    uint32_t occHi[30] = {};
    const int bx0 = camX >> 6, bx1 = (camX + kScreenW - 1) >> 6;
    const int by0 = camY >> 6, by1 = (camY + kScreenH - 1) >> 6;
    for (int layer = 0; layer < 2; layer++) {
        const StageSection *map = layer ? la : lb;
        if (layer) nback = nseen;
        if (!map || !map->data || map->size < 4) continue;
        const int w = le16(map->data), h = le16(map->data + 2);
        if (!w || !h || map->size < 4 + (unsigned)(w * h) * 2) continue;
        const int xa = bx0 < 0 ? 0 : bx0, xb = bx1 < w ? bx1 : w - 1;
        const int ya = by0 < 0 ? 0 : by0, yb = by1 < h ? by1 : h - 1;
        for (int by = ya; by <= yb; by++) {
            const uint16_t *row = reinterpret_cast<const uint16_t *>(map->data + 4) + by * w;
            /* the front layer's row, to skip what lies behind an opaque block of it */
            const uint16_t *front = layer == 0 && laValid && by < (int)laH
                                        ? reinterpret_cast<const uint16_t *>(la->data + 4) + by * (int)laW : nullptr;
            const int baseY = by * 64 - camY;
            for (int bx = xa; bx <= xb; bx++) {
                const unsigned id = row[bx];
                if (!id) continue;
                if (front && bx < (int)laW) {
                    const unsigned aId = front[bx];
                    if (aId && aId < kBlocks && ((s_blockOpaque[aId >> 3] >> (aId & 7)) & 1u)) continue;
                }
                const int baseX = bx * 64 - camX;
                int dx = baseX, dy = baseY, bw = 64, bh = 64, ox = 0, oy = 0;
                if (id < kBlocks) {
                    const unsigned box = s_blockBox[id];
                    if (!box) continue;
                    ox = (int)(box & 7u) << 3;
                    oy = (int)((box >> 3) & 7u) << 3;
                    bw = (int)(((box >> 6) & 7u) + 1u) << 3;
                    bh = (int)(((box >> 9) & 7u) + 1u) << 3;
                    dx += ox;
                    dy += oy;
                }
                /* the block's tight box, cut at the screen's edges */
                if (dx < 0) { ox -= dx; bw += dx; dx = 0; }
                if (dy < 0) { oy -= dy; bh += dy; dy = 0; }
                if (dx + bw > kScreenW) bw = kScreenW - dx;
                if (dy + bh > kScreenH) bh = kScreenH - dy;
                if (bw <= 0 || bh <= 0) continue;
                seen[nseen++] = {(uint16_t)id, (int16_t)dx, (int16_t)dy, (uint8_t)ox, (uint8_t)oy, (uint8_t)bw, (uint8_t)bh};

                if (id < kBlocks && ((s_blockOpaque[id >> 3] >> (id & 7)) & 1u)) {
                    int cx0 = (baseX + 7) >> 3;
                    int cx1 = (baseX + 64) >> 3;
                    int cy0 = (baseY + 7) >> 3;
                    int cy1 = (baseY + 64) >> 3;
                    if (cx0 < 0) cx0 = 0;
                    if (cx1 > 40) cx1 = 40;
                    if (cy0 < 0) cy0 = 0;
                    if (cy1 > 30) cy1 = 30;
                    if (cx0 < cx1 && cy0 < cy1) {
                        uint32_t bLo = 0, bHi = 0;
                        if (cx0 < 32) {
                            const int e0 = cx1 < 32 ? cx1 : 32;
                            bLo = (e0 == 32 ? 0xFFFFFFFFu : ((1u << e0) - 1u)) & ~((1u << cx0) - 1u);
                        }
                        if (cx1 > 32) {
                            const int s1 = cx0 > 32 ? (cx0 - 32) : 0;
                            const int e1 = cx1 - 32;
                            bHi = ((1u << e1) - 1u) & ~((1u << s1) - 1u);
                        }
                        for (int cy = cy0; cy < cy1; cy++) {
                            occLo[cy] |= bLo;
                            occHi[cy] |= bHi;
                        }
                    }
                }
                /* a cell that holds a block of this picture stays: no block of it is ever evicted */
                const TexNeed see = {(int8_t)(baseX < 0 ? -baseX : 0), (int8_t)(baseY < 0 ? -baseY : 0),
                                     (int8_t)(baseX + 64 > kScreenW ? kScreenW - baseX : 64),
                                     (int8_t)(baseY + 64 > kScreenH ? kScreenH - baseY : 64)};
                const unsigned sl = texFind(id);
                if (sl < kVramSlots) {
                    pinMask |= 1u << sl;
                    if (s_texGuest[sl] != id + 1u) s_texNeed[sl].add(see);
                    continue;
                }
                unsigned k = 0;
                while (k < nids && ids[k] != id) k++;
                if (k < nids) need[k].add(see);
                else if (nids < 64) { need[nids] = see; ids[nids++] = id; }
            }
        }
    }
    if (!g_srStageHidden) drawBg(pack, camX, camY, frame, occLo, occHi);
    unsigned uploaded = 0;
    for (unsigned k = 0; k < nids; k++) {
        const unsigned slot = texAlloc(ids[k], pinMask);
        if (slot == kVramSlots) {
            if (ids[k] < kBlocks) texShare(pack, ids[k], need[k]);
            continue;
        }
        pinMask |= (1u << slot);
        s_texNeed[slot] = need[k];
        if (!texUploadBlock(pack, ids[k], slot)) {
            if (ids[k] < kBlocks) s_blockSlot[ids[k]] = 0xFFu;
            s_texKey[slot] = 0;
        }
        uploaded++;
    }
    /* Lookahead pre-warming: when no visible blocks missed cache, pre-warm 1 block in the
     * next column/row just outside the viewport so scrolling at boost speed avoids multi-block spikes! */
    if (uploaded == 0) {
        const int aheadX[2] = {bx1 + 1, bx0 - 1};
        for (int side = 0; side < 2 && uploaded == 0; side++) {
            const int bx = aheadX[side];
            for (int layer = 0; layer < 2 && uploaded == 0; layer++) {
                const StageSection *map = layer ? la : lb;
                if (!map || map->size < 4) continue;
                const unsigned w = le16(map->data), h = le16(map->data + 2);
                if (!w || !h || map->size < 4 + w * h * 2) continue;
                for (int by = by0; by <= by1 && uploaded == 0; by++) {
                    const unsigned id = layerId(*map, w, h, bx, by);
                    if (!id || texFind(id) != kVramSlots) continue;
                    const unsigned slot = texAlloc(id, pinMask);
                    if (slot == kVramSlots) { uploaded++; break; }
                    pinMask |= (1u << slot);
                    if (!texUploadBlock(pack, id, slot)) {
                        if (id < kBlocks) s_blockSlot[id] = 0xFFu;
                        s_texKey[slot] = 0;
                    }
                    uploaded++;
                }
            }
        }
    }
    if (g_srStageHidden) return; /* the cache is ready for the moment the title card goes */
    int waterSplitY = kScreenH;
#if SR_CORE && SR_MODEL_BENCH
    if (s_zfxAttached && pack.zone == 1 && (g_obj_camera[0].flags & 0x1000000u) && !(g_obj_camera[0].flags & 0x2000000u)) {
        waterSplitY = (int)g_obj_camera[0].water - camY;
        if (waterSplitY < 0) waterSplitY = 0;
        else if (waterSplitY > kScreenH) waterSplitY = kScreenH;
    }
#endif
    for (unsigned n = 0; n < nseen; n++) {
        const int layer = n >= nback;
        const unsigned id = seen[n].id;
        const int dx = seen[n].dx, dy = seen[n].dy, bw = seen[n].bw, bh = seen[n].bh;
        const unsigned ox = seen[n].ox, oy = seen[n].oy;
        const unsigned slot = texFind(id);
        if (slot == kVramSlots) continue;
        const unsigned page = slot >> 4, cell = slot & 15;
        const unsigned sx = (cell & 3) * 64u + ox;
        const unsigned sy = (cell >> 2) * 64u + oy;
        if (dy + bh <= waterSplitY) {
            if (uint32_t *p = chainPrim(5, kLayerZ[layer])) {
                p[0] = page ? kVramPage1 : kVramPage0;
                p[1] = 0x64808080u;
                p[2] = xy(dx, dy);
                p[3] = clutuv(kStageClut, sx, sy);
                p[4] = ((uint32_t)bh << 16) | (uint32_t)bw;
            }
            g_srBenchLayerWords = g_srBenchLayerWords + 5;
        } else if (dy >= waterSplitY) {
            if (uint32_t *p = chainPrim(5, kLayerZ[layer])) {
                p[0] = page ? kVramPage1 : kVramPage0;
                p[1] = 0x64808080u;
                p[2] = xy(dx, dy);
                p[3] = clutuv(kStageTintClut, sx, sy);
                p[4] = ((uint32_t)bh << 16) | (uint32_t)bw;
            }
            g_srBenchLayerWords = g_srBenchLayerWords + 5;
        } else {
            /* Block straddles the Water Palace surface: emit exact dual-CLUT top + bottom slices. */
            const int hTop = waterSplitY - dy;
            const int hBot = bh - hTop;
            if (uint32_t *p = chainPrim(5, kLayerZ[layer])) {
                p[0] = page ? kVramPage1 : kVramPage0;
                p[1] = 0x64808080u;
                p[2] = xy(dx, dy);
                p[3] = clutuv(kStageClut, sx, sy);
                p[4] = ((uint32_t)hTop << 16) | (uint32_t)bw;
            }
            if (uint32_t *p = chainPrim(5, kLayerZ[layer])) {
                p[0] = page ? kVramPage1 : kVramPage0;
                p[1] = 0x64808080u;
                p[2] = xy(dx, waterSplitY);
                p[3] = clutuv(kStageTintClut, sx, sy + (unsigned)hTop);
                p[4] = ((uint32_t)hBot << 16) | (uint32_t)bw;
            }
            g_srBenchLayerWords = g_srBenchLayerWords + 10;
        }
        g_srBenchLayerBlocks = g_srBenchLayerBlocks + 1;
    }
#if !(SR_CORE && SR_MODEL_BENCH)
    /* P05 bench fallback (without zonefx runtime): simple tint/darkness passes */
    if (pack.zone == 1) {
        if (uint32_t *p = chainPrim(4, 62)) {
            p[0] = 0x2A600000u;
            p[1] = xy(0, 140);
            p[2] = xy(kScreenW, 140);
            p[3] = xy(0, kScreenH);
        }
    }
    if (pack.zone == 3) {
        if (uint32_t *p = chainPrim(4, 60)) {
            p[0] = 0x2A000000u;
            p[1] = xy(0, 0);
            p[2] = xy(kScreenW, 0);
            p[3] = xy(0, kScreenH);
        }
    }
#endif
}

}  // namespace sr

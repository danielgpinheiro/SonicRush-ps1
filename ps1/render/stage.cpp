/* P05: stage pack parsing, VRAM uploads and the C reference layer/BG walk. */
#pragma GCC optimize("O2")
#include "render/stage.hh"

#include <stddef.h>
#include <stdint.h>

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>

#include "debug_overlay.h"
#include "gpu_chain.hh"

extern psyqo::GPU *g_ps1GPU;
volatile uint32_t g_srBenchBgWords, g_srBenchLayerBlocks, g_srBenchLayerWords;

namespace {

using namespace sr;

constexpr uint32_t kStageTexpage = 0xE1000000u | 8u | (1u << 7); /* x 512, 8bpp: even page base */
constexpr uint32_t kStageClut = (496u << 6) | (0u >> 4);
constexpr uint32_t kBgTexpage = 0xE1000000u | 7u; /* x 448, 4bpp */
constexpr uint32_t kStagePageAttr = kStageTexpage & 0xffffu;
constexpr uint32_t kBgPageAttr = kBgTexpage & 0xffffu;
constexpr uint32_t kBgClut = (497u << 6) | (0u >> 4);
constexpr uint32_t kBgTintClut = (498u << 6) | (0u >> 4);

/* Keep CHRE/CHRO in normal RAM (never in Scratchpad 0x1F800000..0x1F8001FF which pm1/limb_hot.S uses!). */
static uint8_t s_emptyBits[128];
static uint8_t s_opaqueBits[128];

constexpr int kScreenW = 320, kScreenH = 240;
constexpr int kLayerZ[2] = {940, 85}; /* layer B behind OBJ prio2, layer A between OBJ prio1 & prio0 */
constexpr int kBgZ = 1020;
constexpr unsigned kBgCacheMax = 8192;
static uint8_t s_bgRun[kBgCacheMax];
static const uint8_t *s_bgRunMap;
static unsigned s_bgRunTiles;
static uint16_t s_bgPal[256];

/* P05b: one 64x64 8bpp texture per block, composed from the resident CHR0 page and uploaded once.
 * The layer pass then queues one variable-size sprite (plus its texture-page command) per block. */
constexpr unsigned kVramSlots = 32;
constexpr unsigned kVramPageX = 768;
constexpr uint32_t kVramPage0 = 0xE1000000u | (kVramPageX / 64u) | (1u << 7); /* 8bpp */
constexpr uint32_t kVramPage1 = kVramPage0 | (1u << 4);                       /* y 256 */
static uint16_t s_texKey[kVramSlots]; /* 0 = empty, else block id + 1 */
static uint8_t s_texNext;
static uint16_t s_texWords[64 * 32] __attribute__((aligned(4)));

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
    const uint32_t u0 = hf ? u + 8 : u, u1 = hf ? u : u + 8;
    const uint32_t v0 = vf ? v + 8 : v, v1 = vf ? v : v + 8;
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

static void buildTintPalette(const StagePack &pack) {
    const StageSection *pl = stageSection(pack, "BGPL");
    if (!pl || pl->size < 512) return;
    uint16_t tint[256];
    for (unsigned i = 0; i < 256; i++) {
        const uint16_t c = le16(pl->data + i * 2);
        const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        tint[i] = (uint16_t)((c & 0x8000) | ((r * 3) / 5) | ((g ? g - 1 : 0) << 5) | (b << 10));
    }
    g_ps1GPU->uploadToVRAM(tint, {.pos = {{.x = 0, .y = 498}}, .size = {{.w = 256, .h = 1}}});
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
    }
    g_ps1GPU->uploadToVRAM(bank, {.pos = {{.x = 0, .y = 497}}, .size = {{.w = 16, .h = 1}}});
}

/* BG1: 8x8 4bpp tiles with exact 1-pixel smooth scroll and Dreamcast ZoneBg_* parallax ratios. */
void drawBg(const StagePack &pack, int camX, int camY, unsigned frame) {
    animateNeon(pack, frame);
    const StageSection *mp = stageSection(pack, "BGMP");
    const StageSection *ch = stageSection(pack, "BGCH");
    if (!mp || !ch || mp->size < 4) return;
    const unsigned bw = le16(mp->data), bh = le16(mp->data + 2);
    if (bw == 0 || bh == 0 || mp->size < 4 + bw * bh * 2) return;
    const uint8_t *entries = mp->data + 4;
    const unsigned bgW = bw * 8, bgH = bh * 8;
    if (uint32_t *tp = sr::chainPrim(1, 1021)) *tp = kBgTexpage;
    int bgX = 0, bgY = 0;
    const int mapH = (int)pack.heightPx > 256 ? (int)pack.heightPx : 256;
    if (pack.zone == 1) { /* Water Palace */
        bgX = (camX >> 4);
        bgY = (camY * 34) / (mapH - 192);
    } else if (pack.zone == 3) { /* Night Carnival */
        bgX = camX / 18;
        bgY = (camY * 48) / (mapH - 192);
    } else { /* Leaf Storm (ZoneBg_Zone1_Update): x = camX / 14, y = camY * 48 / (mapH - 192) */
        bgX = camX / 14;
        bgY = (camY * 48) / (mapH - 192);
    }
    if (bgX < 0) bgX = 0;
    if (bgY < 0) bgY = 0;
    uint32_t color = 0x808080;
    ChainSpan bg = sr::chainSpanBegin(240, kBgZ);
    if (!bg.frag) return;
    unsigned bgUsed = 0;
    const unsigned tiles = bw * bh;
    if (tiles <= kBgCacheMax && (s_bgRunMap != entries || s_bgRunTiles != tiles)) {
        for (unsigned ty = 0; ty < bh; ty++) {
            for (unsigned tx = 0; tx < bw; tx++) {
                const unsigned e = le16(entries + (ty * bw + tx) * 2);
                const unsigned c = e & 0x3FF;
                unsigned len = 1;
                if (c && !(e & 0xC00)) {
                    const unsigned pal = (e >> 12) & 0xF;
                    while (tx + len < bw && (c % 32) + len < 32) {
                        const unsigned e2 = le16(entries + (ty * bw + tx + len) * 2);
                        const unsigned c2 = e2 & 0x3FF;
                        if (c2 != ((c + len) & 0x3FF) || (e2 & 0xC00) || ((e2 >> 12) & 0xF) != pal) break;
                        len++;
                    }
                }
                s_bgRun[ty * bw + tx] = (uint8_t)len;
            }
        }
        s_bgRunMap = entries;
        s_bgRunTiles = tiles;
    }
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
        const int ty = (baseTy + row) & (int)(bh - 1);
        const int offX = rowX & 7;
        const int baseTx = (rowX >> 3);
        int col = 0;
        while (col * 8 - offX < kScreenW) {
            const int sx = col * 8 - offX;
            const int tx = (baseTx + col) & (int)(bw - 1);
            const unsigned e = le16(entries + (ty * bw + tx) * 2);
            const unsigned c = e & 0x3FF;
            if (c == 0) { col++; continue; }
            const unsigned pal = (e >> 12) & 0xF;
            unsigned run = 1;
            if (tiles <= kBgCacheMax && !(e & 0xC00)) {
                run = s_bgRun[ty * bw + tx];
                const unsigned maxCols = (unsigned)((kScreenW - sx + 7) >> 3);
                if (run > maxCols) run = maxCols;
                if (tx + (int)run > (int)bw) run = bw - (unsigned)tx;
            }
            const unsigned need = (e & 0xC00) ? 9 : (run > 1 ? 4 : 3);
            if (bgUsed + need > 240) {
                sr::chainSpanEnd(bg, bgUsed);
                bg = sr::chainSpanBegin(240, kBgZ);
                if (!bg.frag) return;
                bgUsed = 0;
            }
            uint32_t *p = bg.data + bgUsed;
            if (e & 0xC00) {
                p = quad8(p, color, sx, sy, (c & 31) << 3, (c >> 5) << 3, (e & 0x400) != 0, (e & 0x800) != 0,
                          clutBase + pal, kBgPageAttr);
            } else if (run > 1) {
                p[0] = 0x64808080u;
                p[1] = xy(sx, sy);
                p[2] = clutuv(clutBase + pal, (c & 31) << 3, (c >> 5) << 3);
                p[3] = (8u << 16) | (run << 3);
            } else {
                p = spr8(p, color, sx, sy, (c & 31) << 3, (c >> 5) << 3, clutBase + pal);
            }
            bgUsed += need;
            col += (int)run;
        }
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

bool stageParse(StagePack &out, const uint8_t *image, uint32_t size) {
    out = {};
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

bool stageUpload(StagePack &pack) {
    s_bgRunMap = nullptr; /* a reloaded pack may land at the same address */
    for (unsigned i = 0; i < kVramSlots; i++) s_texKey[i] = 0;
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
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src->data),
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
    if (bgpl && bgpl->size >= 512)
        for (unsigned i = 0; i < 256; i++) s_bgPal[i] = le16(bgpl->data + i * 2);
    if (pack.zone == 1) buildTintPalette(pack);
    if (o && o->size >= 128)
        for (unsigned i = 0; i < 128; i++) s_opaqueBits[i] = o->data[i];
    else
        for (unsigned i = 0; i < 128; i++) s_opaqueBits[i] = 0;
    return true;
}

unsigned stageBlockC(const StagePack &pack, unsigned blockId, int baseX, int baseY, uint32_t *out, unsigned maxWords) {
    return blockWalk(pack, blockId, baseX, baseY, out, maxWords, 0x808080);
}

extern "C" unsigned srStageBlockFallback(const StagePack *pack, unsigned blockId, int baseX, int baseY,
                                         uint32_t *out, unsigned maxWords) {
    return pack ? stageBlockC(*pack, blockId, baseX, baseY, out, maxWords) : 0;
}

static unsigned texFind(unsigned id) {
    for (unsigned i = 0; i < kVramSlots; i++)
        if (s_texKey[i] == (uint16_t)(id + 1)) return i;
    return kVramSlots;
}

static unsigned texAlloc(unsigned id, uint32_t pinMask) {
    for (unsigned i = 0; i < kVramSlots; i++)
        if (!s_texKey[i]) { s_texKey[i] = (uint16_t)(id + 1); return i; }
    for (unsigned tries = 0; tries < kVramSlots; tries++) {
        const unsigned i = s_texNext++ & (kVramSlots - 1);
        if ((pinMask & (1u << i)) == 0) {
            s_texKey[i] = (uint16_t)(id + 1);
            return i;
        }
    }
    const unsigned i = s_texNext++ & (kVramSlots - 1);
    s_texKey[i] = (uint16_t)(id + 1);
    return i;
}

/* Compose the block directly into s_texWords using 32-bit word ops (little-endian PS1: 4 pixels/word). */
static bool texUploadBlock(const StagePack &pack, unsigned id, unsigned slot) {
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
    g_ps1GPU->uploadToVRAM(s_texWords,
                           {.pos = {{.x = (int16_t)x, .y = (int16_t)y}},
                            .size = {{.w = 32, .h = 64}}});
    SR_DBG(sr_dbgVramMark(x, y, 32, 64));
    return true;
}

void stageDraw(const StagePack &pack, int camX, int camY, unsigned frame) {
    g_srBenchLayerBlocks = 0;
    g_srBenchLayerWords = 0;
    drawBg(pack, camX, camY, frame);
    const StageSection *la = stageSection(pack, "LAYA");
    const StageSection *lb = stageSection(pack, "LAYB");
    unsigned ids[64];
    unsigned nids = 0;
    for (int layer = 0; layer < 2; layer++) {
        const StageSection *map = layer ? la : lb;
        if (!map || map->size < 4) continue;
        const unsigned w = le16(map->data), h = le16(map->data + 2);
        if (!w || !h || map->size < 4 + w * h * 2) continue;
        const int bx0 = camX >> 6, bx1 = (camX + kScreenW - 1) >> 6;
        const int by0 = camY >> 6, by1 = (camY + kScreenH - 1) >> 6;
        for (int by = by0; by <= by1; by++) {
            for (int bx = bx0; bx <= bx1; bx++) {
                const unsigned id = layerId(*map, w, h, bx, by);
                if (!id) continue;
                const int baseX = bx * 64 - camX, baseY = by * 64 - camY;
                if (baseX >= kScreenW || baseY >= kScreenH || baseX + 64 <= 0 || baseY + 64 <= 0) continue;
                bool known = false;
                for (unsigned k = 0; k < nids; k++) if (ids[k] == id) { known = true; break; }
                if (!known && nids < 64) ids[nids++] = id;
            }
        }
    }
    /* Pin all already-cached visible blocks so we never evict a block needed on this frame! */
    uint32_t pinMask = 0;
    for (unsigned k = 0; k < nids; k++) {
        const unsigned sl = texFind(ids[k]);
        if (sl < kVramSlots) pinMask |= (1u << sl);
    }
    unsigned uploaded = 0;
    for (unsigned k = 0; k < nids; k++) {
        if (texFind(ids[k]) != kVramSlots) continue;
        const unsigned slot = texAlloc(ids[k], pinMask);
        pinMask |= (1u << slot);
        if (!texUploadBlock(pack, ids[k], slot)) s_texKey[slot] = 0;
        uploaded++;
    }
    /* Lookahead pre-warming: when no visible blocks missed cache, pre-warm 1 block in the
     * next column/row just outside the viewport so scrolling at boost speed avoids multi-block spikes! */
    if (uploaded == 0) {
        const int bx0 = camX >> 6, bx1 = (camX + kScreenW - 1) >> 6;
        const int by0 = camY >> 6, by1 = (camY + kScreenH - 1) >> 6;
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
                    pinMask |= (1u << slot);
                    if (!texUploadBlock(pack, id, slot)) s_texKey[slot] = 0;
                    uploaded++;
                }
            }
        }
    }
    for (int layer = 0; layer < 2; layer++) {
        const StageSection *map = layer ? la : lb;
        if (!map || map->size < 4) continue;
        const unsigned w = le16(map->data), h = le16(map->data + 2);
        if (!w || !h || map->size < 4 + w * h * 2) continue;
        const int bx0 = camX >> 6, bx1 = (camX + kScreenW - 1) >> 6;
        const int by0 = camY >> 6, by1 = (camY + kScreenH - 1) >> 6;
        for (int by = by0; by <= by1; by++) {
            for (int bx = bx0; bx <= bx1; bx++) {
                const unsigned id = layerId(*map, w, h, bx, by);
                if (!id) continue;
                const int baseX = bx * 64 - camX, baseY = by * 64 - camY;
                if (baseX >= kScreenW || baseY >= kScreenH || baseX + 64 <= 0 || baseY + 64 <= 0) continue;
                const unsigned slot = texFind(id);
                if (slot == kVramSlots) continue;
                const unsigned page = slot >> 4, cell = slot & 15;
                const unsigned sx = (cell & 3) * 64, sy = (cell >> 2) * 64;
                if (uint32_t *p = chainPrim(5, kLayerZ[layer])) {
                    p[0] = page ? kVramPage1 : kVramPage0;
                    p[1] = 0x64808080u;
                    p[2] = xy(baseX, baseY);
                    p[3] = clutuv(kStageClut, sx, sy);
                    p[4] = (64u << 16) | 64u;
                }
                g_srBenchLayerBlocks = g_srBenchLayerBlocks + 1;
                g_srBenchLayerWords = g_srBenchLayerWords + 5;
            }
        }
    }
    /* Water Palace: the DS CLUT_MAP_WATER split under row 140.  The PS1 layers share one CLUT per block, so the
     * under-water half gets a semi-transparent blue pass (the BG also uses its tinted palette), in front of the
     * layers and behind the sprites. */
    if (pack.zone == 1) {
        if (uint32_t *p = chainPrim(4, 62)) {
            p[0] = 0x2A600000u; /* semi-transparent blue (24-bit BGR, GP0 2Ah) */
            p[1] = xy(0, 140);
            p[2] = xy(kScreenW, 140);
            p[3] = xy(0, kScreenH);
        }
    }
    /* Night Carnival's BLDY: a full-screen semi-transparent black pass in front of both layers, behind sprites. */
    if (pack.zone == 3) {
        if (uint32_t *p = chainPrim(4, 60)) {
            p[0] = 0x2A000000u | 0x000000u;
            p[1] = xy(0, 0);
            p[2] = xy(kScreenW, 0);
            p[3] = xy(0, kScreenH);
        }
    }
}

}  // namespace sr

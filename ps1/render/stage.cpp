/* P05: stage pack parsing, VRAM uploads and the C reference layer/BG walk. */
#include "render/stage.hh"

#include <stddef.h>
#include <stdint.h>

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>

#include "gpu_chain.hh"

extern psyqo::GPU *g_ps1GPU;
volatile uint32_t g_srBenchBgWords, g_srBenchLayerBlocks, g_srBenchLayerWords;

namespace {

using namespace sr;

constexpr uint32_t kStageTexpage = 0xE1000000u | 8u | (1u << 7); /* x 512, 8bpp: even page base */
constexpr uint32_t kStageClut = (504u << 6) | (0u >> 4);
constexpr uint32_t kBgTexpage = 0xE1000000u | 7u; /* x 448, 4bpp */
constexpr uint32_t kStagePageAttr = kStageTexpage & 0xffffu;
constexpr uint32_t kBgPageAttr = kBgTexpage & 0xffffu;
constexpr uint32_t kBgClut = (480u << 6) | (576u >> 4);
constexpr uint32_t kBgTintClut = (496u << 6) | (512u >> 4);

constexpr uint32_t kEmptyScratch = 0x1F800100u;
constexpr uint32_t kOpaqueScratch = 0x1F800180u;

constexpr int kScreenW = 320, kScreenH = 240;
constexpr int kLayerZ[2] = {960, 64}; /* layer B behind, layer A in front */
constexpr int kBgZ = 990;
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
static uint8_t s_texPix[64 * 64] __attribute__((aligned(4)));
static uint16_t s_texWords[64 * 32] __attribute__((aligned(4)));

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline bool tagIs(const StageSection &s, const char *t) {
    return s.tag[0] == t[0] && s.tag[1] == t[1] && s.tag[2] == t[2] && s.tag[3] == t[3];
}
inline bool emptyChar(unsigned c) {
    const volatile uint8_t *m = reinterpret_cast<const volatile uint8_t *>(kEmptyScratch);
    return (m[c >> 3] >> (c & 7)) & 1;
}
inline bool opaqueChar(unsigned c) {
    const volatile uint8_t *m = reinterpret_cast<const volatile uint8_t *>(kOpaqueScratch);
    return (m[c >> 3] >> (c & 7)) & 1;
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
/* Two flat textured triangles: the quad's own page bits are ignored by the
 * second triangle on some GPUs, so each triangle carries CLUT (first UV) and
 * page (second UV) explicitly. */
uint32_t *tri8(uint32_t *p, uint32_t color, int x, int y, uint32_t u, uint32_t v, bool hf, bool vf,
               uint32_t clut, uint32_t page) {
    const uint32_t u0 = hf ? u + 8 : u, u1 = hf ? u : u + 8;
    const uint32_t v0 = vf ? v + 8 : v, v1 = vf ? v : v + 8;
    p[0] = 0x24808080u;
    p[1] = xy(x, y); p[2] = clutuv(clut, u0, v0);
    p[3] = xy(x + 8, y); p[4] = (page << 16) | uv(u1, v0);
    p[5] = xy(x, y + 8); p[6] = uv(u0, v1);
    p[7] = 0x24808080u;
    p[8] = xy(x + 8, y); p[9] = clutuv(clut, u1, v0);
    p[10] = xy(x, y + 8); p[11] = (page << 16) | uv(u0, v1);
    p[12] = xy(x + 8, y + 8); p[13] = uv(u1, v1);
    return p + 14;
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
                            if (p + 14 > end) return (unsigned)(p - out);
                            p = tri8(p, color, qx, qy, qu, qv, (qw[k] & 0x400) != 0, (qw[k] & 0x800) != 0,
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
                if (p + 14 > end) return (unsigned)(p - out);
                p = tri8(p, color, baseX + tx * 8, baseY + ty * 8, (ch % 32) * 8, (ch / 32) * 8, hf, vf,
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
    g_ps1GPU->uploadToVRAM(tint, {.pos = {{.x = 512, .y = 496}}, .size = {{.w = 256, .h = 1}}});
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
    g_ps1GPU->uploadToVRAM(bank, {.pos = {{.x = 576, .y = 480}}, .size = {{.w = 16, .h = 1}}});
}

/* BG1: 8x8 4bpp tiles. z11/z41 sample the scroll once per 8-row band; z21 uses the per-line table below. */
void drawBg(const StagePack &pack, int camX, int camY, unsigned frame) {
    animateNeon(pack, frame);
    const StageSection *mp = stageSection(pack, "BGMP");
    const StageSection *ch = stageSection(pack, "BGCH");
    if (!mp || !ch || mp->size < 4) return;
    const unsigned bw = le16(mp->data), bh = le16(mp->data + 2);
    if (bw == 0 || bh == 0 || mp->size < 4 + bw * bh * 2) return;
    const uint8_t *entries = mp->data + 4;
    const unsigned bgW = bw * 8, bgH = bh * 8;
    if (uint32_t *tp = sr::chainPrim(1, 1000)) *tp = kBgTexpage;
    int bgX = 0, bgY = 0;
    if (pack.zone == 1) { /* Water Palace: still above the water, x/4, y ratio like the DS */
        bgX = (camX * 256 / 4) & 0xffff;
        bgY = (camY * 256 / 8) & 0xffff;
    } else {
        bgX = (camX * 256 / 14) & 0xffff;
        bgY = (camY * 256 / 8) & 0xffff;
    }
    uint32_t color = 0x808080;
    ChainSpan bg = sr::chainSpanBegin(240, kBgZ);
    if (!bg.frag) return;
    unsigned bgUsed = 0;
    const int rowStart = 0;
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
    for (int sy = 0; sy < kScreenH; sy += 8) {
        const bool water = pack.zone == 1 && sy >= 140;
        int rowX = bgX;
        uint32_t clutBase = kBgClut;
        if (water) {
            clutBase = kBgTintClut;
            rowX += (int)s_sin[((sy * 3 + (int)frame * 5) >> 3) & 63] * 256 / 8;
        }
        const int wy = (sy + (bgY >> 8)) & (bgH - 1);
        const int ty = wy >> 3;
        int sx = 0;
        while (sx < kScreenW) {
            const int wx = (sx + (rowX >> 8)) & (bgW - 1);
            const int tx = wx >> 3;
            const unsigned e = le16(entries + (ty * bw + tx) * 2);
            const unsigned c = e & 0x3FF;
            if (c == 0) { sx += 8; continue; }
            const unsigned pal = (e >> 12) & 0xF;
            unsigned run = 1;
            if (tiles <= kBgCacheMax && !(e & 0xC00)) {
                run = s_bgRun[ty * bw + tx];
                if (run > (unsigned)((kScreenW - sx) / 8)) run = (unsigned)((kScreenW - sx) / 8);
                if (tx + run > bw) run = bw - tx;
            }
            const unsigned need = (e & 0xC00) ? 14 : (run > 1 ? 4 : 3);
            if (bgUsed + need > 240) {
                sr::chainSpanEnd(bg, bgUsed);
                bg = sr::chainSpanBegin(240, kBgZ);
                if (!bg.frag) return;
                bgUsed = 0;
            }
            uint32_t *p = bg.data + bgUsed;
            if (e & 0xC00) {
                p = tri8(p, color, sx, sy, (c % 32) * 8, (c / 32) * 8, (e & 0x400) != 0, (e & 0x800) != 0,
                         kBgClut + pal, kBgPageAttr);
            } else if (run > 1) {
                p[0] = 0x64808080u;
                p[1] = xy(sx, sy);
                p[2] = clutuv(clutBase + pal, (c % 32) * 8, (c / 32) * 8);
                p[3] = (8u << 16) | (run * 8u);
            } else {
                p = spr8(p, color, sx, sy, (c % 32) * 8, (c / 32) * 8, clutBase + pal);
            }
            bgUsed += need;
            sx += run * 8;
        }
    }
    sr::chainSpanEnd(bg, bgUsed);
    g_srBenchBgWords = bgUsed;
    (void)rowStart;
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
        if (tag[0] == 'C' && tag[1] == 'H' && tag[2] == 'R') x = 512; /* P05: 8bpp page at an even page base */
        if (tag[0] == 'C' && tag[1] == 'L' && tag[2] == 'U') { x = 0; y = 504; } /* row 504, clear of the layer cache at x=768 and the BAC pages */
        const StageSection *src = stageSection(pack, tag);
        if (!src || w == 0 || h == 0 || x + w > 1024 || y + h > 512) continue;
        if (w * h * 2 > src->size) continue;
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src->data),
                               {.pos = {{.x = (int16_t)x, .y = (int16_t)y}},
                                .size = {{.w = (int16_t)w, .h = (int16_t)h}}});
    }
    const StageSection *e = stageSection(pack, "CHRE"), *o = stageSection(pack, "CHRO");
    volatile uint8_t *sp = reinterpret_cast<volatile uint8_t *>(kEmptyScratch);
    if (e && e->size >= 128)
        for (unsigned i = 0; i < 128; i++) sp[i] = e->data[i];
    else
        for (unsigned i = 0; i < 128; i++) sp[i] = 0;
    const StageSection *bgpl = stageSection(pack, "BGPL");
    if (bgpl && bgpl->size >= 512)
        for (unsigned i = 0; i < 256; i++) s_bgPal[i] = le16(bgpl->data + i * 2);
    if (pack.zone == 1) buildTintPalette(pack);
    sp = reinterpret_cast<volatile uint8_t *>(kOpaqueScratch);
    if (o && o->size >= 128)
        for (unsigned i = 0; i < 128; i++) sp[i] = o->data[i];
    else
        for (unsigned i = 0; i < 128; i++) sp[i] = 0;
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

static unsigned texAlloc(unsigned id) {
    for (unsigned i = 0; i < kVramSlots; i++)
        if (!s_texKey[i]) { s_texKey[i] = (uint16_t)(id + 1); return i; }
    const unsigned i = s_texNext++ & (kVramSlots - 1);
    s_texKey[i] = (uint16_t)(id + 1);
    return i;
}

/* Compose the block from the pack's CHR0 page (PS1 256-byte rows) and upload it as a 64x64 8bpp
 * texture.  Two pixels share one VRAM word, matching the page format CHR0 already uses. */
static bool texUploadBlock(const StagePack &pack, unsigned id, unsigned slot) {
    const StageSection *blk = stageSection(pack, "BLKS");
    const StageSection *chr = stageSection(pack, "CHR0");
    if (!blk || !chr || chr->size < 65536 || id * 128u + 128u > blk->size) return false;
    const uint8_t *tiles = blk->data + id * 128;
    const uint8_t *chrPage = chr->data;
    for (unsigned i = 0; i < 64 * 64; i++) s_texPix[i] = 0;
    for (unsigned ty = 0; ty < 8; ty++) {
        for (unsigned tx = 0; tx < 8; tx++) {
            const uint16_t w = le16(tiles + (ty * 8 + tx) * 2);
            const unsigned ch = w & 0x3FF;
            if (emptyChar(ch)) continue;
            const bool hf = (w & 0x400) != 0, vf = (w & 0x800) != 0;
            const uint8_t *src = chrPage + (ch / 32) * 8 * 256 + (ch % 32) * 8;
            for (unsigned py = 0; py < 8; py++) {
                const unsigned sy = vf ? 7 - py : py;
                for (unsigned px = 0; px < 8; px++) {
                    const unsigned sx = hf ? 7 - px : px;
                    s_texPix[(ty * 8 + py) * 64 + tx * 8 + px] = src[sy * 256 + sx];
                }
            }
        }
    }
    for (unsigned i = 0; i < 2048; i++)
        s_texWords[i] = (uint16_t)(s_texPix[i * 2] | (s_texPix[i * 2 + 1] << 8));
    const unsigned page = slot >> 4, cell = slot & 15;
    const int x = (int)kVramPageX + (int)(cell & 3) * 32;
    const int y = (int)page * 256 + (int)(cell >> 2) * 64;
    g_ps1GPU->uploadToVRAM(s_texWords,
                           {.pos = {{.x = (int16_t)x, .y = (int16_t)y}},
                            .size = {{.w = 32, .h = 64}}});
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
    /* Warm every visible block before the layer list; the upload is blocking and happens only on a
     * stage change or when scrolling reveals a block. */
    for (unsigned k = 0; k < nids; k++) {
        if (texFind(ids[k]) != kVramSlots) continue;
        const unsigned slot = texAlloc(ids[k]);
        if (!texUploadBlock(pack, ids[k], slot)) s_texKey[slot] = 0;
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

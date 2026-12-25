/*
 * P15: CUTSCENE.OVL's PS1 backend for the Dreamcast port's cutscene modules (dreamcast/game/cutscene).
 *
 *  - heap: a coalescing heap over the bytes the core hands over (the merged Pack + Pool arena); every malloc / free of
 *    the cutscene modules lands here (cs_internal.h redirects them).
 *  - files: CS.PAK through the read-only stdio of ps1/platform/vfs.cpp ("/cd/cutscene/...", "/cd/cssp/<id>/...").
 *  - textures (CsTex): 8 bpp VRAM rectangles in x 320..831 with one 256-entry CLUT each; cs_tex_put uploads the
 *    DS index rows as they are (no runtime decode: the indices are the texels) and the palette as the CLUT.
 *  - sprites (CsRes): the BAC pages as PS1 4 bpp (or 8 bpp) pages converted by tools/ps1/pack_vfs.py, one 16-entry
 *    CLUT per palette.
 *  - drawing: the frame's CsQuad list (640 x 480 Q4) becomes OT primitives on the 320 x 240 screen, back to front,
 *    then the DS master brightness; the 3D instances of cs_3d (step 4 of the brief) go behind the 2D.
 * docs/ports/sonic-rush/execution/p15-cutscenes.md D15-1..D15-8.
 */
#include "render/cs_ps1.hh"

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/xprintf.h>
#include <stdint.h>
#include <string.h>

#include "gpu_chain.hh"
#include "platform/vfs.h"
#define OVL2D_FAST
#define OVL2D_KEPT 2u
#include "render/ovl2d.hh"
#include "srbuild.h"

extern "C" {
void cs3d_shutdown(void);
#include "cutscene/cs_internal.h"
}
#undef malloc
#undef calloc
#undef free

/* resident (ps1/game/core.cpp, ps1/demo.cpp): a zone map frame held at (448,256) for a CS_TALK_MAP; this frame's
 * draw buffer y */
extern "C" void ps1_audio_set_temp_heap(void *(*alloc)(uint32_t), void (*release)(void *));
extern "C" int g_srCsHeldFrame;   /* its x in VRAM (y 256), 0 = none */
extern "C" int g_srFbY;

namespace {

/* ============================================================================ heap */
struct HeapBlk {
    uint32_t size; /* payload bytes (8-byte aligned), bit 0 = used */
    HeapBlk *next;
    HeapBlk *prev;
};
constexpr uint32_t kHdrSz = (sizeof(HeapBlk) + 7u) & ~7u;
HeapBlk *s_heapHead;
uint8_t *s_heapBase, *s_heapEnd;
uint32_t s_heapUsed, s_heapPeak, s_heapFails;

void heapInit(uint8_t *base, uint32_t bytes) {
    const uintptr_t a0 = ((uintptr_t)base + 7u) & ~7u;
    const uintptr_t a1 = ((uintptr_t)(base + bytes)) & ~7u;
    s_heapBase = (uint8_t *)a0;
    s_heapEnd = (uint8_t *)a1;
    s_heapUsed = s_heapPeak = s_heapFails = 0;
    s_heapHead = nullptr;
    if (a1 <= a0 + kHdrSz + 16u) return;
    s_heapHead = reinterpret_cast<HeapBlk *>(s_heapBase);
    s_heapHead->size = (uint32_t)(a1 - a0 - kHdrSz) & ~7u;
    s_heapHead->next = s_heapHead->prev = nullptr;
}

void *heapAlloc(size_t req) {
    if (req == 0) req = 8;
    const uint32_t need = (uint32_t)((req + 7u) & ~7u);
    for (HeapBlk *b = s_heapHead; b; b = b->next) {
        if ((b->size & 1u) || b->size < need) continue;
        if (b->size >= need + kHdrSz + 16u) {
            HeapBlk *nb = reinterpret_cast<HeapBlk *>(reinterpret_cast<uint8_t *>(b) + kHdrSz + need);
            nb->size = (b->size - need - kHdrSz) & ~7u;
            nb->prev = b;
            nb->next = b->next;
            if (nb->next) nb->next->prev = nb;
            b->next = nb;
            b->size = need;
        }
        b->size |= 1u;
        s_heapUsed += b->size & ~1u;
        if (s_heapUsed > s_heapPeak) s_heapPeak = s_heapUsed;
        return reinterpret_cast<uint8_t *>(b) + kHdrSz;
    }
    s_heapFails++;
    printf("cutscene: heap full (%u B asked, %u used)\n", (unsigned)req, (unsigned)s_heapUsed);
#if SR_DEBUG_OVERLAY || SR_TEST
    /* debug and test builds: the blocks once, the first time it is short */
    static bool s_dumped = false;
    if (!s_dumped) {
        s_dumped = true;
        for (HeapBlk *b = s_heapHead; b; b = b->next)
            if ((b->size & ~1u) >= 4096u)
                printf("cutscene: heap %s %u at +%u\n", (b->size & 1u) ? "used" : "free", (unsigned)(b->size & ~1u),
                       (unsigned)(reinterpret_cast<uint8_t *>(b) - s_heapBase));
    }
#endif
    return nullptr;
}

/* from the high end: the 3D scenes' packs and chain arena (cs3d_ps1.cpp) stay out of the way of the talks' and the
 * scripts' small blocks, so the next scene's pack finds one hole again */
void *heapAllocHigh(size_t req) {
    if (req == 0) req = 8;
    const uint32_t need = (uint32_t)((req + 7u) & ~7u);
    HeapBlk *last = s_heapHead;
    while (last && last->next) last = last->next;
    for (HeapBlk *b = last; b; b = b->prev) {
        if ((b->size & 1u) || b->size < need) continue;
        if (b->size >= need + kHdrSz + 16u) {
            const uint32_t keep = (b->size - need - kHdrSz) & ~7u;
            HeapBlk *nb = reinterpret_cast<HeapBlk *>(reinterpret_cast<uint8_t *>(b) + kHdrSz + keep);
            nb->size = b->size - keep - kHdrSz;
            nb->prev = b;
            nb->next = b->next;
            if (nb->next) nb->next->prev = nb;
            b->next = nb;
            b->size = keep;
            b = nb;
        }
        b->size |= 1u;
        s_heapUsed += b->size & ~1u;
        if (s_heapUsed > s_heapPeak) s_heapPeak = s_heapUsed;
        return reinterpret_cast<uint8_t *>(b) + kHdrSz;
    }
    s_heapFails++;
    printf("cutscene: heap full (%u B asked high, %u used)\n", (unsigned)req, (unsigned)s_heapUsed);
    return nullptr;
}

uint32_t heapSize(void *p) { return (reinterpret_cast<HeapBlk *>(static_cast<uint8_t *>(p) - kHdrSz)->size) & ~1u; }

void heapFree(void *p) {
    if (!p) return;
    uint8_t *up = static_cast<uint8_t *>(p);
    if (up < s_heapBase + kHdrSz || up >= s_heapEnd) return;
    HeapBlk *b = reinterpret_cast<HeapBlk *>(up - kHdrSz);
    if (!(b->size & 1u)) return;
    b->size &= ~1u;
    s_heapUsed = s_heapUsed >= b->size ? s_heapUsed - b->size : 0;
    if (b->next && !(b->next->size & 1u)) {
        HeapBlk *nx = b->next;
        b->size += kHdrSz + nx->size;
        b->next = nx->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && !(b->prev->size & 1u)) {
        HeapBlk *pr = b->prev;
        pr->size += kHdrSz + b->size;
        pr->next = b->next;
        if (pr->next) pr->next->prev = pr;
    }
}

/* ============================================================================ VRAM */
/* Texture rectangles (halfword units) in x 320..831 (the stage's sprite pages and block cache, free while a
 * full-screen cutscene runs), never across y = 256 (a texture page is 256 rows); CLUTs in the rows the frame buffers
 * leave: y 240..255 and 496..511 of x 0..319 (256-entry CLUTs at x 0, 16-entry ones at x 256..319). */
constexpr int kVramX0 = 320, kVramX1 = 832;
/* The 3D scenes (PlayerDemo / TransformDemo) draw through the boss runtime (boss_ps1.cpp), whose MTPG pages are fixed
 * at (448,0), (768,0), (832,0) and x 448..1023 of y 256, its MTPL CLUTs at rows 498 and 506..511 of x 0..319: the 2D
 * allocator keeps out of them always (they are reserved at start), leaving x 320..447 of both bands and x 512..767 of
 * the top one, and CLUT rows 240..255, 496, 497, 499..505 (only in the kinds that can play one: opsStart). */
bool s_res3d;   /* this cutscene can play a 3D scene: the boss runtime's VRAM stays reserved */
bool s_held;    /* CS_TALK_MAP over the zone map's held frame (D15-2) */
inline bool clutRowBoss(int y) { return s_res3d && (y == 498 || y >= 506); }
constexpr int kMaxRects = 48;
struct VRect {
    int16_t x, y, w, h;
    bool used;
};
VRect s_rects[kMaxRects];
uint32_t s_clut256Mask; /* 32 slots: rows 240..255, 496..511 */
uint32_t s_clut16Mask[4]; /* 128 slots: 4 per row */
uint32_t s_vramFails, s_clutFails;

bool rectFree(int x, int y, int w, int h) {
    for (const VRect &r : s_rects)
        if (r.used && x < r.x + r.w && x + w > r.x && y < r.y + r.h && y + h > r.y) return false;
    return true;
}

int vramAlloc(int hw, int h, uint16_t *ox, uint16_t *oy) {
    if (hw <= 0 || h <= 0 || h > 256) return -1;
    int slot = -1;
    for (int i = 0; i < kMaxRects; i++)
        if (!s_rects[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) return -1;
    /* a rectangle of up to 64 halfwords stays inside one 64-halfword page column; wider ones start on one */
    const int xstep = hw <= 64 ? 4 : 64;
    const int h8 = (h + 7) & ~7;
    /* a 2D-only cutscene (no 3D scene reserved, or its pack released) also has x 832..1023: the boss runtime's
     * pages are the only thing there (the extra staff roll shows three 256x192 pictures with the credit maps) */
    const int x1 = s_res3d ? kVramX1 : 1024;
    for (int band = 0; band < 2; band++) {
        const int yb = band * 256;
        for (int y = yb; y + h8 <= yb + 256; y += 8)
            for (int x = kVramX0; x + hw <= x1; x += xstep) {
                if (hw <= 64 && (x >> 6) != ((x + hw - 1) >> 6)) continue;
                if (!rectFree(x, y, hw, h8)) continue;
                s_rects[slot] = {(int16_t)x, (int16_t)y, (int16_t)hw, (int16_t)h8, true};
                *ox = (uint16_t)x;
                *oy = (uint16_t)y;
                return slot;
            }
    }
    s_vramFails++;
    printf("cutscene: VRAM full (%dx%d)\n", hw, h);
#if SR_DEBUG_OVERLAY || SR_TEST
    /* debug and test builds: the rectangles once, the first time it is short */
    static bool s_dumped = false;
    if (!s_dumped) {
        s_dumped = true;
        for (int i = 0; i < kMaxRects; i++)
            if (s_rects[i].used)
                printf("cutscene: vram %d (%d,%d) %dx%d\n", i, s_rects[i].x, s_rects[i].y, s_rects[i].w, s_rects[i].h);
    }
#endif
    return -1;
}
void vramFree(int slot) {
    if (slot >= 0 && slot < kMaxRects) s_rects[slot].used = false;
}

int clut256Alloc(uint16_t *cx, uint16_t *cy) {
    for (int i = 0; i < 32; i++)
        if (!(s_clut256Mask & (1u << i)) && !clutRowBoss(i < 16 ? 240 + i : 496 + (i - 16))) {
            s_clut256Mask |= 1u << i;
            *cx = 0;
            *cy = (uint16_t)(i < 16 ? 240 + i : 496 + (i - 16));
            return i;
        }
    s_clutFails++;
    return -1;
}
void clut256Free(int s) {
    if (s >= 0) s_clut256Mask &= ~(1u << s);
}
int clut16Alloc(uint16_t *cx, uint16_t *cy) {
    for (int i = 0; i < 128; i++)
        if (!(s_clut16Mask[i >> 5] & (1u << (i & 31))) && !clutRowBoss((i >> 2) < 16 ? 240 + (i >> 2) : 496 + ((i >> 2) - 16))) {
            s_clut16Mask[i >> 5] |= 1u << (i & 31);
            const int row = i >> 2;
            *cx = (uint16_t)(256 + (i & 3) * 16);
            *cy = (uint16_t)(row < 16 ? 240 + row : 496 + (row - 16));
            return i;
        }
    s_clutFails++;
    return -1;
}
void clut16Free(int s) {
    if (s >= 0) s_clut16Mask[s >> 5] &= ~(1u << (s & 31));
}

/* a CsTex's VRAM (CsTex.pvr); CsTex.argb points at the CsTex itself: "has a texture" for the modules' tests */
struct TexVram {
    int slot, clut;
    uint16_t vx, vy, cx, cy;
    const u16 *pal;   /* the palette last uploaded as the CLUT ... */
    uint32_t palSum;  /* ... and its checksum (the modules rewrite palettes in place for fades) */
    u16 fill;
    uint8_t bpp4;     /* cs_tex_init4: a 4-bit texture with a 16-entry CLUT */
};

uint32_t palSum(const u16 *pal) {
    uint32_t s = 0;
    for (int i = 0; i < 256; i++) s = (s << 1 | s >> 31) ^ pal[i];
    return s;
}

uint32_t palSum16(const u16 *pal) {
    uint32_t s = 0;
    for (int i = 0; i < 16; i++) s = (s << 1 | s >> 31) ^ pal[i];
    return s;
}

void uploadClut(TexVram *v, const u16 *pal, u16 fill) {
    const uint32_t sum = palSum(pal) ^ fill;
    if (v->pal == pal && v->palSum == sum) return;
    alignas(4) uint16_t clut[256];
    /* index 0: transparent (0x0000), or the opaque backdrop colour (CsTex.fill, ARGB1555) */
    clut[0] = fill ? (uint16_t)(0x8000u | ((fill >> 10) & 31) | (fill & 0x3E0) | ((fill & 31) << 10)) : 0;
    for (int i = 1; i < 256; i++) clut[i] = (uint16_t)(0x8000u | (pal[i] & 0x7FFFu)); /* DS BGR555 = PS1 BGR555 */
    vramUploadSync(clut, v->cx, v->cy, 256, 1);
    v->pal = pal;
    v->palSum = sum;
}

/* ============================================================================ sprites */
struct ResVram {
    int slot[4], clut8[4];
    uint16_t vx[4], vy[4], c8x[4], c8y[4];
    uint8_t is8[4];
    int nPal;
    int16_t *palSlot;
    uint16_t *palAttr;
    uint16_t *imagePal; /* image -> palette (copy of palettes.bin's image_pal) */
    int nImages;
};

/* ============================================================================ frame */
uint32_t s_frames, s_quadsMax, s_quadsLast;
uint8_t *s_toc;

inline uint32_t texColour(uint32_t argb) {
    /* DC vertex colour 255 = 1.0, the PS1's texture colour 0x80 = 1.0 */
    const uint32_t r = ((argb >> 16) & 0xFF) * 128 / 255, g = ((argb >> 8) & 0xFF) * 128 / 255,
                   b = (argb & 0xFF) * 128 / 255;
    return r | g << 8 | b << 16;
}

/* a convex polygon {x, y, u, v} (PS1 Q8 screen, Q8 texels) cut to u in [uMin, uMax) and drawn as POLY_FT3 on the
 * texture page `col` of the texture at (vx, vy) */
void emitPolySlice(int ot, const int32_t poly[4][4], int32_t uMinQ, int32_t uMaxQ, uint16_t vx, uint16_t vy, int col,
                   bool is8, uint32_t clutAttr, uint32_t argb) {
    int32_t a[10][4], b[10][4];
    int n = 4;
    memcpy(a, poly, sizeof(a[0]) * 4);
    for (int side = 0; side < 2 && n > 0; side++) {
        int m = 0;
        const int32_t lim = side == 0 ? uMinQ : uMaxQ;
        for (int i = 0; i < n; i++) {
            const int32_t *p = a[i], *q = a[(i + 1) % n];
            const int32_t dp = side == 0 ? (p[2] - lim) : (lim - p[2]);
            const int32_t dq = side == 0 ? (q[2] - lim) : (lim - q[2]);
            if (dp >= 0 && m < 10) memcpy(b[m++], p, sizeof(b[0]));
            if ((dp >= 0) != (dq >= 0) && m < 10) {
                const int32_t den = dp - dq;
                for (int k = 0; k < 4; k++) b[m][k] = p[k] + (den ? (int32_t)(((int64_t)(q[k] - p[k]) * dp) / den) : 0);
                m++;
            }
        }
        n = m;
        memcpy(a, b, sizeof(a[0]) * (size_t)n);
    }
    if (n < 3) return;
    const int pagePx = is8 ? 128 : 256;
    const int uBasePx = (vx & 63) * (is8 ? 2 : 4);
    const int vBasePx = vy & 255;
    const uint32_t alpha = argb >> 24;
    const bool semi = alpha < 248u;
    const uint32_t tpage = makeTPage((vx & ~63) + col * 64, vy, is8 ? 1 : 0, 0);
    uint32_t sxy[10];
    uint16_t uv[10];
    for (int i = 0; i < n; i++) {
        int lu = uBasePx + ((a[i][2] + 128) >> 8) - col * pagePx;
        int lv = vBasePx + ((a[i][3] + 128) >> 8);
        if (lu < 0) lu = 0; else if (lu > 255) lu = 255;
        if (lv < 0) lv = 0; else if (lv > 255) lv = 255;
        sxy[i] = packXY((a[i][0] + 128) >> 8, (a[i][1] + 128) >> 8);
        uv[i] = (uint16_t)((lv << 8) | lu);
    }
    const uint32_t cmd = (semi ? 0x26000000u : 0x24000000u) | texColour(argb);
    for (int i = 1; i + 1 < n; i++) {
        uint32_t *p = sr::chainPrim(7, ot);
        if (!p) return;
        p[0] = cmd;
        p[1] = sxy[0];     p[2] = (clutAttr << 16) | uv[0];
        p[3] = sxy[i];     p[4] = (tpage << 16) | uv[i];
        p[5] = sxy[i + 1]; p[6] = uv[i + 1];
    }
}

/* one textured CsQuad on a VRAM texture (Q4 640x480 in, PS1 320x240 out) */
void drawTexQuad(int ot, const CsQuad *q, uint16_t vx, uint16_t vy, bool is8, uint32_t clut, int texW,
                 bool once = false) {
    const bool axis = q->x[0] == q->x[2] && q->x[1] == q->x[3] && q->y[0] == q->y[1] && q->y[2] == q->y[3] &&
                      q->u[0] == q->u[2] && q->u[1] == q->u[3] && q->v[0] == q->v[1] && q->v[2] == q->v[3];
    if (axis) {
        /* Q4 640x480 -> Q8 320x240: x * 16 / 2; texels Q4 -> Q8: * 16 */
        emitTexturedQuad(ot, q->x[0] << 3, q->y[0] << 3, (q->x[1] - q->x[0]) << 3, (q->y[2] - q->y[0]) << 3,
                         q->u[0] << 4, q->v[0] << 4, q->u[1] << 4, q->v[2] << 4, vx, vy, is8, clut, q->argb,
                         texColour(q->argb), SoftArea{0, 0, (int16_t)(once ? 0 : 32767), 32767});
        return;
    }
    static const int order[4] = {0, 1, 3, 2}; /* TL TR BR BL */
    int32_t poly[4][4];
    for (int k = 0; k < 4; k++) {
        const int i = order[k];
        poly[k][0] = q->x[i] << 3;
        poly[k][1] = q->y[i] << 3;
        poly[k][2] = q->u[i] << 4;
        poly[k][3] = q->v[i] << 4;
    }
    const int pagePx = is8 ? 128 : 256;
    const int uBasePx = (vx & 63) * (is8 ? 2 : 4);
    const int cols = (uBasePx + texW + pagePx - 1) / pagePx;
    for (int col = 0; col < cols; col++) {
        int32_t uMinQ = (col * pagePx - uBasePx) << 8, uMaxQ = ((col + 1) * pagePx - uBasePx) << 8;
        if (uMinQ < 0) uMinQ = 0;
        if (uMaxQ > (texW << 8)) uMaxQ = texW << 8;
        if (uMaxQ > uMinQ) emitPolySlice(ot, poly, uMinQ, uMaxQ, vx, vy, col, is8, clut, q->argb);
    }
}

void drawFlat(int ot, const CsQuad *q) {
    const int x0 = (q->x[0] + 8) >> 4 >> 1, y0 = (q->y[0] + 8) >> 4 >> 1;
    const int x1 = (q->x[3] + 8) >> 4 >> 1, y1 = (q->y[3] + 8) >> 4 >> 1;
    const uint32_t a = q->argb >> 24;
    if ((q->argb & 0xFFFFFFu) == 0 && a > 0 && a < 248) {
        /* black at alpha a over the scene (TalkDemoDim, the fades' boxes): B - a, as the DS master brightness is
         * drawn everywhere on this port (ps1SprMasterBright, emitBrightnessOverlay) */
        emitBrightnessOverlay(ot, x0, y0, x1, y1, -(int)((a * 16 + 127) / 255));
        return;
    }
    emitFlatRect(ot, x0, y0, x1, y1, q->argb);
}

}  // namespace

/* ============================================================================ the modules' C services */
extern "C" {

void *ps1_cs_malloc(size_t n) { return heapAlloc(n); }
void *ps1_cs_malloc_high(size_t n) { return heapAllocHigh(n); }
uint32_t ps1_cs_heap_free(void) {
    const uint32_t all = (uint32_t)(s_heapEnd - s_heapBase);
    return all > s_heapUsed ? all - s_heapUsed : 0;
}
void *ps1_cs_calloc(size_t n, size_t sz) {
    if (sz && n > 0xFFFFFFFFu / sz) return nullptr;
    void *p = heapAlloc(n * sz);
    if (p) memset(p, 0, n * sz);
    return p;
}
void ps1_cs_free(void *p) { heapFree(p); }
void *ps1_cs_realloc(void *p, size_t n) {
    if (!p) return heapAlloc(n);
    const uint32_t old = heapSize(p);
    if (n <= old) return p;
    void *q = heapAlloc(n);
    if (q) {
        memcpy(q, p, old);
        heapFree(p);
    }
    return q;
}

u16 cs_bgr_to_argb(u16 c) { return (u16)(0x8000 | (c & 0x1F) << 10 | (c & 0x3E0) | (c >> 10 & 0x1F)); }

int cs_tex_init(CsTex *t, int w, int h) {
    memset(t, 0, sizeof(*t));
    t->w = w;
    t->h = h;
    t->tw = w;
    t->th = h;
    TexVram *v = static_cast<TexVram *>(heapAlloc(sizeof(TexVram)));
    if (!v) return -1;
    memset(v, 0, sizeof(*v));
    v->slot = vramAlloc((w + 1) >> 1, h, &v->vx, &v->vy);
    v->clut = clut256Alloc(&v->cx, &v->cy);
    if (v->slot < 0 || v->clut < 0) {
        vramFree(v->slot);
        clut256Free(v->clut);
        heapFree(v);
        return -1;
    }
    t->pvr = v;
    t->argb = reinterpret_cast<u16 *>(t);
    cs_tex_clear(t);
    return 0;
}

void cs_tex_put(CsTex *t, int x, int y, int w, int h, const u8 *idx, int stride, const u16 *pal) {
    TexVram *v = static_cast<TexVram *>(t->pvr);
    if (!v) return;
    if (!idx) {
        /* a streamed picture (cs_pic_stream_px): its pixels are in VRAM already, a fade changes the CLUT only */
        uploadClut(v, pal, t->fill);
        t->dirty = 0;
        return;
    }
    /* clip to the texture; 8 bpp texels go two to a halfword: an odd start / width takes one more texel of the
     * source row (index 0 = transparent: the rows the modules compose are padded) */
    if (x < 0) { idx -= x; w += x; x = 0; }
    if (y < 0) { idx -= (size_t)y * stride; h += y; y = 0; }
    if (x + w > t->w) w = t->w - x;
    if (y + h > t->h) h = t->h - y;
    if (w <= 0 || h <= 0) return;
    uploadClut(v, pal, t->fill);
    if ((x & 1) == 0 && (w & 1) == 0 && stride == w && (((uintptr_t)idx) & 1) == 0) {
        vramUploadSync(reinterpret_cast<const uint16_t *>(idx), v->vx + (x >> 1), v->vy + y, w >> 1, h);
    } else {
        alignas(4) uint8_t row[264];
        const int x0 = x & ~1, w2 = ((x + w + 1) & ~1) - x0;
        for (int j = 0; j < h; j++) {
            memset(row, 0, (size_t)w2);
            memcpy(row + (x - x0), idx + (size_t)j * stride, (size_t)w);
            vramUploadSync(reinterpret_cast<const uint16_t *>(row), v->vx + (x0 >> 1), v->vy + y + j, w2 >> 1, 1);
        }
    }
    t->dirty = 0;
}

/* PS1 only: 4-bit textures (the staff roll's CSR4 credit maps): rows of w / 2 bytes upload as they are */
int cs_tex_init4(CsTex *t, int w, int h) {
    memset(t, 0, sizeof(*t));
    t->w = t->tw = w;
    t->h = t->th = h;
    TexVram *v = static_cast<TexVram *>(heapAlloc(sizeof(TexVram)));
    if (!v) return -1;
    memset(v, 0, sizeof(*v));
    v->bpp4 = 1;
    v->slot = vramAlloc((w + 3) >> 2, h, &v->vx, &v->vy);
    v->clut = clut16Alloc(&v->cx, &v->cy);
    if (v->slot < 0 || v->clut < 0) {
        vramFree(v->slot);
        clut16Free(v->clut);
        heapFree(v);
        return -1;
    }
    t->pvr = v;
    t->argb = reinterpret_cast<u16 *>(t);
    return 0;
}
void cs_tex_put4_row(CsTex *t, int y, const u8 *row4, const u16 *pal) {
    TexVram *v = static_cast<TexVram *>(t->pvr);
    if (!v || !v->bpp4 || y < 0 || y >= t->h) return;
    const uint32_t sum = palSum16(pal);
    if (v->pal != pal || v->palSum != sum) {
        alignas(4) uint16_t clut[16];
        clut[0] = 0;
        for (int i = 1; i < 16; i++) clut[i] = (uint16_t)(0x8000u | (pal[i] & 0x7FFFu));
        vramUploadSync(clut, v->cx, v->cy, 16, 1);
        v->pal = pal;
        v->palSum = sum;
    }
    alignas(4) static const uint16_t zero[128] = {};
    alignas(4) uint16_t row[128];
    const int hw = (t->w + 3) >> 2;
    if (row4) memcpy(row, row4, (size_t)hw * 2);
    vramUploadSync(row4 ? row : zero, v->vx, v->vy + y, hw, 1);
}

void cs_tex_clear(CsTex *t) {
    TexVram *v = static_cast<TexVram *>(t->pvr);
    if (!v) return;
    alignas(4) static const uint16_t zero[128] = {};
    const int hw = (t->w + 1) >> 1;
    for (int j = 0; j < t->h; j++) vramUploadSync(zero, v->vx, v->vy + j, hw, 1);
}

void cs_tex_release_pvr(CsTex *t) { (void)t; }

void cs_tex_free(CsTex *t) {
    TexVram *v = static_cast<TexVram *>(t->pvr);
    if (v) {
        vramFree(v->slot);
        if (v->bpp4) clut16Free(v->clut);
        else clut256Free(v->clut);
        heapFree(v);
    }
    memset(t, 0, sizeof(*t));
}

static u16 rd16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }

/* frames.bin ("DSPR" v1) + the pages pack_vfs.py converted: atlas<N>.pt4 (PS1 4 bpp, palettes.bin's palettes) or
 * atlas<N>.pt8 (a 256-entry PS1 CLUT then 8 bpp texels) */
CsRes *cs_res_load(const char *id) {
    char path[220];
    u32 size;
    snprintf(path, sizeof(path), "%s/%s/frames.bin", g_cs_sprite_dir, id);
    u8 *b = static_cast<u8 *>(cs_load_file(path, &size));
    if (!b) {
        printf("cutscene: missing %s\n", path);
        return nullptr;
    }
    if (size < 16 || memcmp(b, "DSPR", 4) != 0 || rd16(b + 4) != 1) {
        heapFree(b);
        return nullptr;
    }
    CsRes *r = static_cast<CsRes *>(ps1_cs_calloc(1, sizeof(CsRes)));
    ResVram *rv = static_cast<ResVram *>(ps1_cs_calloc(1, sizeof(ResVram)));
    if (!r || !rv) {
        heapFree(b);
        heapFree(r);
        heapFree(rv);
        return nullptr;
    }
    r->n_pages = rd16(b + 6);
    r->n_images = rd16(b + 8);
    r->n_anims = rd16(b + 10);
    r->n_frames = rd16(b + 12);
    const u32 need = 16 + 4u * r->n_pages + 16u * r->n_images + 12u * r->n_anims + 4u * r->n_frames;
    if (need > size || r->n_pages > 4) {
        heapFree(b);
        heapFree(r);
        heapFree(rv);
        return nullptr;
    }
    r->blob = b;
    r->pages = (const CsPage *)(b + 16);
    r->images = (const CsImage *)(b + 16 + 4 * r->n_pages);
    r->anims = (const CsAnimDef *)((const u8 *)r->images + 16 * r->n_images);
    r->frames = (const CsFrame *)((const u8 *)r->anims + 12 * r->n_anims);
    r->atlas = rv;
    for (int i = 0; i < 4; i++) rv->slot[i] = rv->clut8[i] = -1;
    /* palettes.bin ("DCPL" v1): the 16-colour palettes and each image's palette */
    snprintf(path, sizeof(path), "%s/%s/palettes.bin", g_cs_sprite_dir, id);
    u8 *pb = static_cast<u8 *>(cs_load_file(path, &size));
    if (pb && size >= 16 && memcmp(pb, "DCPL", 4) == 0) {
        const int nPages = rd16(pb + 6), nImages = rd16(pb + 8), nAnims = rd16(pb + 10), nPal = rd16(pb + 12);
        const u32 o = 16 + ((nPages + 3u) & ~3u);
        if (nImages == r->n_images && o + 34u * nPal + 2u * nImages <= size) {
            const u16 *pal = reinterpret_cast<const u16 *>(pb + o);
            const u16 *imagePal = pal + 16 * nPal + nPal;
            rv->nPal = nPal;
            rv->palSlot = static_cast<int16_t *>(heapAlloc(sizeof(int16_t) * (nPal ? nPal : 1)));
            rv->palAttr = static_cast<uint16_t *>(heapAlloc(sizeof(uint16_t) * (nPal ? nPal : 1)));
            rv->imagePal = static_cast<uint16_t *>(heapAlloc(sizeof(uint16_t) * (nImages ? nImages : 1)));
            rv->nImages = nImages;
            if (rv->palSlot && rv->palAttr && rv->imagePal) {
                memcpy(rv->imagePal, imagePal, sizeof(uint16_t) * nImages);
                for (int pi = 0; pi < nPal; pi++) {
                    uint16_t cx, cy;
                    const int sl = clut16Alloc(&cx, &cy);
                    rv->palSlot[pi] = (int16_t)sl;
                    rv->palAttr[pi] = sl >= 0 ? (uint16_t)makeClut(cx, cy) : 0;
                    if (sl >= 0) {
                        alignas(4) uint16_t clut[16];
                        for (int k = 0; k < 16; k++) clut[k] = dcArgb1555ToPs1(pal[pi * 16 + k], k);
                        vramUploadSync(clut, cx, cy, 16, 1);
                    }
                }
            } else {
                rv->nPal = 0;
            }
        }
        (void)nAnims;
    }
    heapFree(pb);
    for (int i = 0; i < r->n_pages; i++) {
        const int w = r->pages[i].w, h = r->pages[i].h;
        u32 psz;
        snprintf(path, sizeof(path), "%s/%s/atlas%d.pt4", g_cs_sprite_dir, id, i);
        u8 *px = static_cast<u8 *>(cs_load_file(path, &psz));
        if (px && psz == (u32)w * h / 2) {
            rv->is8[i] = 0;
            rv->slot[i] = vramAlloc(w >> 2, h, &rv->vx[i], &rv->vy[i]);
            if (rv->slot[i] >= 0) vramUploadSync(reinterpret_cast<const uint16_t *>(px), rv->vx[i], rv->vy[i], w >> 2, h);
        } else {
            heapFree(px);
            snprintf(path, sizeof(path), "%s/%s/atlas%d.pt8", g_cs_sprite_dir, id, i);
            px = static_cast<u8 *>(cs_load_file(path, &psz));
            if (px && psz == 512u + (u32)w * h) {
                rv->is8[i] = 1;
                rv->slot[i] = vramAlloc(w >> 1, h, &rv->vx[i], &rv->vy[i]);
                rv->clut8[i] = clut256Alloc(&rv->c8x[i], &rv->c8y[i]);
                if (rv->slot[i] >= 0 && rv->clut8[i] >= 0) {
                    vramUploadSync(reinterpret_cast<const uint16_t *>(px), rv->c8x[i], rv->c8y[i], 256, 1);
                    vramUploadSync(reinterpret_cast<const uint16_t *>(px + 512), rv->vx[i], rv->vy[i], w >> 1, h);
                }
            } else {
                printf("cutscene: sprite %s page %d missing\n", id, i);
            }
        }
        heapFree(px);
        /* "has the page" for the modules' tests (CsRes.tex[i].argb) */
        r->tex[i].w = w;
        r->tex[i].h = h;
        if (rv->slot[i] >= 0) r->tex[i].argb = reinterpret_cast<u16 *>(&r->tex[i]);
    }
    return r;
}

void cs_res_free(CsRes *r) {
    if (!r) return;
    ResVram *rv = static_cast<ResVram *>(r->atlas);
    if (rv) {
        for (int i = 0; i < 4; i++) {
            vramFree(rv->slot[i]);
            clut256Free(rv->clut8[i]);
        }
        for (int i = 0; i < rv->nPal && rv->palSlot; i++) clut16Free(rv->palSlot[i]);
        heapFree(rv->palSlot);
        heapFree(rv->palAttr);
        heapFree(rv->imagePal);
        heapFree(rv);
    }
    heapFree(r->blob);
    heapFree(r);
}

void cutscene_draw_list(int list) { (void)list; }

/* cs3d_release (cs3d_ps1.cpp): no 3D scene follows (the extra ending's staff roll), so the boss runtime's pages
 * and CLUT rows reserved by opsStart go back to the 2D allocator */
void ps1_cs_release_3d_vram(void) {
    if (!s_res3d) return;
    for (int i = 0; i < 3; i++) s_rects[i].used = false;
    s_res3d = false;
}

}  // extern "C"

/* ============================================================================ draw + ops */
namespace {

void csDraw() {
    const CsQuad *q = cs_quads();
    const int n = cs_quad_count();
    s_quadsLast = (uint32_t)n;
    if ((uint32_t)n > s_quadsMax) s_quadsMax = (uint32_t)n;
    /* full-screen: the backdrop (black when the module sets none: the DC clears to black) */
    if (s_held) {
        /* GP0 80h: the held map frame into this frame's draw buffer, behind everything (no drawing offset) */
        if (uint32_t *w = sr::chainPrim(4, 1021)) {
            w[0] = 0x80000000u;
            w[1] = (256u << 16) | (uint32_t)g_srCsHeldFrame;
            w[2] = ((uint32_t)g_srFbY << 16) | 0u;
            w[3] = (240u << 16) | 320u;
        }
    } else if (cutscene_is_fullscreen() || !g_cs_backdrop) {
        emitFlatRect(1020, 0, 0, 320, 240, g_cs_backdrop | 0xFF000000u);
    }
    /* back to front: the first quad is the farthest. chainPrim links at the head of a bucket and the GPU draws the
     * higher buckets first, so the walk goes front (last) to back with increasing buckets */
    int ot = 16;
    const int step = n > 1 && 980 / n > 0 ? (980 / n > 4 ? 4 : 980 / n) : 1;
    for (int i = n - 1; i >= 0; i--, ot += step) {
        if (ot > 1000) ot = 1000;
        const CsQuad *c = &q[i];
        if (c->kind == CSQ_FLAT) {
            drawFlat(ot, c);
        } else if (c->kind == CSQ_SPR && c->res) {
            const ResVram *rv = static_cast<const ResVram *>(c->res->atlas);
            if (!rv || c->page >= 4 || rv->slot[c->page] < 0) continue;
            uint32_t clut = 0;
            if (rv->is8[c->page]) {
                clut = makeClut(rv->c8x[c->page], rv->c8y[c->page]);
            } else if (rv->imagePal && c->image < rv->nImages) {
                const uint16_t pi = rv->imagePal[c->image];
                if (pi >= rv->nPal) continue;
                clut = rv->palAttr[pi];
            }
            drawTexQuad(ot, c, rv->vx[c->page], rv->vy[c->page], rv->is8[c->page] != 0, clut,
                        c->res->pages[c->page].w);
        } else if (c->tex && c->tex->pvr) {
            const TexVram *v = static_cast<const TexVram *>(c->tex->pvr);
            drawTexQuad(ot, c, v->vx, v->vy, !v->bpp4, makeClut(v->cx, v->cy), c->tex->w,
                        v->bpp4); /* the staff roll's three screens of moving text: twice is 36 pictures a second, not 60 */
        }
    }
    /* the 3D scene (cs3d_ps1.cpp, boss runtime: OT 120..990), between the backdrop and the 2D in the OT; emitted after
     * the 2D so that a scene that fills the chain arena loses its own last faces, never a caption or a talk */
    if (!g_srCsTalkOnly) cs3d_draw_list(0);
    if (g_cs_bright != 0) emitBrightnessOverlay(4, 0, 0, 320, 240, g_cs_bright);
    s_frames++;
}

void *audioTempAlloc(uint32_t n) { return heapAlloc(n); }
void audioTempFree(void *p) { heapFree(p); }

bool opsStart(uint8_t *heapBase, uint32_t heapBytes, const CsStory *story, int kind, int id, int character,
              const char *returnBank) {
    heapInit(heapBase, heapBytes);
    memset(s_rects, 0, sizeof(s_rects));
    /* the kinds that can run a PlayerDemo / TransformDemo (a script, the extra ending's PlayerDemo 0x2a) keep the
     * boss runtime's pages (see kVramX0); talks, the endings and the staff rolls have the whole 2D area */
    s_res3d = kind == CS_PLAYER || kind == CS_TRANSFORM || kind == CS_SCRIPT || kind == CS_EXTRA_ENDING;
    if (s_res3d) {
        s_rects[0] = {448, 0, 64, 256, true};
        s_rects[1] = {768, 0, 64, 256, true};
        s_rects[2] = {448, 256, 384, 256, true};
    }
    /* a zone-map talk (D15-2): the map's last frame, held at (448,256) by the core, is the talk's background */
    s_held = (kind == CS_TALK_MAP || g_srCsTalkOnly) && g_srCsHeldFrame;
    if (s_held) s_rects[2] = {(int16_t)g_srCsHeldFrame, 256, 320, 240, true};
    /* the map step of a zone-map talk (the core passes -1 - step): ZoneMap_SelectTalkDemo's talk id */
    if (kind == CS_TALK_MAP && id < 0) id = cutscene_zonemap_talk_id(character, -1 - id);
    s_clut256Mask = 0;
    memset(s_clut16Mask, 0, sizeof(s_clut16Mask));
    if (g_srCsTalkOnly) {
        /* a talk in a boss fight: only what the core freed for it, the two pages right of the held frame and the
         * CLUT rows 240..255 (core.cpp, bossTalk) */
        const int16_t x1 = (int16_t)(g_srCsHeldFrame + 320);
        s_rects[0] = {kVramX0, 0, 1024 - kVramX0, 256, true};
        s_rects[1] = {kVramX0, 256, (int16_t)(x1 - kVramX0), 256, true};
        s_rects[2] = {(int16_t)(x1 + 128), 256, (int16_t)(1024 - x1 - 128), 256, true};
        s_clut256Mask = 0xFFFF0000u;
        s_clut16Mask[2] = s_clut16Mask[3] = 0xFFFFFFFFu;
    }
    s_vramFails = s_clutFails = s_frames = s_quadsMax = s_quadsLast = 0;
    constexpr uint32_t kTocBytes = 16 * 2048;
    s_toc = static_cast<uint8_t *>(heapAlloc(kTocBytes));
    if (!s_toc || sr_vfs_mount("CS.PAK", s_toc, kTocBytes) != 0) {
        printf("cutscene: CS.PAK missing\n");
        return false;
    }
    ps1_audio_set_temp_heap(audioTempAlloc, audioTempFree);
    cutscene_set_paths("/cd/cutscene", "/cd/cssp", "/cd/models", "/cd/music");
    cutscene_set_story(story);
    cutscene_set_return_bank(returnBank);
    if (cutscene_start(static_cast<CsKind>(kind), id, character) != 0) {
        printf("cutscene: %d/%d missing data\n", kind, id);
        return false;
    }
    printf("cutscene %d/%d start (heap %u KiB)\n", kind, id, (unsigned)(heapBytes >> 10));
    return true;
}

int opsRunFrame(const InputState *in) { return cutscene_run_frame(in); }

void opsShutdown() {
    cutscene_shutdown();
    ps1_audio_set_temp_heap(nullptr, nullptr);
    if (!g_srCsTalkOnly) cs3d_shutdown();
    sr_vfs_unmount();
    printf("cutscene: end after %u frames, heap peak %u KiB fails %u, VRAM fails %u CLUT fails %u, quads max %u\n",
           (unsigned)s_frames, (unsigned)(s_heapPeak >> 10), (unsigned)s_heapFails, (unsigned)s_vramFails,
           (unsigned)s_clutFails, (unsigned)s_quadsMax);
}

const CsResult *opsResult() { return cutscene_result(); }

void opsGetStats(sr::CutsceneStats *o) {
    o->heapUsed = s_heapUsed;
    o->heapPeak = s_heapPeak;
    o->heapFails = s_heapFails;
    int nr = 0;
    for (const VRect &r : s_rects) nr += r.used;
    o->vramRects = (uint32_t)nr;
    o->vramFails = s_vramFails;
    o->clutFails = s_clutFails;
    o->quads = s_quadsLast;
    o->quadsMax = s_quadsMax;
    o->frames = s_frames;
}

const sr::CutscenePs1Ops s_ops = {opsStart, opsRunFrame, csDraw, opsShutdown, opsResult, opsGetStats};

}  // namespace

extern "C" void cutscene_ovl_register(void) { sr::ps1CutsceneRegister(&s_ops); }

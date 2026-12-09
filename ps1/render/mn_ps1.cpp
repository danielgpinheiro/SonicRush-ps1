/*
 * P14: Direct PS1 OT + GTE Front-End Renderer, MNDATA.PAK VFS, Dynamic VRAM Allocator,
 * Menu Pool Heap, and Audio/Sound-Test Bridge (compiled into MENUS.OVL).
 */
#include "render/mn_ps1.hh"
#include "debug_overlay.h"
#include "gpu_chain.hh"
#include "platform/cdread.hh"
#include "render/pm1.hh"
#include "srbuild.h"

#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/xprintf.h>
#include <stdint.h>
#include <string.h>

#if SR_AUDIO
#include "audio/xa_music.hh"
#endif

extern psyqo::GPU *g_ps1GPU;

extern "C" {
#include "menus/mn_internal.h"
#include "save/save.h"
#undef Sound_PlaySeqArc
#undef Sound_PlayVoice
#undef Sound_PlayVoiceAlt
#undef Sound_PlayVoiceArc
#if SR_AUDIO
#include "engine/audio.h"
#include "sound/bgm.h"
#include "sound/snd_nns.h"
#include "sound/sound.h"
#endif
}

/* Note: mn_internal.h redirects malloc/calloc/free to ps1_mn_* on PS1 MIPS.
 * Undefine here so this file defines ps1_mn_* cleanly without self-recursion. */
#undef malloc
#undef calloc
#undef free

namespace {

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ============================================================================
 * 1. Dedicated Coalescing Menu Heap (lives in Pack+Pool Arena, 0 bytes drift)
 * ============================================================================ */
struct HeapBlk {
    uint32_t size; /* payload bytes (8-byte aligned), bit 0 = used */
    HeapBlk *next;
    HeapBlk *prev;
};
constexpr uint32_t kHdrSz = (sizeof(HeapBlk) + 7u) & ~7u;

HeapBlk *s_heapHead = nullptr;
uint8_t *s_heapBase = nullptr;
uint8_t *s_heapEnd = nullptr;
uint32_t s_heapUsed = 0;
uint32_t s_heapPeak = 0;
uint32_t s_heapAllocs = 0;
uint32_t s_heapFails = 0;

void mnHeapInit(uint8_t *base, uint32_t bytes) {
    const uintptr_t a0 = ((uintptr_t)base + 7u) & ~7u;
    const uintptr_t a1 = ((uintptr_t)(base + bytes)) & ~7u;
    s_heapBase = (uint8_t *)a0;
    s_heapEnd = (uint8_t *)a1;
    s_heapUsed = s_heapPeak = s_heapAllocs = s_heapFails = 0;
    if (a1 <= a0 + kHdrSz + 16u) {
        s_heapHead = nullptr;
        return;
    }
    s_heapHead = reinterpret_cast<HeapBlk *>(s_heapBase);
    s_heapHead->size = (uint32_t)(a1 - a0 - kHdrSz) & ~7u;
    s_heapHead->next = nullptr;
    s_heapHead->prev = nullptr;
}

void *mnHeapAlloc(size_t req) {
    if (req == 0) req = 8;
    const uint32_t need = (uint32_t)((req + 7u) & ~7u);
    for (HeapBlk *b = s_heapHead; b; b = b->next) {
        if (b->size & 1u) continue;
        if (b->size < need) continue;
        if (b->size >= need + kHdrSz + 16u) {
            uint8_t *splitAddr = reinterpret_cast<uint8_t *>(b) + kHdrSz + need;
            HeapBlk *nb = reinterpret_cast<HeapBlk *>(splitAddr);
            nb->size = (b->size - need - kHdrSz) & ~7u;
            nb->prev = b;
            nb->next = b->next;
            if (nb->next) nb->next->prev = nb;
            b->next = nb;
            b->size = need;
        }
        b->size |= 1u;
        s_heapUsed += (b->size & ~1u);
        if (s_heapUsed > s_heapPeak) s_heapPeak = s_heapUsed;
        s_heapAllocs++;
        return reinterpret_cast<uint8_t *>(b) + kHdrSz;
    }
    s_heapFails++;
    return nullptr;
}

void mnHeapFree(void *p) {
    if (!p) return;
    uint8_t *up = static_cast<uint8_t *>(p);
    if (up < s_heapBase + kHdrSz || up >= s_heapEnd) return;
    HeapBlk *b = reinterpret_cast<HeapBlk *>(up - kHdrSz);
    if (!(b->size & 1u)) return;
    b->size &= ~1u;
    if (s_heapUsed >= b->size) s_heapUsed -= b->size;
    else s_heapUsed = 0;
    if (s_heapAllocs > 0) s_heapAllocs--;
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

/* ============================================================================
 * 2. MNDATA.PAK Indexed CD VFS (0 ISO seeks + batched XA pause/resume)
 * ============================================================================ */
uint32_t s_mndataLba = 0;
const uint8_t *s_toc = nullptr;
uint32_t s_tocCount = 0;
bool s_needXaResume = false;
MenuRequest s_exitReq; /* menus_stage_exit's request, served by the first opsRunFrame */

uint32_t fnv1aLower(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        h = (h ^ (uint8_t)c) * 16777619u;
    }
    return h;
}

bool tocFind(uint32_t hash, uint32_t *secOff, uint32_t *byteSize) {
    if (!s_toc || s_tocCount == 0) return false;
    uint32_t lo = 0, hi = s_tocCount;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        const uint8_t *e = s_toc + 16u + mid * 12u;
        const uint32_t h = le32(e);
        if (h == hash) {
            *secOff = le32(e + 4);
            *byteSize = le32(e + 8);
            return true;
        }
        if (h < hash) lo = mid + 1u;
        else hi = mid;
    }
    return false;
}

bool normalizeMenuPath(const char *path, char out[160]) {
    if (!path || !path[0]) return false;
    const size_t mnLen = strlen(g_mn_dir);
    const size_t spLen = strlen(g_mn_sprite_dir);
    if (spLen > 0 && strncmp(path, g_mn_sprite_dir, spLen) == 0 && path[spLen] == '/') {
        snprintf(out, 160, "spr/%s", path + spLen + 1);
        return true;
    }
    if (mnLen > 0 && strncmp(path, g_mn_dir, mnLen) == 0 && path[mnLen] == '/') {
        snprintf(out, 160, "%s", path + mnLen + 1);
        return true;
    }
    while (*path == '/') path++;
    snprintf(out, 160, "%s", path);
    return true;
}

/* ============================================================================
 * 3. Dynamic 2D PS1 VRAM Allocator (19 TPages + 14 CLUT256 + 320 CLUT16)
 * ============================================================================ */
struct VramRect {
    uint16_t x, y, w, h;
    uint8_t used;
};
constexpr int kMaxVramRects = 96;
VramRect s_vrects[kMaxVramRects];
uint32_t s_vramTexUsed = 0;

/* CLUT256: Y=241..255 (15 rows at X=0, W=256, right under FB0 y=0..239; Y=240 is MN3D.PAK 3D CLUTs).
 * CLUT16:  Y=496..511 (16 rows x 20 cols = 320 slots, right under FB1 y=256..495). Zero FB overlap! */
uint16_t s_clut256Mask = 0;
uint32_t s_clut16Mask[10];
uint32_t s_clut256Used = 0;
uint32_t s_clut16Used = 0;

/* Track VRAM-resident BGs so scenes that preload many BGs (e.g. PlayerSelect's 10 BGs)
 * can evict off-screen BGs cleanly and reload them on-demand from MNDATA.PAK with 0 heap bloat! */
constexpr int kMaxVramBgs = 32;
MnBgImg *s_vramBgs[kMaxVramBgs];
int s_vramBgCount = 0;

void vramBgTrackAdd(MnBgImg *b) {
    for (int i = 0; i < s_vramBgCount; i++) {
        if (s_vramBgs[i] == b) return;
    }
    if (s_vramBgCount < kMaxVramBgs) s_vramBgs[s_vramBgCount++] = b;
}
void vramBgTrackRemove(MnBgImg *b) {
    for (int i = 0; i < s_vramBgCount; i++) {
        if (s_vramBgs[i] == b) {
            for (int j = i; j + 1 < s_vramBgCount; j++) s_vramBgs[j] = s_vramBgs[j + 1];
            s_vramBgCount--;
            return;
        }
    }
}
bool isBgCurrentlyVisible(const MnBgImg *b) {
    for (int e = 0; e < MN_ENGINES; e++)
        for (int l = 0; l < 4; l++)
            if (g_mn_layer[e][l].visible && g_mn_layer[e][l].img == b) return true;
    return false;
}
bool evictOneInactiveBg(const MnBgImg *keep) {
    for (int i = 0; i < s_vramBgCount; i++) {
        MnBgImg *cand = s_vramBgs[i];
        if (!cand || cand == keep || isBgCurrentlyVisible(cand)) continue;
        mn_bg_release_tex(cand);
        return true;
    }
    return false;
}

void vramReset() {
    memset(s_vrects, 0, sizeof(s_vrects));
    s_vramTexUsed = 0;
    s_clut256Mask = 0;
    memset(s_clut16Mask, 0, sizeof(s_clut16Mask));
    s_clut256Used = s_clut16Used = 0;
    s_vramBgCount = 0;
}

bool rectOverlapsAny(int x, int y, int w, int h) {
    for (int i = 0; i < kMaxVramRects; i++) {
        if (!s_vrects[i].used) continue;
        if (x < s_vrects[i].x + s_vrects[i].w && x + w > s_vrects[i].x &&
            y < s_vrects[i].y + s_vrects[i].h && y + h > s_vrects[i].y)
            return true;
    }
    return false;
}

/* Allocate a w x h halfword texture rect inside Band 0 (320..832, 0..256) or Band 1 (320..1024, 256..512).
 * If w > 64 or align64: align x to 64 halfwords (TPage boundary).
 * If w <= 64 and !align64: align x to 4 halfwords and never straddle a 64-halfword TPage boundary! */
int vramAllocRect(int w, int h, bool align64, uint16_t *outX, uint16_t *outY) {
    if (w <= 0 || h <= 0 || h > 256) return -1;
    int slot = -1;
    for (int i = 0; i < kMaxVramRects; i++) {
        if (!s_vrects[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;
    if (w > 64) align64 = true;

    struct Band { int x0, x1, y0, y1; };
    static const Band kBands[2] = {
        {320, 832, 0, 256},    /* 8 TPages (leaves 832..1024 for MN3D.PAK 3D models) */
        {320, 1024, 256, 512}, /* 11 TPages */
    };

    int bestX = -1, bestY = -1, bestScore = 0x7fffffff;
    for (int bi = 0; bi < 2; bi++) {
        const Band &B = kBands[bi];
        if (w > B.x1 - B.x0 || h > B.y1 - B.y0) continue;

        /* Candidate Ys: band top + bottom of every existing rect in this band. */
        int ys[kMaxVramRects + 1];
        int ny = 0;
        ys[ny++] = B.y0;
        for (int i = 0; i < kMaxVramRects; i++) {
            if (!s_vrects[i].used) continue;
            int ry = s_vrects[i].y + s_vrects[i].h;
            if (ry >= B.y0 && ry + h <= B.y1) ys[ny++] = ry;
        }
        /* Candidate Xs: band left + right of every existing rect in this band + 64-aligned columns. */
        int xs[kMaxVramRects + 12];
        int nx = 0;
        for (int cx = B.x0; cx + w <= B.x1; cx += 64) xs[nx++] = cx;
        if (!align64) {
            for (int i = 0; i < kMaxVramRects; i++) {
                if (!s_vrects[i].used) continue;
                int rx = (s_vrects[i].x + s_vrects[i].w + 3) & ~3;
                if (rx >= B.x0 && rx + w <= B.x1) {
                    /* Avoid straddling a 64-halfword TPage boundary for single-TPage textures. */
                    if ((rx >> 6) != ((rx + w - 1) >> 6)) rx = (rx + 63) & ~63;
                    if (rx + w <= B.x1) xs[nx++] = rx;
                }
            }
        }
        for (int yi = 0; yi < ny; yi++) {
            const int cy = ys[yi];
            if (cy + h > B.y1) continue;
            for (int xi = 0; xi < nx; xi++) {
                const int cx = xs[xi];
                if (cx + w > B.x1) continue;
                if (!align64 && ((cx >> 6) != ((cx + w - 1) >> 6))) continue;
                const int score = bi * 200000 + (cy - B.y0) * 1024 + (cx - B.x0);
                if (score >= bestScore) continue;
                if (!rectOverlapsAny(cx, cy, w, h)) {
                    bestScore = score;
                    bestX = cx;
                    bestY = cy;
                }
            }
        }
    }
    if (bestX < 0) return -1;
    s_vrects[slot].x = (uint16_t)bestX;
    s_vrects[slot].y = (uint16_t)bestY;
    s_vrects[slot].w = (uint16_t)w;
    s_vrects[slot].h = (uint16_t)h;
    s_vrects[slot].used = 1;
    s_vramTexUsed += (uint32_t)w * (uint32_t)h * 2u;
    SR_DBG(sr_dbgVramMark(bestX, bestY, w, h));
    *outX = (uint16_t)bestX;
    *outY = (uint16_t)bestY;
    return slot;
}

void vramFreeRect(int slot) {
    if (slot < 0 || slot >= kMaxVramRects || !s_vrects[slot].used) return;
    uint32_t bytes = (uint32_t)s_vrects[slot].w * (uint32_t)s_vrects[slot].h * 2u;
    if (s_vramTexUsed >= bytes) s_vramTexUsed -= bytes;
    else s_vramTexUsed = 0;
    s_vrects[slot].used = 0;
}

int allocClut256(uint16_t *cx, uint16_t *cy) {
    for (int i = 0; i < 15; i++) {
        if (!(s_clut256Mask & (1u << i))) {
            s_clut256Mask |= (uint16_t)(1u << i);
            s_clut256Used++;
            *cx = 0;
            *cy = (uint16_t)(241 + i);
            SR_DBG(sr_dbgVramMark(0, 241 + i, 256, 1));
            return i;
        }
    }
    return -1;
}
void freeClut256(int slot) {
    if (slot < 0 || slot >= 15) return;
    if (s_clut256Mask & (1u << slot)) {
        s_clut256Mask &= (uint16_t)~(1u << slot);
        if (s_clut256Used > 0) s_clut256Used--;
    }
}

int allocClut16(uint16_t *cx, uint16_t *cy) {
    for (int i = 0; i < 320; i++) {
        uint32_t &w = s_clut16Mask[i >> 5];
        const uint32_t bit = 1u << (i & 31);
        if (!(w & bit)) {
            w |= bit;
            s_clut16Used++;
            const int row = i / 20;
            const int col = i % 20;
            *cx = (uint16_t)(col * 16);
            *cy = (uint16_t)(496 + row);
            SR_DBG(sr_dbgVramMark(*cx, *cy, 16, 1));
            return i;
        }
    }
    return -1;
}
void freeClut16(int slot) {
    if (slot < 0 || slot >= 320) return;
    uint32_t &w = s_clut16Mask[slot >> 5];
    const uint32_t bit = 1u << (slot & 31);
    if (w & bit) {
        w &= ~bit;
        if (s_clut16Used > 0) s_clut16Used--;
    }
}

/* ============================================================================
 * 4. PS1 Texture Handles for MnBgImg and MnRes
 * ============================================================================ */
struct Ps1BgTex {
    int rectSlot;
    int clutSlot;
    uint16_t vx, vy, w, h; /* vx, vy in VRAM halfwords; w, h in pixels */
    uint16_t cx, cy;       /* 256-color CLUT position */
};

struct Ps1ResTex {
    int rectSlot[4];
    uint16_t vx[4], vy[4], pw[4], ph[4];
    uint8_t is8bpp[4];
    int pt8ClutSlot[4];
    uint16_t pt8Cx[4], pt8Cy[4];
    uint16_t nPal;
    int16_t *palSlots; /* [nPal] CLUT16 slot indices */
    uint16_t *palAttr; /* [nPal] precomputed PS1 CLUT attribute word */
};

inline uint16_t dsBgr555ToPs1(uint16_t c, int idx) {
    if (idx == 0) return 0x0000;
    /* DS BGR555 == PS1 BGR555! Set STP (0x8000) so black (0,0,0) stays opaque AND semi-trans blends! */
    return (uint16_t)(0x8000u | (c & 0x7FFFu));
}

inline uint16_t dcArgb1555ToPs1(uint16_t c, int idx) {
    if (idx == 0 || (c & 0x8000u) == 0) return 0x0000;
    const uint16_t r = (c >> 10) & 31u;
    const uint16_t g = (c >> 5) & 31u;
    const uint16_t b = c & 31u;
    return (uint16_t)(0x8000u | r | (g << 5) | (b << 10));
}

void vramUploadSync(const uint16_t *src, int x, int y, int w, int h) {
    if (!src || w <= 0 || h <= 0) return;
    /* Wait for any in-flight deferred DMA2 OT chain, then stream directly via GP0(A0h) CPU->VRAM.
     * Avoids psyqo DMA2 ISR + pumpCallbacks() stalls so per-frame palette updates run in < 0.03 ms (60 fps)! */
    sr::chainWait();
    psyqo::Hardware::GPU::Ctrl = 0x04000000u; /* DMA off */
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0xA0000000u;
    psyqo::Hardware::GPU::Data = (uint32_t)(x & 0x3FF) | ((uint32_t)(y & 0x1FF) << 16);
    psyqo::Hardware::GPU::Data = (uint32_t)(w & 0xFFFF) | ((uint32_t)(h & 0xFFFF) << 16);
    const uint32_t totalHalfwords = (uint32_t)w * (uint32_t)h;
    const uint32_t words = totalHalfwords >> 1;
    if ((((uintptr_t)src) & 3u) == 0) {
        const uint32_t *p32 = reinterpret_cast<const uint32_t *>(src);
        for (uint32_t i = 0; i < words; i++) {
            while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
            psyqo::Hardware::GPU::Data = p32[i];
        }
    } else {
        for (uint32_t i = 0; i < words; i++) {
            const uint32_t v = (uint32_t)src[i * 2] | ((uint32_t)src[i * 2 + 1] << 16);
            while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
            psyqo::Hardware::GPU::Data = v;
        }
    }
    if (totalHalfwords & 1u) {
        while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
        psyqo::Hardware::GPU::Data = (uint32_t)src[totalHalfwords - 1u];
    }
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0x01000000u; /* GP0(01h): flush texture cache */
    psyqo::Hardware::GPU::Ctrl = 0x04000001u; /* Restore FIFO polling mode */
}

void uploadBgClut(const MnBgImg *b, const Ps1BgTex *t) {
    alignas(4) uint16_t clut[256];
    for (int i = 0; i < 256; i++) clut[i] = dsBgr555ToPs1(b->pal[i], i);
    vramUploadSync(clut, t->cx, t->cy, 256, 1);
}

void uploadBgPixelsFrom(const uint8_t *px, int w, int h, const Ps1BgTex *t) {
    if (!px || !g_ps1GPU) return;
    /* 8bpp pixels: w bytes/row = w/2 halfwords/row (if w is odd, pad to even row-by-row). */
    const int hw = (w + 1) >> 1;
    if ((w & 1) == 0 && (((uint32_t)hw * h) & 1u) == 0) {
        vramUploadSync(reinterpret_cast<const uint16_t *>(px), t->vx, t->vy, hw, h);
    } else {
        alignas(4) uint16_t rowBuf[384];
        const int hwEven = (hw + 1) & ~1;
        for (int y = 0; y < h; y++) {
            memset(rowBuf, 0, (size_t)hwEven * 2u);
            memcpy(rowBuf, px + (size_t)y * w, w);
            vramUploadSync(rowBuf, t->vx, t->vy + y, hwEven, 1);
        }
    }
}

void uploadBgPixels(const MnBgImg *b, const Ps1BgTex *t) {
    uploadBgPixelsFrom(b->idx, b->w, b->h, t);
}

Ps1BgTex *ensureBgUploaded(MnBgImg *b, bool freeIdxAfter) {
    if (!b || !g_ps1GPU) return nullptr;
    Ps1BgTex *t = static_cast<Ps1BgTex *>(b->tex);
    if (!t) {
        t = static_cast<Ps1BgTex *>(mnHeapAlloc(sizeof(Ps1BgTex)));
        if (!t) {
            if (freeIdxAfter && b->idx) { mnHeapFree(b->idx); b->idx = nullptr; }
            return nullptr;
        }
        const int hw = (b->w + 1) >> 1;
        t->rectSlot = vramAllocRect(hw, b->h, hw > 64, &t->vx, &t->vy);
        while (t->rectSlot < 0 && evictOneInactiveBg(b)) {
            t->rectSlot = vramAllocRect(hw, b->h, hw > 64, &t->vx, &t->vy);
        }
        t->clutSlot = allocClut256(&t->cx, &t->cy);
        while (t->clutSlot < 0 && evictOneInactiveBg(b)) {
            t->clutSlot = allocClut256(&t->cx, &t->cy);
        }
        if (t->rectSlot < 0 || t->clutSlot < 0) {
            if (t->rectSlot >= 0) vramFreeRect(t->rectSlot);
            if (t->clutSlot >= 0) freeClut256(t->clutSlot);
            mnHeapFree(t);
            /* Always free b->idx on load so off-screen preloaded BGs never bloat Menu Heap! */
            if (freeIdxAfter && b->idx) { mnHeapFree(b->idx); b->idx = nullptr; }
            return nullptr;
        }
        t->w = b->w;
        t->h = b->h;
        b->tex = t;
        vramBgTrackAdd(b);
        if (b->idx) {
            uploadBgPixels(b, t);
            if (freeIdxAfter) {
                mnHeapFree(b->idx);
                b->idx = nullptr;
            }
        } else if (b->name[0]) {
            /* Reload evicted BG pixels on demand from MNDATA.PAK (0 permanent heap cost!). */
            char path[128];
            snprintf(path, sizeof(path), "%s/bg/%s.mnbg", g_mn_dir, b->name);
            uint8_t *tmp = nullptr;
            uint32_t tmpSz = 0;
            if (ps1_mn_load_file(path, &tmp, &tmpSz) == 0) {
                if (tmpSz >= 528u + (uint32_t)b->w * b->h) {
                    uploadBgPixelsFrom(tmp + 528, b->w, b->h, t);
                }
                mnHeapFree(tmp);
            }
        }
        uploadBgClut(b, t);
        b->dirty = 0;
        return t;
    }
    if (b->dirty) {
        if (b->idx) uploadBgPixels(b, t);
        uploadBgClut(b, t);
        b->dirty = 0;
    }
    return t;
}

/* ============================================================================
 * 5. 3D Layer State (MNQ_3D instances -> pm1MenuDrawOrtho)
 * ============================================================================ */
constexpr int kMax3DInst = 16;
MnModelDesc s_3dInst[kMax3DInst];
int s_3dCount = 0;

/* ============================================================================
 * 6. Direct PS1 OT 2D + 3D Compositor (640x480 Q8 -> 320x240 PS1 Screen)
 * ============================================================================ */
inline uint32_t packXY(int x, int y) {
    if (x < -1024) x = -1024; else if (x > 1023) x = 1023;
    if (y < -1024) y = -1024; else if (y > 1023) y = 1023;
    return ((uint32_t)(uint16_t)(int16_t)x) | ((uint32_t)(uint16_t)(int16_t)y << 16);
}

inline uint32_t makeTPage(int vx, int vy, int bppCode, int abr) {
    /* bppCode: 0 = 4bpp, 1 = 8bpp; abr: 0 = 50/50, 1 = add, 2 = sub, 3 = add/4 */
    return (uint32_t)((vx >> 6) & 0xF) | (vy >= 256 ? (1u << 4) : 0u) |
           ((uint32_t)(abr & 3) << 5) | ((uint32_t)(bppCode & 3) << 7);
}

inline uint32_t makeClut(int cx, int cy) {
    return ((uint32_t)(cy & 0x1FF) << 6) | ((uint32_t)(cx >> 4) & 0x3F);
}

void emitFlatRect(int ot, int x0, int y0, int x1, int y1, uint32_t argb) {
    if (x1 <= x0 || y1 <= y0) return;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > 320) x1 = 320; if (y1 > 240) y1 = 240;
    if (x1 <= x0 || y1 <= y0) return;
    const uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    const uint32_t r = (argb >> 16) & 0xFFu;
    const uint32_t g = (argb >> 8) & 0xFFu;
    const uint32_t b = argb & 0xFFu;
    const uint32_t bgr = r | (g << 8) | (b << 16);
    const bool semi = (a < 248u);
    uint32_t *p = sr::chainPrim(semi ? 4 : 3, ot);
    if (!p) return;
    if (semi) {
        p[0] = 0xE1000000u; /* DR_TPAGE: ABR=0 (50% blend) */
        p[1] = 0x62000000u | bgr;
        p[2] = packXY(x0, y0);
        p[3] = packXY(x1 - x0, y1 - y0);
    } else {
        p[0] = 0x60000000u | bgr;
        p[1] = packXY(x0, y0);
        p[2] = packXY(x1 - x0, y1 - y0);
    }
}

void emitBrightnessOverlay(int ot, int x0, int y0, int x1, int y1, int bright) {
    if (bright == 0) return;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > 320) x1 = 320; if (y1 > 240) y1 = 240;
    if (x1 <= x0 || y1 <= y0) return;
    int mag = bright < 0 ? -bright : bright;
    if (mag > 16) mag = 16;
    const uint32_t c = (uint32_t)((mag * 255 + 8) / 16);
    const uint32_t bgr = c | (c << 8) | (c << 16);
    const int abr = (bright < 0) ? 2 : 1; /* 2 = B - F (fade to black), 1 = B + F (fade to white) */
    uint32_t *p = sr::chainPrim(4, ot);
    if (!p) return;
    p[0] = 0xE1000000u | ((uint32_t)abr << 5);
    p[1] = 0x62000000u | bgr;
    p[2] = packXY(x0, y0);
    p[3] = packXY(x1 - x0, y1 - y0);
}

/* Emit a textured quad spanning arbitrary texel coords (u0..u1, v0..v1) in Q8 on a VRAM rect (vx, vy),
 * automatically splitting at PS1 TPage boundaries (128px for 8bpp, 256px for 4bpp) so UV never wraps! */
void emitTexturedQuad(int ot, int32_t sx0, int32_t sy0, int32_t sw, int32_t sh,
                      int32_t u0q, int32_t v0q, int32_t u1q, int32_t v1q,
                      uint16_t vx, uint16_t vy, bool is8bpp, uint32_t clutAttr, uint32_t argb) {
    if (sw <= 0 || sh <= 0) return;
    const uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    const bool semi = (a < 248u);
    const uint32_t cmd = semi ? 0x2E808080u : 0x2C808080u;
    const int bppCode = is8bpp ? 1 : 0;
    const int pagePx = is8bpp ? 128 : 256;
    const int basePageX = vx & ~63;
    const int uBasePx = (vx & 63) * (is8bpp ? 2 : 4);
    const int vBasePx = vy & 255;

    /* Handle HFLIP (u0 > u1) and VFLIP (v0 > v1) cleanly by tracking direction. */
    const bool hflip = (u1q < u0q);
    const int32_t uMinQ = hflip ? u1q : u0q;
    const int32_t uMaxQ = hflip ? u0q : u1q;
    const int32_t uSpanQ = uMaxQ - uMinQ;
    if (uSpanQ <= 0) return;

    int32_t curUQ = uMinQ;
    while (curUQ < uMaxQ) {
        const int absU = uBasePx + (curUQ >> 8);
        const int col = absU / pagePx;
        const int nextColPx = (col + 1) * pagePx;
        const int32_t limitUQ = (nextColPx - uBasePx) << 8;
        int32_t segEndUQ = uMaxQ < limitUQ ? uMaxQ : limitUQ;
        if (segEndUQ <= curUQ) break;

        /* Map [curUQ, segEndUQ] linearly to PS1 screen X [px0, px1] (Q8 -> integer px). */
        int32_t px0, px1;
        int locU0, locU1;
        if (!hflip) {
            px0 = (sx0 + (int32_t)(((int64_t)(curUQ - uMinQ) * sw) / uSpanQ) + 128) >> 8;
            px1 = (sx0 + (int32_t)(((int64_t)(segEndUQ - uMinQ) * sw) / uSpanQ) + 128) >> 8;
            locU0 = (uBasePx + ((curUQ + 128) >> 8)) - col * pagePx;
            locU1 = (uBasePx + ((segEndUQ + 128) >> 8)) - col * pagePx;
        } else {
            px0 = (sx0 + (int32_t)(((int64_t)(uMaxQ - segEndUQ) * sw) / uSpanQ) + 128) >> 8;
            px1 = (sx0 + (int32_t)(((int64_t)(uMaxQ - curUQ) * sw) / uSpanQ) + 128) >> 8;
            locU0 = (uBasePx + ((segEndUQ + 128) >> 8)) - col * pagePx;
            locU1 = (uBasePx + ((curUQ + 128) >> 8)) - col * pagePx;
        }
        const int py0 = (sy0 + 128) >> 8;
        const int py1 = (sy0 + sh + 128) >> 8;
        if (px1 > px0 && py1 > py0) {
            int locV0 = vBasePx + ((v0q + 128) >> 8);
            int locV1 = vBasePx + ((v1q + 128) >> 8);
            /* Clamp upper edge of 256px span to 255 so u8 never wraps to 0! */
            if (locU0 > 255) locU0 = 255; else if (locU0 < 0) locU0 = 0;
            if (locU1 > 255) locU1 = 255; else if (locU1 < 0) locU1 = 0;
            if (locV0 > 255) locV0 = 255; else if (locV0 < 0) locV0 = 0;
            if (locV1 > 255) locV1 = 255; else if (locV1 < 0) locV1 = 0;
            if (!hflip && locU1 > locU0 && locU1 == pagePx && pagePx == 256) locU1 = 255;
            if (hflip && locU0 > locU1 && locU0 == pagePx && pagePx == 256) locU0 = 255;

            const uint32_t tpage = makeTPage(basePageX + col * 64, vy, bppCode, 0);
            uint32_t *p = sr::chainPrim(9, ot);
            if (!p) return;
            p[0] = cmd;
            p[1] = packXY(px0, py0); p[2] = (clutAttr << 16) | ((uint32_t)locV0 << 8) | (uint32_t)locU0;
            p[3] = packXY(px1, py0); p[4] = (tpage << 16)    | ((uint32_t)locV0 << 8) | (uint32_t)locU1;
            p[5] = packXY(px0, py1); p[6] = ((uint32_t)locV1 << 8) | (uint32_t)locU0;
            p[7] = packXY(px1, py1); p[8] = ((uint32_t)locV1 << 8) | (uint32_t)locU1;
        }
        curUQ = segEndUQ;
    }
}

/* Clip a convex polygon of {x, y, u, v} (Q8) to u >= uMin && u <= uMax and emit POLY_FT3 fan on one TPage. */
void emitAffineSlice(int ot, const int32_t poly[8][4], int n, int32_t uMinQ, int32_t uMaxQ,
                     const MnRegion *r, uint16_t vx, uint16_t vy, int col, uint32_t clutAttr) {
    int32_t a[10][4], b[10][4];
    memcpy(a, poly, sizeof(a[0]) * (size_t)n);
    for (int side = 0; side < 2 && n > 0; side++) {
        int m = 0;
        const int32_t lim = side == 0 ? uMinQ : uMaxQ;
        for (int i = 0; i < n; i++) {
            const int32_t *p = a[i], *q2 = a[(i + 1) % n];
            const int32_t dp = side == 0 ? (p[2] - lim) : (lim - p[2]);
            const int32_t dq = side == 0 ? (q2[2] - lim) : (lim - q2[2]);
            if (dp >= 0 && m < 10) memcpy(b[m++], p, sizeof(b[0]));
            if ((dp >= 0) != (dq >= 0) && m < 10) {
                const int32_t den = dp - dq;
                for (int k = 0; k < 4; k++)
                    b[m][k] = p[k] + (den ? (int32_t)(((int64_t)(q2[k] - p[k]) * dp) / den) : 0);
                m++;
            }
        }
        n = m;
        memcpy(a, b, sizeof(a[0]) * (size_t)n);
    }
    if (n < 3) return;
    const int basePageX = vx & ~63;
    const int uBasePx = (vx & 63) * 2;
    const int vBasePx = vy & 255;
    const uint32_t tpage = makeTPage(basePageX + col * 64, vy, 1, 0);
    uint32_t sxy[10];
    uint16_t uv[10];
    for (int i = 0; i < n; i++) {
        /* DS px (Q8) -> 640x480 (Q8) -> PS1 320x240 integer px (>> 9) */
        const int32_t fx = r->dx + MN_NUM_MUL(a[i][0] - r->sx0, r->scale);
        const int32_t fy = r->dy + MN_NUM_MUL(a[i][1] - r->sy0, r->scale);
        const int px = (fx + 256) >> 9;
        const int py = (fy + 256) >> 9;
        int lu = uBasePx + ((a[i][2] + 128) >> 8) - col * 128;
        int lv = vBasePx + ((a[i][3] + 128) >> 8);
        if (lu < 0) lu = 0; else if (lu > 255) lu = 255;
        if (lv < 0) lv = 0; else if (lv > 255) lv = 255;
        sxy[i] = packXY(px, py);
        uv[i] = (uint16_t)((lv << 8) | lu);
    }
    for (int i = 1; i + 1 < n; i++) {
        uint32_t *p = sr::chainPrim(7, ot);
        if (!p) return;
        p[0] = 0x24808080u;
        p[1] = sxy[0];     p[2] = (clutAttr << 16) | uv[0];
        p[3] = sxy[i];     p[4] = (tpage << 16)    | uv[i];
        p[5] = sxy[i + 1]; p[6] = uv[i + 1];
    }
}

void draw3DLayer(int engine, const MnRegion *rg, int otNear, int otFar) {
    if (!mn_3d_on(engine) || s_3dCount == 0 || !rg) return;
    /* Region viewport in PS1 320x240 Q8 (= DC 640x480 Q8 / 2). */
    const int32_t vpX = (rg->dx - MN_NUM_MUL(rg->sx0, rg->scale)) >> 1;
    const int32_t vpY = (rg->dy - MN_NUM_MUL(rg->sy0, rg->scale)) >> 1;
    const int32_t vpW = (128 * rg->scale); /* (256 * scale) / 2 */
    const int32_t vpH = (96 * rg->scale);  /* (192 * scale) / 2 */
    for (int i = 0; i < s_3dCount; i++) {
        const MnModelDesc &in = s_3dInst[i];
        if (in.engine != engine) continue;
        sr::Pm1MenuDesc d{};
        d.mdl = in.mdl;
        d.set = in.set;
        d.jidx = in.jidx;
        d.vidx = in.vidx;
        d.frameFx12 = in.frame;
        d.loop = in.loop;
        d.alpha = in.alpha;
        d.cull = in.cull;
        d.l = in.l; d.r = in.r; d.b = in.b; d.t = in.t; d.n = in.n; d.f = in.f;
        for (int k = 0; k < 3; k++) {
            d.eye[k] = in.eye[k];
            d.at[k] = in.at[k];
            d.pos[k] = in.pos[k];
            d.scale[k] = in.scale[k];
            d.lvec[k] = in.lvec[0][k];
        }
        d.rotY = in.rot_y;
        d.diff = in.diff; d.amb = in.amb; d.lcol = in.lcol[0];
        d.vpX = vpX; d.vpY = vpY; d.vpW = vpW; d.vpH = vpH;
        d.otNear = otNear;
        d.otFar = otFar;
        sr::pm1MenuDrawOrtho(d);
    }
}

/* ============================================================================
 * 7. Audio Hooks (MenuHooks -> PS1 SPU SYS.SRB + CD-XA MUSIC.TBL)
 * ============================================================================ */
#if SR_AUDIO
const char *const kSoundTestSdat[] = {
    "sys", "extra_end", "z1s", "z1b", "z1es", "z1eb", "z2s", "z2b", "z2es", "z2eb",
    "z3s", "z3b", "z3es", "z3eb", "z4s", "z4b", "z4es", "z4eb", "z5s", "z5b", "z5es",
    "z5eb", "z6s", "z6b", "z6es", "z6eb", "z7s", "z7b", "z7es", "z7eb", "zfes", "zfeb", "ze",
};

void menuEnsureSysBank() {
    if (strcmp(sound_bank_name(), "sys") != 0) {
        sound_load_bank("sys");
    }
}

void hookMenuBgm(int seq) {
    s_needXaResume = false;
    bgm_set_context("sys");
    bgm_play("sys", seq);
}
void hookMenuBgmStop(int fade) {
    s_needXaResume = false;
    bgm_stop(fade);
}
void hookMenuSe(int arc, int id) {
    menuEnsureSysBank();
    SysSound_StartSEArc(arc, id);
}
void hookMenuVoice(int id) {
    menuEnsureSysBank();
    SysSound_StartVoice(id, 0);
}
void hookMenuVoiceAlt(int id) {
    menuEnsureSysBank();
    SysSound_StartVoice(id, 1);
}
void hookMenuVoiceArc(int arc, int id) {
    menuEnsureSysBank();
    Sound_PlayVoice(nullptr, (uint32_t)arc, (uint32_t)id);
}
void hookMenuStopAll() {
    s_needXaResume = false;
    bgm_stop_sound_all();
}
void hookSoundTestStop(int arc, int id, int fade) {
    NNS_SndPlayerStopSeqBySeqArcIdx(arc, id, fade);
}
void hookSoundTest(int index, int archive, int type, int group, int arc, int id) {
    (void)index;
    s_needXaResume = false;
    const char *sd = (archive >= 0 && archive < (int)(sizeof(kSoundTestSdat) / sizeof(kSoundTestSdat[0])))
                         ? kSoundTestSdat[archive]
                         : "sys";
    bgm_stop_sound_all();
    if (type == 0) {
        if (archive == 0 && group == 0xe) {
            /* Staff roll recordings (Final_Roll / Extra_Roll) */
            audio_music_play(id == 1 ? "sys__Extra_Roll" : "sys__Final_Roll", 0, 0);
        } else {
            bgm_set_context(sd);
            bgm_play(sd, id);
        }
        return;
    }
    char bank[16];
    if (strcmp(sd, "sys") == 0 && arc != 0 && arc != 1 && arc != 2 && arc != 3 && arc != 0x11) {
        snprintf(bank, sizeof(bank), "sys_a%02x", arc & 0xff);
        if (strcmp(sound_bank_name(), bank) != 0) {
            if (sound_load_bank(bank) != 0) menuEnsureSysBank();
        }
    } else if (strcmp(sound_bank_name(), sd) != 0) {
        if (sound_load_bank(sd) != 0) menuEnsureSysBank();
    }
    if (type == 1) {
        Sound_PlaySeqArcEx(nullptr, arc, id);
    } else if (type == 2) {
        Sound_PlayVoice(nullptr, (uint32_t)arc, (uint32_t)id);
    }
}
#endif

/* ============================================================================
 * 8. MenusPs1Ops Implementations (called by resident core.cpp)
 * ============================================================================ */
bool opsStart(uint8_t *heapBase, uint32_t heapBytes, uint32_t mndataLba, const uint8_t *toc, uint32_t tocCount,
              bool resumeFromStage, MenuExit exitHow, uint32_t score, int lives, int emeralds, uint32_t time) {
    mnHeapInit(heapBase, heapBytes);
    vramReset();
    s_mndataLba = mndataLba;
    s_toc = toc;
    s_tocCount = tocCount;
    s_needXaResume = false;
    s_3dCount = 0;

    menus_set_paths("/cd/menus", "/cd/sprites");
#if SR_AUDIO
    memset(&g_menu_hooks, 0, sizeof(g_menu_hooks));
    g_menu_hooks.bgm = hookMenuBgm;
    g_menu_hooks.bgm_stop = hookMenuBgmStop;
    g_menu_hooks.se = hookMenuSe;
    g_menu_hooks.voice = hookMenuVoice;
    g_menu_hooks.voice_alt = hookMenuVoiceAlt;
    g_menu_hooks.voice_arc = hookMenuVoiceArc;
    g_menu_hooks.stop_all = hookMenuStopAll;
    g_menu_hooks.sound_test = hookSoundTest;
    g_menu_hooks.sound_test_stop = hookSoundTestStop;
    menuEnsureSysBank();
#endif

    if (menus_init() != 0) return false;
    s_exitReq.kind = MENU_REQ_NONE;
    if (resumeFromStage) {
        /* the original goes straight on from some exits (act 1 -> act 2, retry, next boss...): keep that request
         * for the first menu frame instead of dropping it (it left the game on a blank SegaLogo state, RV-51) */
        s_exitReq = menus_stage_exit(exitHow, score, lives, emeralds, time);
    }
    return true;
}

MenuRequest opsRunFrame(const InputState *in) {
    s_needXaResume = false;
    if (s_exitReq.kind != MENU_REQ_NONE) {
        const MenuRequest r = s_exitReq;
        s_exitReq.kind = MENU_REQ_NONE;
        return r;
    }
    MenuRequest req = menus_run_frame(in);
#if SR_AUDIO
    if (s_needXaResume && req.kind == MENU_REQ_NONE && PS1XaPaused()) {
        PS1XaResume();
    }
    s_needXaResume = false;
#endif
    return req;
}

void opsDraw() {
    const MnDraw *list = nullptr;
    const int n = mn_sorted(&list);
    /* Backdrop fill (SegaLogo / TitleDemo white fill) at OT 1020. */
    if (g_mn_comp.fill) {
        emitFlatRect(1020, 0, 0, 320, 240, g_mn_comp.fill);
    }

    /* Count MNQ_3D markers so each gets a clean 192-bucket Z-sorting sub-band. */
    int n3d = 0;
    for (int i = 0; i < n; i++) {
        if (list[i].q->kind == MNQ_3D) n3d++;
    }
    const int otBand3D = (n3d > 0) ? (n3d == 1 ? 220 : 120) : 0;

    /* Walk FRONT-TO-BACK (i = n-1 down to 0) with INCREASING OT buckets (16 .. 1000).
     * Because PS1 DMA2 renders high OT -> low OT and chainPrim prepends LIFO within a bucket,
     * front-to-back with increasing OT guarantees 100% exact back-to-front DS compositing! */
    int ot = 16;
    const int otTop = 1004;
    const int otAvail2D = otTop - ot - n3d * otBand3D;
    const int step2D = (n > 1 && otAvail2D > n) ? (otAvail2D / n) : 1;
    int splitBrightOt = -1;

    for (int i = n - 1; i >= 0; i--) {
        const MnQuad *q = list[i].q;
        const MnRegion *r = list[i].r;

        if (g_mn_comp.split_bright && splitBrightOt < 0 && r->engine == 0) {
            /* Engine 0's fade overlay sits directly in front of the frontmost engine-0 item! */
            splitBrightOt = ot;
            if (ot < otTop) ot++;
        }

        if (q->kind == MNQ_3D) {
            const int otNear = ot;
            int otFar = ot + otBand3D - 1;
            if (otFar > otTop) otFar = otTop;
            draw3DLayer(q->engine, r, otNear, otFar);
            ot = otFar + 1;
            if (ot > otTop) ot = otTop;
            continue;
        }

        if (q->kind == MNQ_AFFINE) {
            if (q->bg) {
                Ps1BgTex *t = ensureBgUploaded(const_cast<MnBgImg *>(q->bg), false);
                if (t) {
                    int32_t poly[8][4];
                    int nv = mn_affine_clip(q, r, poly);
                    if (nv >= 3) {
                        const uint32_t clut = makeClut(t->cx, t->cy);
                        const int uBasePx = (t->vx & 63) * 2;
                        const int maxCol = (uBasePx + t->w + 127) / 128;
                        for (int col = 0; col < maxCol; col++) {
                            int32_t uMinQ = (col * 128 - uBasePx) << 8;
                            int32_t uMaxQ = ((col + 1) * 128 - uBasePx) << 8;
                            if (uMinQ < 0) uMinQ = 0;
                            if (uMaxQ > MNI(t->w)) uMaxQ = MNI(t->w);
                            if (uMaxQ > uMinQ)
                                emitAffineSlice(ot, poly, nv, uMinQ, uMaxQ, r, t->vx, t->vy, col, clut);
                        }
                    }
                }
            }
        } else {
            MnOut o;
            if (mn_project(q, r, &o)) {
                /* Convert DC 640x480 Q8 -> PS1 320x240 Q8 (exact >> 1). */
                const int32_t sx0 = o.x >> 1;
                const int32_t sy0 = o.y >> 1;
                const int32_t sw = o.w >> 1;
                const int32_t sh = o.h >> 1;
                if (q->kind == MNQ_FLAT) {
                    emitFlatRect(ot, (sx0 + 128) >> 8, (sy0 + 128) >> 8,
                                 (sx0 + sw + 128) >> 8, (sy0 + sh + 128) >> 8, q->argb);
                } else if (q->kind == MNQ_BG && q->bg) {
                    Ps1BgTex *t = ensureBgUploaded(const_cast<MnBgImg *>(q->bg), false);
                    if (t) {
                        emitTexturedQuad(ot, sx0, sy0, sw, sh, o.u0, o.v0, o.u1, o.v1,
                                         t->vx, t->vy, true, makeClut(t->cx, t->cy), q->argb);
                    }
                } else if (q->kind == MNQ_SPRITE && q->res && q->page < q->res->n_pages) {
                    const Ps1ResTex *rt = static_cast<const Ps1ResTex *>(q->res->atlas);
                    if (rt && rt->rectSlot[q->page] >= 0) {
                        uint32_t clut = 0;
                        bool is8 = (rt->is8bpp[q->page] != 0);
                        if (is8) {
                            clut = makeClut(rt->pt8Cx[q->page], rt->pt8Cy[q->page]);
                        } else if (q->res->pal.image_pal && q->image < q->res->pal.n_images) {
                            uint16_t pi = q->res->pal.image_pal[q->image];
                            if (pi < rt->nPal) clut = rt->palAttr[pi];
                        }
                        emitTexturedQuad(ot, sx0, sy0, sw, sh, o.u0, o.v0, o.u1, o.v1,
                                         rt->vx[q->page], rt->vy[q->page], is8, clut, q->argb);
                    }
                }
            }
        }
        ot += step2D;
        if (ot > otTop) ot = otTop;
    }

    /* Brightness fade overlays: engine-0 split fade, per-player VS fade, or full-screen base fade. */
    if (g_mn_comp.split_bright && splitBrightOt >= 0 && g_mn_bright[0] != 0) {
        emitBrightnessOverlay(splitBrightOt, 0, 0, 320, 240, g_mn_bright[0]);
    }
    if (g_mn_comp.nbr > 0) {
        for (int i = 0; i < g_mn_comp.nbr && i < 2; i++) {
            const int br = g_mn_bright[g_mn_comp.br[i].engine & 3];
            if (br != 0) {
                const int x0 = (g_mn_comp.br[i].x + 256) >> 9;
                const int y0 = (g_mn_comp.br[i].y + 256) >> 9;
                const int x1 = (g_mn_comp.br[i].x + g_mn_comp.br[i].w + 256) >> 9;
                const int y1 = (g_mn_comp.br[i].y + g_mn_comp.br[i].h + 256) >> 9;
                emitBrightnessOverlay(4, x0, y0, x1, y1, br);
            }
        }
    } else {
        const int br = g_mn_bright[g_mn_comp.base & 3];
        if (br != 0) {
            emitBrightnessOverlay(4, 0, 0, 320, 240, br);
        }
    }
    mn_flush_freed();
}

void opsShutdown() {
    menus_shutdown();
    mn_flush_freed();
    s_3dCount = 0;
    s_needXaResume = false;
    vramReset();
}

void opsGetStats(sr::MenusStats *out) {
    if (!out) return;
    out->heapUsed = s_heapUsed;
    out->heapPeak = s_heapPeak;
    out->heapAllocs = s_heapAllocs;
    out->heapFails = s_heapFails;
    out->vramTexUsed = s_vramTexUsed;
    out->vramClut256 = s_clut256Used;
    out->vramClut16 = s_clut16Used;
    out->sceneName = mn_scene_name();
    out->language = menus_language();
}

void opsSetLanguage(int lang) { menus_set_language(lang); }
int opsGetLanguage() { return menus_language(); }

void opsSetSavePreset(uint32_t flags, uint16_t sonicProg, uint16_t blazeProg, uint8_t emeralds) {
    gSaveData.unk8 |= flags;
    if (sonicProg > gSaveData.unkC) gSaveData.unkC = sonicProg;
    if (blazeProg > gSaveData.unk64) gSaveData.unk64 = blazeProg;
    gSaveData.unkF |= emeralds;
    SaveData_CommitOrShowError(nullptr);
}

const char *opsSceneName() { return mn_scene_name(); }
int opsTextMask(const char *s, uint8_t *out, int w, int h) { return menus_text_mask(s, out, w, h); }

const sr::MenusPs1Ops s_menusOps = {
    opsStart,
    opsRunFrame,
    opsDraw,
    opsShutdown,
    opsGetStats,
    opsSetLanguage,
    opsGetLanguage,
    opsSetSavePreset,
    opsSceneName,
    opsTextMask,
};

}  // namespace

/* ============================================================================
 * C Symbols Required by dreamcast/game/menus/ (all live inside MENUS.OVL!)
 * ============================================================================ */
extern "C" {

void *ps1_mn_malloc(size_t n) { return mnHeapAlloc(n); }
void *ps1_mn_calloc(size_t n, size_t sz) {
    const size_t tot = n * sz;
    void *p = mnHeapAlloc(tot);
    if (p) memset(p, 0, tot);
    return p;
}
void ps1_mn_free(void *p) { mnHeapFree(p); }

int ps1_mn_load_file(const char *path, uint8_t **out, uint32_t *size) {
    char norm[160];
    *out = nullptr;
    *size = 0;
    if (!normalizeMenuPath(path, norm)) return -1;
    uint32_t secOff = 0, byteSz = 0;
    if (!tocFind(fnv1aLower(norm), &secOff, &byteSz) || byteSz == 0) return -1;

#if SR_AUDIO
    if (PS1XaPlaying()) {
        PS1XaPause();
        s_needXaResume = true;
    }
#endif
    const uint32_t secCnt = (byteSz + 2047u) >> 11;
    uint8_t *buf = static_cast<uint8_t *>(mnHeapAlloc(secCnt << 11));
    if (!buf) {
        printf("menus: OOM reading %s (%u B, used=%u)\n", norm, (unsigned)byteSz, (unsigned)s_heapUsed);
        return -1;
    }
    if (!sr_cdReadBlocking(s_mndataLba + secOff, secCnt, buf)) {
        mnHeapFree(buf);
        return -1;
    }
    *out = buf;
    *size = byteSz;
    return 0;
}

void ps1_mn_bg_on_load(MnBgImg *b) {
    ensureBgUploaded(b, true);
}

void ps1_mn_res_on_load(MnRes *r, int page_is_pt8_mask) {
    if (!r || !g_ps1GPU) return;
    Ps1ResTex *rt = static_cast<Ps1ResTex *>(mnHeapAlloc(sizeof(Ps1ResTex)));
    if (!rt) return;
    memset(rt, 0, sizeof(*rt));
    for (int i = 0; i < 4; i++) {
        rt->rectSlot[i] = -1;
        rt->pt8ClutSlot[i] = -1;
    }

    /* Upload 16-color PAL4 palettes (converting DC ARGB1555 -> PS1 BGR555 with STP=0x8000). */
    if (r->pal.n_pal > 0 && r->pal.pal) {
        rt->nPal = r->pal.n_pal;
        rt->palSlots = static_cast<int16_t *>(mnHeapAlloc(sizeof(int16_t) * rt->nPal));
        rt->palAttr = static_cast<uint16_t *>(mnHeapAlloc(sizeof(uint16_t) * rt->nPal));
        if (rt->palSlots && rt->palAttr) {
            alignas(4) uint16_t clut[16];
            for (int pi = 0; pi < rt->nPal; pi++) {
                uint16_t cx = 0, cy = 0;
                int sl = allocClut16(&cx, &cy);
                rt->palSlots[pi] = (int16_t)sl;
                rt->palAttr[pi] = (sl >= 0) ? (uint16_t)makeClut(cx, cy) : 0;
                if (sl >= 0) {
                    const uint16_t *src = r->pal.pal + pi * 16;
                    for (int k = 0; k < 16; k++) clut[k] = dcArgb1555ToPs1(src[k], k);
                    vramUploadSync(clut, cx, cy, 16, 1);
                }
            }
        }
    }

    /* Keep CPU-side 4bpp texels ONLY for resources that call mn_image_texel / mn_image_opaque! */
    const bool keepTexels = (strncmp(r->id, "act__mnu_titl", 13) == 0) ||
                            (strncmp(r->id, "act__mnu_msg", 12) == 0);

    for (int i = 0; i < r->n_pages && i < 4; i++) {
        if (!r->texels[i]) continue;
        const uint16_t w = r->pages[i].w, h = r->pages[i].h;
        rt->pw[i] = w;
        rt->ph[i] = h;
        if (page_is_pt8_mask & (1 << i)) {
            rt->is8bpp[i] = 1;
            const int hw = (w + 1) >> 1;
            rt->rectSlot[i] = vramAllocRect(hw, h, hw > 64, &rt->vx[i], &rt->vy[i]);
            while (rt->rectSlot[i] < 0 && evictOneInactiveBg(nullptr)) {
                rt->rectSlot[i] = vramAllocRect(hw, h, hw > 64, &rt->vx[i], &rt->vy[i]);
            }
            rt->pt8ClutSlot[i] = allocClut256(&rt->pt8Cx[i], &rt->pt8Cy[i]);
            while (rt->pt8ClutSlot[i] < 0 && evictOneInactiveBg(nullptr)) {
                rt->pt8ClutSlot[i] = allocClut256(&rt->pt8Cx[i], &rt->pt8Cy[i]);
            }
            if (rt->rectSlot[i] >= 0 && rt->pt8ClutSlot[i] >= 0) {
                alignas(4) uint16_t clut[256];
                const uint16_t *srcPal = reinterpret_cast<const uint16_t *>(r->texels[i]);
                for (int k = 0; k < 256; k++) clut[k] = (k == 0 || srcPal[k] == 0) ? 0 : (uint16_t)(0x8000u | (srcPal[k] & 0x7FFFu));
                vramUploadSync(clut, rt->pt8Cx[i], rt->pt8Cy[i], 256, 1);
                vramUploadSync(reinterpret_cast<const uint16_t *>(r->texels[i] + 512), rt->vx[i], rt->vy[i], hw, h);
            }
            mnHeapFree(r->texels[i]);
            r->texels[i] = nullptr;
        } else {
            rt->is8bpp[i] = 0;
            const int hw = w >> 2; /* 4bpp: 4 pixels per 16-bit halfword */
            rt->rectSlot[i] = vramAllocRect(hw, h, hw > 64, &rt->vx[i], &rt->vy[i]);
            while (rt->rectSlot[i] < 0 && evictOneInactiveBg(nullptr)) {
                rt->rectSlot[i] = vramAllocRect(hw, h, hw > 64, &rt->vx[i], &rt->vy[i]);
            }
            if (rt->rectSlot[i] >= 0) {
                vramUploadSync(reinterpret_cast<const uint16_t *>(r->texels[i]), rt->vx[i], rt->vy[i], hw, h);
            }
            if (!keepTexels) {
                mnHeapFree(r->texels[i]);
                r->texels[i] = nullptr;
            }
        }
    }
    r->atlas = rt;
}

void mn_bg_release_tex(MnBgImg *b) {
    if (!b || !b->tex) return;
    vramBgTrackRemove(b);
    Ps1BgTex *t = static_cast<Ps1BgTex *>(b->tex);
    vramFreeRect(t->rectSlot);
    freeClut256(t->clutSlot);
    mnHeapFree(t);
    b->tex = nullptr;
}

void mn_res_release_tex(MnRes *r) {
    if (!r || !r->atlas) return;
    Ps1ResTex *rt = static_cast<Ps1ResTex *>(r->atlas);
    for (int i = 0; i < 4; i++) {
        vramFreeRect(rt->rectSlot[i]);
        freeClut256(rt->pt8ClutSlot[i]);
    }
    if (rt->palSlots) {
        for (int pi = 0; pi < rt->nPal; pi++) freeClut16(rt->palSlots[pi]);
        mnHeapFree(rt->palSlots);
    }
    if (rt->palAttr) mnHeapFree(rt->palAttr);
    mnHeapFree(rt);
    r->atlas = nullptr;
}

int mn_project(const MnQuad *q, const MnRegion *r, MnOut *o) {
    mn_num x0 = q->x, y0 = q->y, x1 = q->x + q->w, y1 = q->y + q->h;
    mn_num u0 = q->u0, v0 = q->v0, u1 = q->u1, v1 = q->v1;
    const mn_num qw = q->w ? q->w : MNI(1);
    const mn_num qh = q->h ? q->h : MNI(1);
    if (x0 < r->sx0) {
        u0 += (mn_num)(((int64_t)(u1 - u0) * (r->sx0 - x0)) / qw);
        x0 = r->sx0;
    }
    if (x1 > r->sx1) {
        u1 += (mn_num)(((int64_t)(u1 - u0) * (r->sx1 - x1)) / qw);
        x1 = r->sx1;
    }
    if (y0 < r->sy0) {
        v0 += (mn_num)(((int64_t)(v1 - v0) * (r->sy0 - y0)) / qh);
        y0 = r->sy0;
    }
    if (y1 > r->sy1) {
        v1 += (mn_num)(((int64_t)(v1 - v0) * (r->sy1 - y1)) / qh);
        y1 = r->sy1;
    }
    if (x1 <= x0 || y1 <= y0) return 0;
    o->x = r->dx + MN_NUM_MUL(x0 - r->sx0, r->scale);
    o->y = r->dy + MN_NUM_MUL(y0 - r->sy0, r->scale);
    o->w = MN_NUM_MUL(x1 - x0, r->scale);
    o->h = MN_NUM_MUL(y1 - y0, r->scale);
    o->u0 = u0; o->v0 = v0; o->u1 = u1; o->v1 = v1;
    return 1;
}

/* 3D Layer API (replaces mn_model.c on PS1). */
MnLayer3D g_mn_3d;
char g_mn_models_dir[96] = "/cd/models";

void mn_3d_reset(void) { s_3dCount = 0; }
int mn_3d_count(void) { return s_3dCount; }
int mn_3d_count_e(int engine) {
    int n = 0;
    for (int i = 0; i < s_3dCount; i++) n += (s_3dInst[i].engine == engine);
    return n;
}
void mn_3d_free(void) { s_3dCount = 0; }
int mn_3d_anim_frames(int set, int idx) { return sr::pm1MenuAnimFrames(set, idx); }
void mn_3d_add(const MnModelDesc *d) {
    if (d && s_3dCount < kMax3DInst) s_3dInst[s_3dCount++] = *d;
}
void mn_3d_add_zonemap_char(int chara, s32 x, s32 y, u16 rot_y, int set, int jidx, int vidx, s32 frame, int loop,
                            int alpha) {
    /* Exact integer Q8 port of mn_model.c:135-168 (ZoneMap_DrawCharModel). */
    MnModelDesc d;
    memset(&d, 0, sizeof(d));
    d.mdl = chara & 1;
    d.set = set;
    d.jidx = jidx;
    d.vidx = vidx;
    d.frame = frame;
    d.loop = loop;
    d.alpha = alpha;
    d.t = MNF(95.0f);
    d.b = MNF(-96.0f);
    d.l = MNF(-128.0f);
    d.r = MNF(127.0f);
    d.n = MNF(1.0f);
    d.f = MNF(200.0f);
    d.eye[2] = MNF(100.0f);
    d.pos[0] = MN_FX12_NUM(x) - MNI(128);
    d.pos[1] = MNI(95) - MN_FX12_NUM(y);
    d.pos[2] = 0;
    d.scale[0] = d.scale[1] = d.scale[2] = MNF(4.0f);
    d.rot_y = rot_y;
    d.cull = 2;
    d.diff = 0x7fff;
    d.amb = 0x5ef7;
    d.nlights = 1;
    d.lcol[0] = 0x7fff;
    d.lvec[0][0] = 0;
    d.lvec[0][1] = -2896;
    d.lvec[0][2] = -2896;
    mn_3d_add(&d);
}

void menus_draw_tr(void) { opsDraw(); }
void menus_draw_list(int) {}
void menus_set_models_dir(const char *dir) {
    if (dir) snprintf(g_mn_models_dir, sizeof(g_mn_models_dir), "%s", dir);
}

void menus_ovl_register(void) {
    sr::ps1MenusRegister(&s_menusOps);
}

}  // extern "C"

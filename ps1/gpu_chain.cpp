/* P03 WP2: see gpu_chain.hh. */
#include "gpu_chain.hh"
#include <stdio.h>
#include "srbuild.h"

#include <common/hardware/dma.h>
#include <psyqo/fragments.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/gpu.hh>
#include <psyqo/kernel.hh>

#include "platform/cdread.hh"
#include "platform/perf.hh"

namespace sr {
volatile uint32_t g_srChainWords, g_srChainPrims, g_srChainOverflows, g_srChainWaits, g_srChainLastWords;
int g_srViewH = 240, g_srViewRow = -24;
}

namespace {

#if SR_CORE && SR_MODEL_BENCH
constexpr unsigned kArenaWords = 7936; /* 31 KiB x 2 double-buffered arenas (62 KiB = 15,872 words for bosses!) */
constexpr unsigned kChainBufs = 2;
#else
constexpr unsigned kArenaWords = 8 * 1024;
constexpr unsigned kChainBufs = 1;
#endif

alignas(4) psyqo::Fragments::ChainEntry s_otBuf[kChainBufs][sr::kOtBuckets + 1];
alignas(4) uint32_t s_arenaBuf[kChainBufs][kArenaWords];
uint32_t *s_extArena[kChainBufs];
unsigned s_curCap = kArenaWords;
unsigned s_curBuf;
bool s_hasPending;
unsigned s_used;
unsigned s_pendingUsed;

inline psyqo::Fragments::ChainEntry *curOt() { return s_otBuf[s_curBuf]; }
/* the table the primitives go to: the frame's, or one of the split screen's (chainViewBegin) */
constexpr unsigned kOverlayBuckets = 32;
psyqo::Fragments::ChainEntry s_overlayOt[kChainBufs][kOverlayBuckets + 1];
psyqo::Fragments::ChainEntry *s_viewMem, *s_viewOt;
unsigned s_viewN = sr::kOtBuckets;
inline psyqo::Fragments::ChainEntry *dstOt() { return s_viewOt ? s_viewOt : curOt(); }
inline uint32_t *curArena() { return s_extArena[s_curBuf] ? s_extArena[s_curBuf] : s_arenaBuf[s_curBuf]; }

inline void clearOt(psyqo::Fragments::ChainEntry *ot, unsigned n) {
    ot[0].setEndMarker();
    /* eight a turn: this runs for every picture, 1,024 entries */
    uint32_t link = (uintptr_t)ot & 0xffffff;
    unsigned i = 1;
    for (; i + 7 <= n; i += 8, link += 32) {
        ot[i].head = link;
        ot[i + 1].head = link + 4;
        ot[i + 2].head = link + 8;
        ot[i + 3].head = link + 12;
        ot[i + 4].head = link + 16;
        ot[i + 5].head = link + 20;
        ot[i + 6].head = link + 24;
        ot[i + 7].head = link + 28;
    }
    for (; i <= n; i++, link += 4) ot[i].head = link;
}

inline bool gpuReady() { return (psyqo::Hardware::GPU::Ctrl & (1u << 26)) != 0; }
inline bool dmaBusy() { return (DMA_CTRL[DMA_GPU].CHCR & 0x01000000u) != 0; }

}  // namespace

void sr::chainSetExternalArena(uint32_t *buf0, uint32_t *buf1, unsigned words) {
    chainWait();
    s_hasPending = false;
    if (buf0 && words > 0) {
        s_extArena[0] = buf0;
        if (kChainBufs > 1) s_extArena[1] = buf1 ? buf1 : buf0;
        s_curCap = words;
    } else {
        for (unsigned i = 0; i < kChainBufs; i++) s_extArena[i] = nullptr;
        s_curCap = kArenaWords;
    }
    /* the arena changed under this frame's list: the prims already linked live in the old one, which the next
     * frame's build or a buffer free can overwrite while DMA2 still reads them (DuckStation hung after cutscene
     * scene changes and the stage load that follows a cutscene, both inside a frame). The frame restarts its list. */
    chainBegin();
}

void sr::chainEnableBossDoubleBuf(uint32_t *buf1, unsigned words) {
    chainWait();
    s_hasPending = false;
    const unsigned maxBuiltIn = kChainBufs * kArenaWords;
    if (buf1 && words > 0 && words <= maxBuiltIn) {
        s_extArena[0] = &s_arenaBuf[0][0];
        if (kChainBufs > 1) s_extArena[1] = buf1;
        s_curCap = words;
    }
    chainBegin();   /* as chainSetExternalArena: the list restarts in the new arena */
}

uint8_t *sr::chainBorrow(uint32_t bytes) {
    if (bytes > sizeof(s_arenaBuf)) return nullptr;
    chainWait();
    s_hasPending = false;
    return reinterpret_cast<uint8_t *>(&s_arenaBuf[0][0]);
}

void sr::chainEnableBigSingle() {
    /* the built-in pair as one arena for both frames (submitted at once, chainIsSingleBuf): no RAM, the GPU's draw of
     * a frame no longer overlaps the next frame's build */
    if (kChainBufs > 1) chainSetExternalArena(&s_arenaBuf[0][0], &s_arenaBuf[0][0], kChainBufs * kArenaWords);
}

bool sr::chainIsSingleBuf() {
    return (kChainBufs <= 1) || (s_extArena[0] != nullptr && s_extArena[0] == s_extArena[1]);
}

void sr::chainBegin() {
    s_used = 0;
    g_srChainWords = 0;
    g_srChainPrims = 0;
    /* platform/ot.hh's clear: ot[0] ends; ot[i] links to the address of ot[i-1] */
    s_viewOt = nullptr;
    s_viewN = kOtBuckets;
    clearOt(curOt(), kOtBuckets);
}

void sr::chainViewsMemory(uint32_t *mem) {
    chainWait();
    s_hasPending = false;
    s_viewMem = reinterpret_cast<psyqo::Fragments::ChainEntry *>(mem);
    chainBegin();
}

void sr::chainViewBegin(int view) {
    s_viewOt = nullptr;
    s_viewN = kOtBuckets;
    if (view == 1 && s_viewMem) s_viewOt = s_viewMem + s_curBuf * (kOtBuckets + 1);
    if (view == 2) {
        s_viewOt = s_overlayOt[s_curBuf];
        s_viewN = kOverlayBuckets;
    }
    if (s_viewOt) clearOt(s_viewOt, s_viewN);
}

void sr::chainViewEnd(int y, int h) {
    /* the last packet of the farthest bucket: the first one of this table the GPU gets */
    if (uint32_t *p = chainPrim(3, (int)s_viewN - 1)) {
        p[0] = 0xE3000000u | ((uint32_t)y << 10);
        p[1] = 0xE4000000u | ((uint32_t)(y + h - 1) << 10) | 319u;
        p[2] = 0xE5000000u | ((uint32_t)y << 11);
    }
}

uint32_t sr::chainUsed() { return s_used; }
uint32_t sr::chainRoom() { return s_curCap - s_used; }

/* A model seen in both halves: its projection offset is a whole number of pixels, so its packets differ only by that
 * offset. The bucket of a packet is where view 0's table holds it; order inside a bucket is kept. */
__attribute__((optimize("O2"))) bool sr::chainReplay(uint32_t from, uint32_t to, int lo, int hi, int dx, int dy, uint32_t tint, bool own) {
    if (to <= from) return true;
    if (s_used + (to - from) > s_curCap) return false;
    uint32_t *const base = curArena();
    const uint32_t a0 = (uint32_t)((uintptr_t)(base + from) & 0xffffff), len = (to - from) * 4;
    const uint32_t *src = reinterpret_cast<const uint32_t *>((own ? dstOt() : curOt()) + 1);
    uint32_t *dst = reinterpret_cast<uint32_t *>(dstOt() + 1);
    uint32_t *out = base + s_used;
    const uint32_t dxy = ((uint32_t)dx & 0xffffu) | (uint32_t)dy << 16, low = dxy & 0x7fff7fffu;
    unsigned prims = 0, words = 0;
    for (int z = lo; z <= hi; z++) {
        const uint32_t stop = (uint32_t)((uintptr_t)(src + z - 1) & 0xffffff); /* an empty bucket links there */
        uint32_t at = src[z] & 0xffffff;
        if (at == stop) continue;
        uint32_t *link = &dst[z];
        const uint32_t old = dst[z] & 0xffffff;
        while (at != stop && at != 0xffffff) {
            const uint32_t *p = reinterpret_cast<const uint32_t *>(0x80000000u | at);
            const uint32_t head = p[0];
            at = head & 0xffffff;
            if ((uint32_t)((uintptr_t)p & 0xffffff) - a0 >= len) continue;
            const unsigned n = head >> 24;
            *link = (*link & 0xff000000u) | (uint32_t)((uintptr_t)out & 0xffffff);
            link = out;
            out[0] = (n << 24) | old;
            out[1] = tint ? (p[1] & 0xff000000u) | tint : p[1];
            /* a corner at a time: its place moved (the halves of the word apart), its texels as they are */
            uint32_t *o = out + 2;
            out += n + 1;
            const uint32_t *q = p + 2;
            while (o < out) {
                const uint32_t xy = q[0], uv = q[1];
                q += 2;
                o[0] = (((xy ^ dxy) & 0x80008000u) ^ ((xy & 0x7fff7fffu) + low));
                o[1] = uv;
                o += 2;
            }
            words += n;
            prims++;
        }
    }
    s_used = (uint32_t)(out - base);
    g_srChainPrims = g_srChainPrims + prims;
    g_srChainWords = g_srChainWords + words;
    return true;
}

void sr::chainViewsLink() {
    auto *v1 = s_viewMem ? s_viewMem + s_curBuf * (kOtBuckets + 1) : nullptr;
    auto *ov = s_overlayOt[s_curBuf];
    if (v1) {
        curOt()[0].head = (uintptr_t)&v1[kOtBuckets] & 0xffffff;
        v1[0].head = (uintptr_t)&ov[kOverlayBuckets] & 0xffffff;
    } else {
        curOt()[0].head = (uintptr_t)&ov[kOverlayBuckets] & 0xffffff;
    }
    s_viewOt = nullptr;
    s_viewN = kOtBuckets;
}

#if SR_DEBUG_OVERLAY || SR_TEST
/* the emulators take a packet of any length, a console does not (REG-179): the first one is reported */
SR_COLD static void checkNode(unsigned words) {
    static bool told;
    if (words <= sr::kNodeWords || told) return;
    told = true;
    printf("SRUSH chain check: a packet of %u words\n", words);
}
#else
static inline void checkNode(unsigned) {}
#endif

uint32_t *sr::chainPrim(unsigned words, int z) {
    checkNode(words);
    if (z < 0) z = 0;
    if (z > (int)s_viewN - 1) z = (int)s_viewN - 1;
    if (words == 0) return nullptr;
    if (s_used + words + 1 > s_curCap) {
        g_srChainOverflows = g_srChainOverflows + 1;
        return nullptr;
    }
    auto *frag = reinterpret_cast<psyqo::Fragments::ChainEntry *>(&curArena()[s_used]);
    s_used += words + 1;
    auto *table = dstOt() + 1;
    frag->set(&table[z], words);
    table[z].head = (uintptr_t)frag & 0xffffff;
    g_srChainWords = g_srChainWords + words;
    g_srChainPrims = g_srChainPrims + 1;
    return reinterpret_cast<uint32_t *>(frag + 1);
}

sr::ChainSpan sr::chainSpanBegin(unsigned maxWords, int z) {
    if (z < 0) z = 0;
    if (z > (int)s_viewN - 1) z = (int)s_viewN - 1;
    ChainSpan span{};
    if (maxWords == 0 || s_used + maxWords + 1 > s_curCap) {
        g_srChainOverflows = g_srChainOverflows + 1;
        return span;
    }
    auto *frag = reinterpret_cast<psyqo::Fragments::ChainEntry *>(&curArena()[s_used]);
    auto *table = dstOt() + 1;
    span.frag = frag;
    span.nextLow = (unsigned)(table[z].head & 0xffffff);
    span.data = reinterpret_cast<uint32_t *>(frag + 1);
    span.node = reinterpret_cast<uint32_t *>(frag);
    span.max = maxWords;
    span.usedBefore = s_used;
    s_used += maxWords + 1;
    frag->head = span.nextLow;
    table[z].head = (uintptr_t)frag & 0xffffff;
    g_srChainPrims = g_srChainPrims + 1;
    return span;
}

void sr::chainSpanEnd(ChainSpan &span, unsigned usedWords) {
    if (!span.frag || usedWords > span.max) return;
    checkNode((unsigned)(span.data + usedWords - span.node - 1));
    *span.node = (uint32_t)(span.data + usedWords - span.node - 1) << 24 | span.nextLow;
    s_used = span.usedBefore + usedWords + 1;
    g_srChainWords = g_srChainWords + usedWords;
    span.frag = nullptr;
}

void sr::chainFastBegin(ChainFast &cf) {
    cf.arena = curArena();
    cf.ot = reinterpret_cast<uint32_t *>(dstOt() + 1);
    cf.used = s_used;
    cf.cap = s_curCap;
    cf.prims = 0;
    cf.words = 0;
}

void sr::chainFastEnd(const ChainFast &cf) {
    s_used = cf.used;
    /* limb_hot.S leaves out the rest of a limb when less than one packet (10 words) is left */
    if (cf.used + 10u > cf.cap) g_srChainOverflows = g_srChainOverflows + 1;
    g_srChainPrims = g_srChainPrims + cf.prims;
    g_srChainWords = g_srChainWords + cf.words;
}

uint32_t *sr::chainSubOtBegin(unsigned n) {
    if (n < 2 || s_used + n > s_curCap) {
        g_srChainOverflows = g_srChainOverflows + 1;
        return nullptr;
    }
    uint32_t *o = &curArena()[s_used];
    s_used += n;
    o[0] = 0xffffffu;
    for (unsigned i = 1; i < n; i++) o[i] = (uint32_t)((uintptr_t)&o[i - 1] & 0xffffff);
    return o;
}

void sr::chainSubOtEnd(uint32_t *sub, unsigned n, int z) {
    if (!sub || n < 2) return;
    if (z < 0) z = 0;
    if (z > (int)s_viewN - 1) z = (int)s_viewN - 1;
    auto *table = dstOt() + 1;
    sub[0] = table[z].head;                                     /* then whatever bucket z already held */
    table[z].head = (uint32_t)((uintptr_t)&sub[n - 1] & 0xffffff);
}

uint32_t sr::chainCrc() {
    uint32_t crc = 0xffffffffu;
    const uint32_t *ar = curArena();
    for (unsigned i = 0; i < s_used; i++) {
        uint32_t v = ar[i];
        for (int k = 0; k < 4; k++) {
            crc ^= (v >> (k * 8)) & 0xff;
            for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

#if SR_DEBUG_OVERLAY || SR_TEST
__attribute__((optimize("Os"))) uint32_t sr::chainCrcDraw() {
    static uint32_t tab[16];
    if (!tab[1])
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t c = i;
            for (int b = 0; b < 4; b++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
            tab[i] = c;
        }
    uint32_t crc = 0xffffffffu, a = (uintptr_t)&curOt()[kOtBuckets] & 0xffffffu;
    for (unsigned n = 0; n < 100000u && a != 0xffffffu; n++) {
        const uint32_t *pk = reinterpret_cast<const uint32_t *>(0x80000000u | a);
        const unsigned len = pk[0] >> 24;
        if (len && (pk[1] >> 24) != 0x02u)   /* not the screen fill: its y is the frame buffer's */
            for (unsigned i = 1; i <= len; i++) {
                uint32_t v = pk[i] ^ crc;
                for (int k = 0; k < 8; k++) v = (v >> 4) ^ tab[v & 15u];
                crc = v;
            }
        a = pk[0] & 0xffffffu;
    }
    return ~crc;
}
#endif

bool sr::chainBusy() { return dmaBusy() || !gpuReady(); }


#if SR_DEBUG_OVERLAY || SR_TEST
/* debug and test builds: walks a linked list as DMA2 sends it and reports the first packet whose GP0 commands do
 * not fill its length exactly (a short primitive leaves the GPU waiting for words after the list ends) */
static unsigned gp0Words(const uint32_t *w, unsigned avail) {
    const uint32_t c = w[0] >> 24;
    if (c >= 0x20 && c < 0x40) {
        const unsigned v = (c & 8) ? 4 : 3, t = (c & 4) ? 1 : 0, g = (c & 0x10) ? 1 : 0;
        return 1 + v * (1 + t) + (g ? v - 1 : 0);
    }
    if (c >= 0x40 && c < 0x60) {
        if (!(c & 8)) return (c & 0x10) ? 4 : 3;
        for (unsigned i = 3; i < avail; i++)
            if ((w[i] & 0xF000F000u) == 0x50005000u) return i + 1;
        return 0xFFFFu;
    }
    if (c >= 0x60 && c < 0x80) return 2 + ((c & 4) ? 1 : 0) + (((c >> 3) & 3) == 0 ? 1 : 0);
    if (c >= 0x80 && c < 0xA0) return 4;
    if (c >= 0xA0 && c < 0xC0) {
        if (avail < 3) return 0xFFFFu;
        const uint32_t wd = w[2] & 0xFFFF, ht = w[2] >> 16;
        return 3 + ((wd ? wd : 1024) * (ht ? ht : 512) + 1) / 2;
    }
    if (c >= 0xC0 && c < 0xE0) return 3;
    if (c == 0x02) return 3;
    return 1;
}
__attribute__((optimize("Os"))) void sr::chainValidate(const void *head) {
    uint32_t a = (uintptr_t)head & 0xFFFFFFu;
    for (unsigned n = 0; n < 200000u; n++) {
        if (a == 0xFFFFFFu) {
            printf("SRUSH chain check: %u packets, ends cleanly\n", n);
            return;
        }
        if (a >= 0x200000u || (a & 3)) {
            printf("SRUSH chain check: packet %u: bad address %06x\n", n, (unsigned)a);
            return;
        }
        const uint32_t *pk = reinterpret_cast<const uint32_t *>(0x80000000u | a);
        const unsigned len = pk[0] >> 24;
        const uint32_t *w = pk + 1;
        unsigned off = 0;
        while (off < len) {
            const unsigned k = gp0Words(w + off, len - off);
            if (off + k > len) {
                printf("SRUSH chain check: packet %u at %06x len %u: cmd %08x at word %u needs %u\n", n, (unsigned)a,
                       len, (unsigned)w[off], off, k);
                return;
            }
            off += k;
        }
        a = pk[0] & 0xFFFFFFu;
    }
    printf("SRUSH chain check: over 200000 packets (a loop?)\n");
}
#endif

extern psyqo::GPU *g_ps1GPU;

void sr::gpuUploadVram(const uint16_t *data, psyqo::Rect rect) {
    if (!g_ps1GPU) return;
    chainWait();
    g_ps1GPU->uploadToVRAM(data, rect);
}

/* 32 KiB texture pages from the disc in one CD command (sr_cdStream): half pages through the 32 KiB scratch */
namespace {
struct PageDst {
    const uint16_t *x, *y;
};
bool pageSink(void *user, uint8_t *data, uint32_t first, uint32_t sectors) {
    const PageDst &d = *static_cast<PageDst *>(user);
    const uint32_t page = first / 16u;
    if (d.x[page] == 0xFFFFu) return true;
    sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(data),
                      {.pos = {{.x = (int16_t)d.x[page], .y = (int16_t)(d.y[page] + (first % 16u) * 16u)}},
                       .size = {{.w = 64, .h = (int16_t)(sectors * 16u)}}});
    return true;
}
}  // namespace
bool sr::cdPagesToVram(uint32_t lba, uint32_t pages, uint8_t *scratch32k, const uint16_t *x, const uint16_t *y) {
    PageDst d = {x, y};
    return !pages || sr_cdStream(lba, pages * 16u, scratch32k, 16, pageSink, &d);
}

void sr::chainWait() {
    if (!chainBusy()) return;
    const uint16_t l0 = lines();
#if SR_DEBUG_OVERLAY || SR_TEST
    /* debug and test builds: a list the GPU never finishes is reported once (a hang otherwise shows nothing) */
    uint32_t spins = 0;
    while (dmaBusy() || !gpuReady()) {
        if (++spins == 4000000u) {
            printf("SRUSH GPU stall: MADR %08x CHCR %08x GPUSTAT %08x ra %p list %p..%p\n",
                   (unsigned)DMA_CTRL[DMA_GPU].MADR, (unsigned)DMA_CTRL[DMA_GPU].CHCR,
                   (unsigned)psyqo::Hardware::GPU::Ctrl, __builtin_return_address(0), curArena(), curArena() + s_curCap);
            chainValidate(&s_otBuf[0][kOtBuckets]);
            if (kChainBufs > 1) chainValidate(&s_otBuf[1][kOtBuckets]);
        }
    }
#else
    while (dmaBusy() || !gpuReady()) {
    }
#endif
    g_srChainWaits = g_srChainWaits + 1;
    (void)l0;
}

void sr::chainKickPending() {
#if SR_CORE && SR_MODEL_BENCH
    if (!s_hasPending) return;
    chainWait();
    const unsigned drawBuf = s_curBuf ^ 1u;
    psyqo::Hardware::GPU::Ctrl = 0x04000002;
    DMA_CTRL[DMA_GPU].MADR = (uintptr_t)&s_otBuf[drawBuf][kOtBuckets] & 0xffffff;
    psyqo::Kernel::dmaReleaseBarrier();
    DMA_CTRL[DMA_GPU].CHCR = 0x01000401;
    g_srChainLastWords = s_pendingUsed;
    s_hasPending = false;
#endif
}

void sr::chainDefer() {
#if SR_CORE && SR_MODEL_BENCH
    /* Wait for the previous frame's DMA2 (usually already finished during coreTick!) before flipping buffers. */
    chainWait();
    s_pendingUsed = s_used;
    s_hasPending = true;
    s_curBuf ^= 1u;
#else
    chainSubmit();
#endif
}

void sr::chainKickNow() {
    chainWait();
    psyqo::Hardware::GPU::Ctrl = 0x04000002;
    DMA_CTRL[DMA_GPU].MADR = (uintptr_t)&curOt()[kOtBuckets] & 0xffffff;
    psyqo::Kernel::dmaReleaseBarrier();
    DMA_CTRL[DMA_GPU].CHCR = 0x01000401;
    g_srChainLastWords = s_used;
}

void sr::chainSubmit() {
    /* the previous list is over before another can start (chainSubmit is synchronous, but a font.print or an
     * overlay rectangle may have used psyqo's DMA since) */
    chainWait();
    /* GP1(04h): DMA direction 2 = CPU -> GPU, linked list; then DMA channel 2 reads the list (psyqo's
     * GPU::scheduleChainedDMA sequence). */
    psyqo::Hardware::GPU::Ctrl = 0x04000002;
    DMA_CTRL[DMA_GPU].MADR = (uintptr_t)&curOt()[kOtBuckets] & 0xffffff;
    psyqo::Kernel::dmaReleaseBarrier();
    DMA_CTRL[DMA_GPU].CHCR = 0x01000401;
    g_srChainLastWords = s_used;
    while (dmaBusy()) {
    }
    while (!gpuReady()) {
    }
}

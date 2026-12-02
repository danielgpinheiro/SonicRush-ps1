/* P03 WP2: see gpu_chain.hh. */
#include "gpu_chain.hh"

#include <common/hardware/dma.h>
#include <psyqo/fragments.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/kernel.hh>

#include "platform/perf.hh"

namespace sr {
volatile uint32_t g_srChainWords, g_srChainPrims, g_srChainOverflows, g_srChainWaits, g_srChainLastWords;
}

namespace {

constexpr unsigned kArenaWords = 8 * 1024; /* 32 KiB of GP0 words a frame (~8,192 words; Leaf Storm peaks ~3,500) */

alignas(4) psyqo::Fragments::ChainEntry s_ot[sr::kOtBuckets + 1];
alignas(4) uint32_t s_arena[kArenaWords];
unsigned s_used;

inline bool gpuReady() { return (psyqo::Hardware::GPU::Ctrl & (1u << 26)) != 0; }
inline bool dmaBusy() { return (DMA_CTRL[DMA_GPU].CHCR & 0x01000000u) != 0; }

}  // namespace

void sr::chainBegin() {
    s_used = 0;
    g_srChainWords = 0;
    g_srChainPrims = 0;
    /* platform/ot.hh's clear: ot[0] ends; ot[i] links to the address of ot[i-1] */
    s_ot[0].setEndMarker();
    for (unsigned i = 1; i <= kOtBuckets; i++) s_ot[i].head = (uintptr_t)&s_ot[i - 1] & 0xffffff;
}

uint32_t *sr::chainPrim(unsigned words, int z) {
    if (z < 0) z = 0;
    if (z > (int)kOtBuckets - 1) z = (int)kOtBuckets - 1;
    if (words == 0) return nullptr;
    if (s_used + words + 1 > kArenaWords) {
        g_srChainOverflows = g_srChainOverflows + 1;
        return nullptr;
    }
    auto *frag = reinterpret_cast<psyqo::Fragments::ChainEntry *>(&s_arena[s_used]);
    s_used += words + 1;
    auto *table = s_ot + 1;
    frag->set(&table[z], words);
    table[z].head = (uintptr_t)frag & 0xffffff;
    g_srChainWords = g_srChainWords + words;
    g_srChainPrims = g_srChainPrims + 1;
    return reinterpret_cast<uint32_t *>(frag + 1);
}

sr::ChainSpan sr::chainSpanBegin(unsigned maxWords, int z) {
    if (z < 0) z = 0;
    if (z > (int)kOtBuckets - 1) z = (int)kOtBuckets - 1;
    ChainSpan span{};
    if (maxWords == 0 || maxWords > 255 || s_used + maxWords + 1 > kArenaWords) {
        g_srChainOverflows = g_srChainOverflows + 1;
        return span;
    }
    auto *frag = reinterpret_cast<psyqo::Fragments::ChainEntry *>(&s_arena[s_used]);
    auto *table = s_ot + 1;
    span.frag = frag;
    span.nextLow = (unsigned)(table[z].head & 0xffffff);
    span.data = reinterpret_cast<uint32_t *>(frag + 1);
    span.max = maxWords;
    span.usedBefore = s_used;
    s_used += maxWords + 1;
    frag->head = (1u << 24) | span.nextLow;
    table[z].head = (uintptr_t)frag & 0xffffff;
    g_srChainPrims = g_srChainPrims + 1;
    return span;
}

void sr::chainSpanEnd(ChainSpan &span, unsigned usedWords) {
    if (!span.frag || usedWords > span.max) return;
    auto *frag = static_cast<psyqo::Fragments::ChainEntry *>(span.frag);
    frag->head = ((uintptr_t)usedWords << 24) | span.nextLow;
    s_used = span.usedBefore + usedWords + 1;
    g_srChainWords = g_srChainWords + usedWords;
    span.frag = nullptr;
}

void sr::chainFastBegin(ChainFast &cf) {
    cf.arena = s_arena;
    cf.ot = reinterpret_cast<uint32_t *>(s_ot + 1);
    cf.used = s_used;
    cf.cap = kArenaWords;
    cf.prims = 0;
    cf.words = 0;
}

void sr::chainFastEnd(const ChainFast &cf) {
    s_used = cf.used;
    g_srChainPrims = g_srChainPrims + cf.prims;
    g_srChainWords = g_srChainWords + cf.words;
}

uint32_t sr::chainCrc() {
    uint32_t crc = 0xffffffffu;
    for (unsigned i = 0; i < s_used; i++) {
        uint32_t v = s_arena[i];
        for (int k = 0; k < 4; k++) {
            crc ^= (v >> (k * 8)) & 0xff;
            for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

bool sr::chainBusy() { return dmaBusy() || !gpuReady(); }

void sr::chainWait() {
    if (!chainBusy()) return;
    const uint16_t l0 = lines();
    while (dmaBusy() || !gpuReady()) {
    }
    g_srChainWaits = g_srChainWaits + 1;
    (void)l0;
}

void sr::chainSubmit() {
    /* the previous list is over before another can start (chainSubmit is synchronous, but a font.print or an
     * overlay rectangle may have used psyqo's DMA since) */
    chainWait();
    /* GP1(04h): DMA direction 2 = CPU -> GPU, linked list; then DMA channel 2 reads the list (psyqo's
     * GPU::scheduleChainedDMA sequence). */
    psyqo::Hardware::GPU::Ctrl = 0x04000002;
    DMA_CTRL[DMA_GPU].MADR = (uintptr_t)&s_ot[kOtBuckets] & 0xffffff;
    psyqo::Kernel::dmaReleaseBarrier();
    DMA_CTRL[DMA_GPU].CHCR = 0x01000401;
    g_srChainLastWords = s_used;
    while (dmaBusy()) {
    }
    while (!gpuReady()) {
    }
}

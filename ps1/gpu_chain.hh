/*
 * P03 WP2: the frame's GPU packet list, built in CPU memory and sent through DMA channel 2 as one linked list.
 *
 * - The whole command stream is assembled by chainPrim(n, z): n GP0 words are reserved and linked into the
 *   1,024-bucket ordering table at z. A packet holds kNodeWords words at the most (REG-179): DMA2 sends a whole node
 *   without looking at the GPU's queue of 16 words, so on a console a longer one loses words (psx-spx, "GP0 write FIFO").
 *   No emulator we use shows it. Bulk runs are cut into such nodes one after the other (ChainSpan).
 * - chainSubmit() starts DMA2 itself (GP1(04h) direction 2, MADR = the top OT node, CHCR = 0x01000401) and polls the
 *   DMA controller and GPUSTAT. Nothing is queued behind psyqo's own chaining: the frame's draws are over when
 *   chainSubmit() returns, so an immediate font.print / debug-overlay rectangle after it is ordered correctly.
 * - The ordering table clear is the workspace's fix for nugget's broken OrderingTableBase::clear (platform/ot.hh):
 *   every bucket links to the previous bucket's *address*, not to its head value.
 */
#pragma once

#include <stdint.h>

#include <psyqo/primitives/common.hh>

namespace sr {

/* psyqo's GPU::uploadToVRAM writes GP0 from the CPU and reprograms DMA2 without knowing this chain: one called while
 * the previous frame's deferred list (chainKickPending) is still on DMA2 cuts that list short and the GPU stops
 * (a timing race: DuckStation hung after cutscenes, PCSX-Redux finishes DMA at once). Every upload goes through here. */
void gpuUploadVram(const uint16_t *data, psyqo::Rect rect);
/* 32 KiB texture pages from the disc to (x[i], y[i]) in one CD command; x 0xFFFF: skip that page */
bool cdPagesToVram(uint32_t lba, uint32_t pages, uint8_t *scratch32k, const uint16_t *x, const uint16_t *y);
void chainValidate(const void *head);   /* debug/test builds: report a packet its commands do not fill */

constexpr unsigned kOtBuckets = 1024;
constexpr unsigned kNodeWords = 16;    /* the longest packet a console takes whole */

void chainBegin();                     /* reset the arena and clear the ordering table */
void chainSetExternalArena(uint32_t *buf0, uint32_t *buf1, unsigned words); /* boss 3D oversized OT arena */
void chainEnableBossDoubleBuf(uint32_t *buf1, unsigned words);
/* the built-in primitive buffers as scratch for a load inside a frame; chainBegin() before the next primitive */
uint8_t *chainBorrow(uint32_t bytes);
void chainEnableBigSingle(); /* the built-in pair as one single-buffered arena (cutscene scenes without heap room) */ /* reuse contiguous 52 KiB s_arenaBuf as buf0 + buf1 */
bool chainIsSingleBuf();               /* true when external arena shares 1 oversized 64 KiB buffer */
uint32_t *chainPrim(unsigned words, int z); /* n words to fill, linked into bucket z; null when the arena is full */

/* A run of prims in one piece of the arena, sent in the order written.  The writer opens a new node with cut() before a
 * command that would make the open one longer than kNodeWords; the headers count as words of the span. */
struct ChainSpan {
    void *frag;
    uint32_t *node;            /* the open node's header */
    unsigned nextLow;
    uint32_t *data;
    unsigned max, usedBefore;
    /* the last place in the open node where a command of n words still fits */
    uint32_t *last(unsigned n) const { return node + 1 + kNodeWords - n; }
    uint32_t *cut(uint32_t *p) {
        *node = (uint32_t)(p - node - 1) << 24 | ((uint32_t)(uintptr_t)p & 0xffffffu);
        node = p;
        return p + 1;
    }
};
ChainSpan chainSpanBegin(unsigned maxWords, int z);
void chainSpanEnd(ChainSpan &span, unsigned usedWords);

struct ChainFast {
    uint32_t *arena;
    uint32_t *ot;
    uint32_t used;
    uint32_t cap;
    uint32_t prims;
    uint32_t words;
};
void chainFastBegin(ChainFast &cf);
void chainFastEnd(const ChainFast &cf);

/* A sub-ordering table of n link-only nodes in this frame's arena, spliced into bucket z of the main one: the GPU
 * walks it from node n-1 down to node 0, then goes on with what bucket z held. nullptr when the arena is full. */
uint32_t *chainSubOtBegin(unsigned n);
void chainSubOtEnd(uint32_t *sub, unsigned n, int z);

uint32_t chainCrc();                   /* CRC-32 of the words queued since chainBegin (CHAINCRC builds) */
uint32_t chainCrcDraw();               /* debug builds: CRC-32 of the packets' words in drawing order, no link addresses */
void chainSubmit();                    /* DMA it and poll until the GPU took it */
void chainKickPending();               /* P11: kick previous frame's double-buffered OT onto DMA2 (non-blocking) */
void chainKickNow(); /* this list to the GPU at once, not waiting for it (the caller waits before the flip) */
void chainDefer();                     /* P11: mark current OT pending for next frame, swap, and wait for current DMA2 */
void chainWait();                      /* poll a previous chain out (the frame's GPU-tail measurement) */
bool chainBusy();

/* Battle Play's split screen (P17): each view is drawn in its own coordinates (0,0)..(319,111) into its own ordering
 * table, the bar, title card and pause menu over both into a small third one. One list in the end: view 0 (the frame's
 * own table), view 1, overlay. */
extern int g_srViewH;   /* lines of the view being drawn: 240, or 112 */
extern int g_srViewRow; /* DS screen row of the view's line 0: -24 (240 lines around the DS's 192), battle 0..80 */
constexpr unsigned kViewOtWords = 2 * (kOtBuckets + 1);
void chainViewsMemory(uint32_t *mem);   /* kViewOtWords words for view 1's tables; nullptr: no split screen */
void chainViewBegin(int view);          /* 0, 1: a view, 2: the overlay; the primitives go to its table */
void chainViewEnd(int y, int h);        /* the view's drawing area and offset: frame-buffer lines y .. y + h - 1 */
/* The packets [from, to) of this frame's arena, linked into buckets lo..hi of view 0's table, once more for the view
 * being drawn, every vertex moved by (dx, dy): POLY_FT4 / FT3 only, behind the originals of the same bucket; tint: their
 * new colour (0: unchanged); own: they are in the table of the view being drawn. false: no room, nothing drawn. */
bool chainReplay(uint32_t from, uint32_t to, int lo, int hi, int dx, int dy, uint32_t tint = 0, bool own = false);
uint32_t chainUsed();
uint32_t chainRoom();                   /* words left in this frame's list */
void chainViewsLink();                  /* after the overlay: one list */

extern volatile uint32_t g_srChainWords, g_srChainPrims, g_srChainOverflows, g_srChainWaits, g_srChainLastWords;

}  // namespace sr

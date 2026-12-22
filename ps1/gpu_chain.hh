/*
 * P03 WP2: the frame's GPU packet list, built in CPU memory and sent through DMA channel 2 as one linked list.
 *
 * - The whole command stream is assembled by chainPrim(n, z): n GP0 words are reserved and linked into the
 *   1,024-bucket ordering table at z. There is no fragment length limit: a list may hold any number of words up to the
 *   arena (64 KiB), so bulk tile / sprite runs are one packet instead of psyqo's 14-word fragments.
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
void chainValidate(const void *head);   /* debug/test builds: report a packet its commands do not fill */

constexpr unsigned kOtBuckets = 1024;

void chainBegin();                     /* reset the arena and clear the ordering table */
void chainSetExternalArena(uint32_t *buf0, uint32_t *buf1, unsigned words); /* boss 3D oversized OT arena */
void chainEnableBossDoubleBuf(uint32_t *buf1, unsigned words);
/* the built-in primitive buffers as scratch for a load inside a frame; chainBegin() before the next primitive */
uint8_t *chainBorrow(uint32_t bytes);
void chainEnableBigSingle(); /* the built-in pair as one single-buffered arena (cutscene scenes without heap room) */ /* reuse contiguous 52 KiB s_arenaBuf as buf0 + buf1 */
bool chainIsSingleBuf();               /* true when external arena shares 1 oversized 64 KiB buffer */
uint32_t *chainPrim(unsigned words, int z); /* n words to fill, linked into bucket z; null when the arena is full */

/* A run of prims linked as one fragment.  The PS1 DMA-chain length field is 8 bits, so a fragment holds at
 * most 255 words; callers rotate through several spans for a layer. */
struct ChainSpan {
    void *frag;
    unsigned nextLow;
    uint32_t *data;
    unsigned max, usedBefore;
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
void chainDefer();                     /* P11: mark current OT pending for next frame, swap, and wait for current DMA2 */
void chainWait();                      /* poll a previous chain out (the frame's GPU-tail measurement) */
bool chainBusy();

extern volatile uint32_t g_srChainWords, g_srChainPrims, g_srChainOverflows, g_srChainWaits, g_srChainLastWords;

}  // namespace sr

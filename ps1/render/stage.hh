/*
 * P05: the 2D stage renderer's data side. One RPAK stage pack (P04) is parsed in place, its VRAM uploads are
 * issued, and the layer/BG walks emit PS1 primitives into the P03 chain.
 *
 * The pack layouts are the converter's (`tools/ps1/rushconv/stage.py`, `bg.py`, `docs/ps1/p04-report.md`):
 *
 *   INFO  u8 stage, u8 zone, u8 act, u8 flags, u16 w, h, u16 nblocks, u16 nchars, u8 cols, rows, ...
 *   BLKS  u16[64] per 64x64 block: char id | h-flip 0x400 | v-flip 0x800
 *   SPR1  u16[16] per block: a 2x2 cell is a packed SPRT_16 when its bit is set
 *   LAYA/LAYB u16 w, u16 h, u16 block ids
 *   CHRE/CHRO 128 B isEmpty/isOpaque bitmaps over the 1024 chars, copied to scratchpad
 *   VRAM  u16[16] records {tag, x, y, w, h, bpp, kind, pad}; the tag names the upload section
 *   BGPT u32 backdrop, BGMP u16 w,h + screen entries (only while loading), BGPL 256 words (16 CLUT16 banks), BGCH 32 KiB 4bpp page
 */
#pragma once

#include <stdint.h>

#include "srbuild.h"

namespace sr {

struct StageSection {
    char tag[5];
    const uint8_t *data;
    uint32_t size;
};

struct StagePack {
    const uint8_t *image;
    uint32_t size;
    StageSection sections[32];
    unsigned count;
    /* INFO */
    unsigned stage, zone, act, flags;
    unsigned blocksW, blocksH, numBlocks, numChars;
    unsigned regionCols, regionRows;
    unsigned objects, rings, decor;
    unsigned widthPx, heightPx;
};

struct StageView {
    const StagePack *pack;
    int camX, camY;
    unsigned frame;
};

bool stageParse(StagePack &out, const uint8_t *image, uint32_t size);
bool stageUpload(StagePack &pack);
uint32_t stageBackdropBgr();
void stageZoneFxAttach(int zone, int act);
void stageZoneFxSync(const StagePack &pack);
/* second: the second view of a split-screen frame (palettes already synced, the first view's block cells kept) */
extern bool g_srStageHidden; /* the title card covers the act: its blocks are kept ready, nothing is drawn */
void stageDraw(const StagePack &pack, int camX, int camY, unsigned frame, bool second = false);
/* lend the block-cache page (768,0) to the UI backgrounds while the title card / results cover the stage */
void stageLendUiPage(bool lend);

/* section lookup (null when absent) */
const StageSection *stageSection(const StagePack &pack, const char *tag);

/* emitters shared by the C and asm block walkers (STAGE_ASM=1 links the asm one) */
unsigned stageBlockC(const StagePack &pack, unsigned blockId, int baseX, int baseY, uint32_t *out, unsigned maxWords);
#if SR_STAGE_ASM
extern "C" unsigned srStageBlockAsm(const void *blocks, const void *spr1, const void *empty, const void *opaque,
                                    unsigned blockId, int baseX, int baseY, uint32_t *out, unsigned maxWords);
#endif

/* private-but-shared: C fallback used by the asm for a flipped tile / edge case */
extern "C" unsigned srStageBlockFallback(const StagePack *pack, unsigned blockId, int baseX, int baseY,
                                         uint32_t *out, unsigned maxWords);

}  // namespace sr

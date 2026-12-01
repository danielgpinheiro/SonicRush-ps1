/*
 * P05: the BAC sprite bench (docs/ports/sonic-rush/execution/p05-2d-stage-renderer.md WP3).
 *
 * P04-A's BAC.PAK is one 4bpp page pool (BCPG, 32 KiB a page) plus small metadata sections.  The bench keeps
 * the first 64 images of eight common stage BACs (ring, spring, dash, box, goal ring), reads only the pages
 * those images name, uploads them to VRAM once and draws every image as a 4bpp 64h sprite.
 */
#pragma once

#include <stdint.h>

namespace psyqo {
class CDRomDevice;
class GPU;
}  // namespace psyqo

namespace sr {

bool bacStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd);
bool bacStartMem(const uint8_t *bcmh, uint32_t bcmhLen, const uint8_t *bcim, uint32_t bcimLen,
                 const uint8_t *bcpl, uint32_t bcplLen, const uint8_t *pgid, uint32_t pgidLen,
                 const uint8_t *bcpg, uint32_t bcpgLen);
bool bacReady();
void bacDraw(unsigned frame);

extern volatile uint32_t g_srBacPrims, g_srBacWords, g_srBacPages, g_srBacImages, g_srBacErr;

}  // namespace sr

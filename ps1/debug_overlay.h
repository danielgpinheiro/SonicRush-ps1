/*
 * Zero-VRAM debug overlay (plan D19, RSDKv5 / Sonic R design).
 * Compiled only for DEBUG_OVERLAY=1 builds; release images contain zero bytes of it
 * (make -C ps1 dist refuses an ELF carrying g_srDbgVisible).
 *
 * Shown from boot; L2 + R2 toggles it on the rising edge.
 * Displays FPS / RAM / VRAM / SPU using opaque GP0(60h) rectangles only (0 VRAM, 0 GPU state change).
 */
#ifndef SR_DEBUG_OVERLAY_H
#define SR_DEBUG_OVERLAY_H

#include "srbuild.h"

#if SR_DEBUG_OVERLAY
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void sr_dbgVramMark(int x, int y, int w, int h);
void sr_dbgVramReset(void);
void sr_dbgSpuSet(uint32_t bytes);
extern volatile uint32_t g_srDbgVisible;
extern volatile uint32_t g_srDbgLog;
extern const uint16_t g_srDbgBox[4];
#ifdef __cplusplus
}
namespace psyqo {
class GPU;
}
namespace sr {
void debugOverlayToggle();
void debugOverlayFrame(psyqo::GPU &gpu, unsigned parity);
}  // namespace sr
#endif
#define SR_DBG(call) call
#else
#define SR_DBG(call) ((void)0)
#endif

#endif

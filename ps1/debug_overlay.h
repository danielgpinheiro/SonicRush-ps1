/*
 * P03 WP4: the zero-VRAM debug overlay (plan D46, Mania's design). Compiled only for DEBUG_OVERLAY=1 builds; the
 * release image does not contain a byte of it (make dist refuses an EXE with g_srDbgVisible).
 *
 * L2 + R2 toggles it. The box is drawn with GP0(60h); the four lines use psyqo's system font (no page of our own).
 */
#pragma once
#include "srbuild.h"

#if SR_DEBUG_OVERLAY
#include <stdint.h>
namespace psyqo {
class GPU;
class FontBase;
}  // namespace psyqo
namespace sr {
void debugOverlayToggle();                                  /* L2 + R2 edge */
void debugOverlayFrame(psyqo::GPU &gpu, psyqo::FontBase &font); /* after the frame's chain: box + text */
}  // namespace sr
extern volatile uint32_t g_srDbgVisible;
#endif

/* P05/P09: PS1 BAC Sprite Atlas, Virtual Filesystem (LS_SPR.PAK), and 1:1 Dreamcast obj_draw / ui_draw backends. */
#pragma once
#include <stdint.h>

namespace sr {

/* Parse LS_SPR.PAK and upload 4bpp pages (SPPG) & BGR555 CLUTs (SPCL) to VRAM.
 * Returns the resident byte count (header + VFS0 + STBL end offset) to keep in RAM. */
uint32_t ps1SprUpload(const uint8_t *pak, uint32_t size);

/* Bind the permanent resident copy (bytes 0..resEnd of LS_SPR.PAK) for VFS0 + STBL lookups. */
bool ps1SprBind(const uint8_t *resBuf, uint32_t resEnd);

/* Draw all active Dreamcast objects, rings, ring sparkles, decorations, and boost trails at (camX, camY). */
void ps1ObjectsDraw(int32_t camX, int32_t camY);

/* Draw all sorted Dreamcast UI quads (HUD, Tension Gauge, Title Card, Pause, Results, Game Over, Navi). */
void ps1UiDraw();

}  // namespace sr

extern "C" {
int ps1_vfs_load(const char *path, uint8_t **out, uint32_t *size);
int ps1_vfs_owns(const void *p);
}

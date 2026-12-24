/* P05/P09: PS1 BAC Sprite Atlas, Virtual Filesystem (LS_SPR.PAK), and 1:1 Dreamcast obj_draw / ui_draw backends. */
#pragma once
#include <stdint.h>

namespace sr {

/* Parse LS_SPR.PAK and upload 4bpp pages (SPPG) & BGR555 CLUTs (SPCL) to VRAM.
 * Returns the resident byte count (header + VFS0 + STBL end offset) to keep in RAM. */
uint32_t ps1SprUpload(const uint8_t *pak, uint32_t size);

/* Bind the permanent resident copy (bytes 0..resEnd of LS_SPR.PAK) for VFS0 + STBL lookups. */
bool ps1SprBind(const uint8_t *resBuf, uint32_t resEnd);

/* Stream Z<N>SPR.PAK from CD: read resident VFS0+STBL into resDst (<= resCap),
 * stream SPPG (14x 32 KiB pages) and SPCL (CLUTs) to VRAM via scratch32k, and bind. */
bool ps1SprUploadFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resDst, uint32_t resCap,
                        uint8_t *scratch32k, uint32_t *outResEnd);

/* The navigator's faces and messages of a boss fight (tools/ps1/pack_navi.py) into `pages` free VRAM pages */
bool ps1NaviFromCd(int chara, int lang, const uint16_t *px, const uint16_t *py, unsigned pages, uint8_t *scratch32k);
void ps1NaviForget();

/* Draw all active Dreamcast objects, rings, ring sparkles, decorations, water surface, and boost trails. */
/* view: Battle Play's view 0 / 1 (what animates per picture runs in view 0), -1 the single screen */
void ps1ObjectsDraw(int32_t camX, int32_t camY, int view = -1);

/* Draw boss-arena rings, ring sparkles, and 3D FX projected through the active 3D boss camera. */
void ps1ObjectsDrawBoss();
/* The bosses' one-shot 3D BAC effects (objects_fx3d_spawn, obj_draw.c): g_boss_hooks.fx3d and .water_fx */
int ps1SprFx3dSpawn(void *, const char *bac, int32_t anim, int32_t x, int32_t y, int32_t z, uint32_t flags, int32_t scale);
void ps1SprFx3dWater(void *, int32_t x, int32_t y, int32_t z);
void ps1SprFx3dTick();
void ps1SprFx3dFree();

/* Draw a sprite image from the bound BAC pack (used by Extra Boss HUD, rings, and VS splash). */
void ps1SprDrawByName(const char *bacId, int imgIdx, int scrX, int scrY, int ox, int oy,
                      int32_t scaleXQ12, int32_t scaleYQ12, int otZ, bool hflip, bool semi, uint32_t bgr);

/* Draw a flat or semi-transparent screen-space tile (used by Extra Boss brightness fades). */
void ps1SprTileFlat(int otZ, int x, int y, int w, int h, uint32_t bgr, bool semi, unsigned abr = 0);
/* DS master brightness (-16..16) as a full-screen additive (white) / subtractive (black) tile in bucket otZ */
void ps1SprMasterBright(int otZ, int16_t br);

/* Draw all sorted Dreamcast UI quads (+ optional screen flash frames 0..16). */
void ps1UiDraw(int screenFlash = 0);
/* the same for the quads the last ui_draw_tr sorted (the Battle Play UI calls it itself); bright: the master brightness */
void ps1UiEmit(int screenFlash, bool bright = false);

}  // namespace sr

extern "C" {
int ps1_vfs_load(const char *path, uint8_t **out, uint32_t *size);
int ps1_vfs_owns(const void *p);
}

/* Title-card / results backgrounds (UIBG.BIN, ps1_spr.cpp): forget the loaded one (new stage), and the boss flag
 * that moves their page from the lent block-cache cells (768,0) to the free boss page (960,256). */
extern "C" void ps1UiBgForget(void);
extern "C" bool g_ps1UiBgBoss;

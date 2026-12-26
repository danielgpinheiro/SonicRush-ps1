/* P12: Integer Q12 PS1 GTE 3D Boss Camera, Model Runtime, Hurt-Blink CLUTs, and Extra Boss Renderer. */
#pragma once
#include <stdint.h>

namespace sr {

/* Load resident sections of B<N>.PAK (MDLH..B7BC) into resBuf and stream MTPG/MTPL into
 * boss VRAM pages ((832,0) + (320..960,256)) and CLUT rows 506..511 + 498 (+ universal hurt-blink
 * white & red-white CLUTs at row 511 x=288,304). */
bool bossPakAllocWork();
unsigned bossPakFreePages(uint16_t *x, uint16_t *y, unsigned max);
bool bossPakLoadFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resBuf, uint32_t resCap,
                       uint8_t *scratch32k, uint32_t *outResEnd);
void bossPakReset();

/* Update integer Q12 LookAt camera from BossCamera (boss_camera_ps1_get). Call once per frame before draws. */
void bossCamUpdate();

/* Query active boss 3D camera (row-vector view basis in Q12, eye in Q12 DS px, focal length H in PS1 px). */
const uint16_t *bossLights(); /* the lights the boss has set (boss_ps1_set_lights), else NULL */
void bossCamGet(int32_t viewRot[9], int32_t eyeFx[3], int *outH, int *outOfx, int *outOfy);

/* Project a 3D boss world point (Q12 DS px) to 320x240 PS1 screen coords + OT bucket (120..920) + perspective scale.
 * Returns true if in front of the camera. */
bool bossCamProject(int32_t wx, int32_t wy, int32_t wz, int *outSx, int *outSy, int *outOtz, int32_t *outScaleQ12);
/* Project a 24.8 boss-stage object/ring coordinate (automatically wrapping circular Boss 2/3/4 arenas). */
bool bossCamProject24_8(int32_t x24_8, int32_t y24_8, int32_t z24_8, int *outSx, int *outSy, int *outOtz, int32_t *outScaleQ12);

/* Map view-space Z (in DS pixels, positive in front of camera) to PS1 OT bucket (120..920). */
int bossDepthToOt(int32_t viewZDs, bool isSky);

/* Draw all 3D boss models (OP+PT+TR in one GTE pass since PS1 OT handles depth sorting). */
int bossPs1DrawAll();

/* The defeat's radial lines, between the arena and the HUD, and its white flashes over everything. */
void bossPs1DrawScreenFx();

/* Draw Extra Boss 3D frame + HUD/rings/trails (stage 26). */
void bossExPs1DrawAll();

/* Allocate transient boss-lifetime memory from PackArena (freed automatically on stage unload). */
void *bossPs1ArenaAlloc(uint32_t bytes);
void bossPakResetKeepWork();   /* bossPakReset without dropping the arena work block */

/* Helpers shared with Extra Boss (.bossexovl). */
const uint8_t *bossPakFindResidentSec(const char *tag, uint32_t *outSz);
bool bossPakTailAt(const char *tag, uint32_t *lba, uint32_t *sz);   /* where such a section is on the disc */
bool bossPakReadTailSec(const char *tag, uint8_t *dst, uint32_t cap, uint32_t *outSz);
void bossCamSetExplicit(const int32_t eye[3], const int32_t at[3], const int32_t up[3],
                        int32_t fovy, int offaxis, const int32_t fr[4], int32_t nearFx);

}  // namespace sr

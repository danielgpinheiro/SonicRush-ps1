/* P06: GTE .pm1 model renderer + 1:1 Dreamcast player animation/visibility/projection runtime. */
#pragma once
#include <stdint.h>

extern "C" {
struct DcPlayer;
}

namespace psyqo { class CDRomDevice; class GPU; }

namespace sr {

/* Generic P06 model API (used by model, z11m, boss1, bossf benchmarks). */
bool pm1Load(const uint8_t *image, uint32_t size);
bool pm1LoadResident(const uint8_t *resImage, uint32_t resSize, uint32_t totalFileSize);
void pm1SetVramBase(uint16_t pageX0, uint16_t pageY0, uint16_t pageCols, uint16_t clutY0);
void pm1Upload();
bool pm1UploadFromCd(uint32_t pakLba, uint8_t *scratch32k);
unsigned pm1Models();
void pm1Select(unsigned model);
void pm1DrawModel(unsigned model, unsigned frame, int screenX, int screenY, int z);
void pm1DrawModelEx(unsigned model, unsigned frame, int screenX, int screenY, int z,
                    int32_t yawSin, int32_t yawCos, int32_t rollSin, int32_t rollCos);
void pm1Draw(unsigned frame, int screenX, int screenY, int z);

/* 1:1 Dreamcast DcpModel player API (body + spin-ball + animtab + .dcv vis + all .dca anims). */
bool pm1PlayerAttach(DcPlayer *p);
void pm1PlayerSetAnim(DcPlayer *p, int32_t anim);
void pm1PlayerSetSpeed(int32_t speedShift4);
void pm1PlayerSetSlotSpeed(int32_t fx12);
void pm1PlayerStep(DcPlayer *p, int paused);
void pm1PlayerDraw(const DcPlayer *p, int32_t camX, int32_t camY);
void pm1PlayerDrawBoss(const DcPlayer *p);
void pm1GetPlayerDani(const uint8_t **out, uint32_t *outSz);
void pm1GetPlayerDvis(const uint8_t **out, uint32_t *outSz);
bool pm1LoadGmkFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resDst, uint32_t resCap,
                      uint8_t *scratch32k, uint32_t *outResEnd);
void pm1ClearGmk();
void pm1DrawObjectModels(const DcPlayer *p, int32_t camX, int32_t camY);

}  // namespace sr

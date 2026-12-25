/* P06: GTE .pm1 model renderer + 1:1 Dreamcast player animation/visibility/projection runtime. */
#pragma once
#include <stdint.h>

extern "C" {
struct DcPlayer;
}

namespace psyqo { class CDRomDevice; class GPU; }

namespace sr {

constexpr unsigned kVtxBytes = 12; /* MVTX: int16 x, y, z, uint16 palette index, uint8 u, v, 2 unused (limb_hot.S) */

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
bool pm1PlayerAttachSecond(DcPlayer *p); /* Battle Play: the second player, on the battle pack (pack_player.py --chara vs) */
void pm1PlayerSetAnim(DcPlayer *p, int32_t anim);
void pm1PlayerSetSpeed(int32_t speedShift4);
void pm1PlayerSetSlotSpeed(int32_t fx12);
void pm1PlayerStep(DcPlayer *p, int paused);
void pm1PlayerDraw(const DcPlayer *p, int32_t camX, int32_t camY);
struct Pm1Drawn {
    uint32_t from, to;
    int16_t sx, sy;
    int16_t dx, dy;   /* its second image (tint 0: none) */
    uint32_t tint;
};
/* the second images of the players drawn in this view, when they leave `keep` words of the list free: after all else */
void pm1PlayerImages(uint32_t keep);
Pm1Drawn pm1PlayerLast(); /* what the last pm1PlayerDraw queued */
/* the same model for a battle's second view, moved on the screen; false: draw it (it was cut by the first view's edge) */
bool pm1PlayerRepeat(const Pm1Drawn &d, int32_t camDx, int32_t camDy);
void pm1PlayerDrawBoss(const DcPlayer *p);
/* The colour of a model of diffuse / ambient d, a (DS 15-bit) under the stage's three lights, as a GP0 colour: the mean
 * over the normals that face the camera, against the usual stage lights (0x808080 there) */
uint32_t pm1LitTint(const uint16_t light[3], unsigned d, unsigned a);
constexpr unsigned kPlayerDiff = 22 * 0x421, kPlayerAmb = 9 * 0x421; /* the materials of son.dcm / blz.dcm */
/* Title-card close-up (DC StageTitleCardPlayer_Draw / dcp_model_titlecard_view) and the results model
 * (draw_results_model), each in its own sub-ordering table spliced into OT bucket `bucket`. */
void pm1PlayerDrawTitleCard(const DcPlayer *p, const int32_t eye[3], const int32_t at[3], int32_t mx, int32_t my,
                            int zoom, int32_t lightQ12, int bucket);
void pm1PlayerDrawResults(const int32_t pos[3], int32_t scaleQ12, uint16_t rotY, int32_t jnt, int32_t vis,
                          int32_t frameFx, int bucket);
void pm1GetPlayerDani(const uint8_t **out, uint32_t *outSz);
void pm1GetPlayerDvis(const uint8_t **out, uint32_t *outSz);
bool pm1LoadGmkFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resDst, uint32_t resCap,
                      uint8_t *scratch32k, uint32_t *outResEnd);
void pm1ClearGmk();
/* p2: Battle Play's other player; advance: false for the second view of the same frame */
void pm1DrawObjectModels(const DcPlayer *p, int32_t camX, int32_t camY, const DcPlayer *p2 = nullptr, bool advance = true);

/* P14: Front-end orthographic 3D menu models (MN3D.PAK: 0=son, 1=blz, sets 0/1/2). */
struct Pm1MenuDesc {
    int mdl, set, jidx, vidx;
    int32_t frameFx12;
    int loop, alpha, cull;
    int32_t l, r, b, t, n, f;       /* Q8 */
    int32_t eye[3], at[3];          /* Q8 */
    int32_t pos[3], scale[3];       /* Q8 */
    uint16_t rotY;
    uint16_t diff, amb, lcol;
    int16_t lvec[3];                /* Q12 */
    bool lit;                       /* one light: shaded by the normals */
    int32_t vpX, vpY, vpW, vpH;     /* PS1 320x240 viewport in Q8 */
    int otNear, otFar;              /* OT buckets [otNear..otFar], otNear < otFar */
};
bool pm1MenuAttach();
int pm1MenuAnimFrames(int set, int idx);
void pm1MenuDrawOrtho(const Pm1MenuDesc &d);

}  // namespace sr

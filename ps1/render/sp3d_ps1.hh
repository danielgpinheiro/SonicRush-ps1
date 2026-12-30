/* The Special Stage's 3D (sp3d_ps1.cpp) as sp_ps1.cpp calls it: plain integers, because special/sp_internal.h and
 * boss/boss_internal.h both define the DS math types. Matrices: 12 fx32, row vectors, as MtxFx43. */
#pragma once
#include <stdint.h>

namespace sr { struct ChainFast; }

struct Sp3dAnim {        /* one animation slot of a model at its frame */
    const void *res;     /* sp3d_anim_load's handle, or null */
    int idx, frame;
};

struct Sp3dSprite {      /* an image of the 2D tables: ac_spst_gmk */
    uint16_t tpage, u, v, w, h;
    int16_t ox, oy;
    uint16_t clut;
};

/* the stage's pack: resident sections from the heap, pages and CLUTs to VRAM; scratch: 32 KiB */
bool sp3d_load(uint32_t lba, uint32_t size, uint8_t *scratch);
void sp3d_unload();
void *sp3d_model_load(const char *file);
void *sp3d_anim_load(const char *file, int kind);
int sp3d_anim_frames(const void *anim, int idx);      /* -1: no such animation */
bool sp3d_joint_world(void *mdl, const Sp3dAnim &jnt, const int32_t base[12], int joint, int32_t out[12]);

/* one frame: the camera (world to view, H in pixels) and the brightness of everything in 3D, 0x80 = 1.0 */
void sp3d_begin(const int32_t view[12], int h, int tint);
void sp3d_pipe(void *mdl, const int32_t world[12]);
void sp3d_sky(void *mdl, const Sp3dAnim &mat, int scale);
void sp3d_model(void *mdl, const Sp3dAnim &jnt, const Sp3dAnim &vis, const Sp3dAnim &mat, const int32_t world[12],
                int light);
/* a quad of w x h image pixels in the world; facing: parallel to the screen, sx / sy its scale */
void sp3d_sprite(const Sp3dSprite &im, const int32_t world[12], bool facing, int32_t sx, int32_t sy, bool hflip, sr::ChainFast &cf);
/* the same with its place in view space already: v[9..11], and its two sides' unit vectors v[0..2], v[3..5] (not facing) */
void sp3d_sprite_view(const Sp3dSprite &im, const int32_t v[12], bool facing, int32_t sx, int32_t sy, bool hflip, sr::ChainFast &cf);

void *sp_heap_alloc(uint32_t n);
void *sp_heap_alloc_high(uint32_t n);
void sp_heap_free(void *p);
extern uint32_t g_sp3dFaces, g_sp3dSplit;

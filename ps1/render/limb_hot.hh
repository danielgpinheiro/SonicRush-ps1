#pragma once
#include <stdint.h>

struct SrLimbRec { int32_t sxy, sz; };

struct SrLimbDrawArgs {
    const uint8_t *verts; /* +0 */
    const uint8_t *faces; /* +4 */
    uint32_t nv;          /* +8 */
    uint32_t nf;          /* +12 */
    uint32_t pageHi;      /* +16 */
    uint32_t clutHi;      /* +20 */
    uint32_t cullMode;    /* +24: 0=none, 1=back(cull >=0), 2=front(cull <=0) */
    uint32_t *arena;      /* +28 */
    uint32_t *ot;         /* +32 */
    uint32_t used;        /* +36 (in/out) */
    uint32_t cap;         /* +40 */
    uint32_t prims;       /* +44 (in/out) */
    uint32_t words;       /* +48 (in/out) */
    uint32_t zShift;      /* +52: right-shift on sum-of-4 SZ (8 for zScale=3; 8+(zScale-3) for higher precision) */
    uint32_t tintRgb;     /* +56: 0x00BBGGRR modulation color (0x00808080 = neutral 1.0x) */
    uint32_t near;        /* +60: not 0 = a point of the limb may be behind the camera's plane */
    uint32_t codes;       /* +64 (out): the points' codes together (srLimbCodes); 0 = nothing was left out for its size or depth */
};

extern "C" {
void srLimbTransform(SrLimbRec *out, const void *verts, unsigned count);
void srLimbDraw(SrLimbDrawArgs *args);
void srLimbDrawMixed(SrLimbDrawArgs *args, const uint32_t *gtePal, uint32_t *lastPiPtr);
void srLimbFaces(SrLimbDrawArgs *args);
unsigned srLimbCodes(unsigned nv, uint8_t *code); /* after srLimbDraw, when its codes are not 0 */
int srFaceClip(const SrLimbRec *rec, const uint8_t *idx, unsigned n);
}

/* Can a limb with this matrix reach the camera's plane, or be too large for the GPU's limits? A point is at most 32767
 * from the model's origin; most models are far from both. */
static inline bool limbIsNear(const uint32_t g[8]) {
    auto mag = [](uint32_t v) { const int32_t s = (int16_t)v; return (uint32_t)(s < 0 ? -s : s); };
    const int32_t reach = (int32_t)((mag(g[3]) + mag(g[3] >> 16) + mag(g[4])) * 8u);
    return (int32_t)g[7] - reach < reach / 2 + 16;
}

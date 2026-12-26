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
    uint32_t left;        /* +64 (out): the faces left out for their size or depth: their numbers are in `list` */
    uint32_t window;      /* +68: srLimbDrawWin's GP0(E2h) word */
    uint32_t uv;          /* +72: srLimbDrawWin adds it to every point's texels */
    uint8_t list[64];     /* +76 (out): a limb has at most 64 faces */
};

/* a material ready to draw */
struct SrLimbLook {
    uint16_t page;    /* +0: pageHi >> 16 */
    uint8_t cull;     /* +2 */
    uint8_t kind;     /* +3: 0 = not made, or more than srLimbDraw does; 1 = as it is here; 2 = not drawn at all;
                       * 3 and up = its texture moves and repeats, moves[kind - 3]: srLimbDrawWin, the limbs that have the texels for it (kLimbTexels) */
    uint32_t clutHi;  /* +4 */
    uint32_t tint;    /* +8 */
};
struct SrLimbMove {
    uint32_t window;  /* +0: the GP0(E2h) word */
    uint16_t wrap;    /* +4: u and v size - 1 */
    uint16_t shift;   /* +6: how far the texture has moved, below the size */
};
constexpr uint8_t kLimbTexels = 4; /* limb flag (pack_boss.py LF_TEXELS): texels from the limb's first, whose place in the repeat is at +14 */

/* a boss model's limbs one after another (limb_hot.S srLimbRun) */
struct SrLimbRun {
    const uint8_t *le;     /* +0: the next limb (in/out), 16 bytes each */
    const uint8_t *end;    /* +4 */
    const uint8_t *ball;   /* +8: its ball (in/out), 8 bytes each */
    const uint32_t *gtePal; /* +12: the matrices, 32 bytes each */
    uint8_t *reach;        /* +16: a matrix's largest scale, 0 = not asked yet */
    const uint8_t *vis;    /* +20: the nodes shown, or null for the limbs' own */
    uint32_t lastPi;       /* +24: the matrix in the GTE (in/out) */
    const struct SrLimbLook *looks; /* +28: the model's materials */
    SrLimbDrawArgs *da;    /* +32 */
    const uint8_t *verts;  /* +36: the model's first point */
    const uint8_t *faces;  /* +40: the model's first face */
    uint32_t np;           /* +44 */
    int32_t camH, ofx, sideX, ofy, sideY;    /* +48 */
    int32_t planeL, planeR, planeU, planeD;  /* +68 */
    uint32_t split;        /* +84 (out): the limb before `le` has faces for nearFaces */
    uint8_t (*matReach)(const uint32_t *);   /* +88 */
    uint32_t nm;           /* +92 */
    void (*drawWin)(SrLimbDrawArgs *); /* +96: srLimbDrawWin, which is in the boss runtime */
    const struct SrLimbMove *moves;    /* +100: this picture's moving textures */
};
static_assert(sizeof(SrLimbRun) == 104 || sizeof(void *) != 4, "limb_hot.S srLimbRun reads these offsets");

/* a limb of a front-end figure (limb_hot.S srMenuLimb, pm1MenuDrawOrtho) */
struct SrMenuLimbArgs {
    const void *verts;     /* +0 */
    const void *faces;     /* +4 */
    uint32_t nv, nf;       /* +8 */
    uint32_t pageHi, clutHi; /* +16 */
    uint32_t cull;         /* +24: 0, 1 (front), 2 (back) | see-through << 25 */
    uint32_t *w, *wEnd;    /* +28: the list (w in/out) */
    uint32_t *otBase;      /* +36 */
    int32_t otRange;       /* +40 */
    uint32_t prims;        /* +44 (in/out) */
    int32_t ambient;       /* +48: below 0 = no light */
    uint32_t full;         /* +52 (out): the list has no room */
    const void *points;    /* +56: made already (16 bytes each), or null: srMenuLimb makes them, in the scratchpad */
};
static_assert(sizeof(SrMenuLimbArgs) == 60 || sizeof(void *) != 4, "limb_hot.S srMenuLimb reads these offsets");

extern "C" {
void srMenuLimb(SrMenuLimbArgs *args);
void srLimbTransform(SrLimbRec *out, const void *verts, unsigned count);
void srLimbDraw(SrLimbDrawArgs *args);
void srLimbDrawWin(SrLimbDrawArgs *args); /* each packet between args->window and its reset */
void srLimbRun(SrLimbRun *run);
void srLimbDrawMixed(SrLimbDrawArgs *args, const uint32_t *gtePal, uint32_t *lastPiPtr);
void srLimbFaces(SrLimbDrawArgs *args);
unsigned srLimbCodes(unsigned nv, uint8_t *code); /* after srLimbDraw, when it has left a face out */
int srFaceClip(const SrLimbRec *rec, const uint8_t *idx, unsigned n);
}

/* Can a limb with this matrix reach the camera's plane, or be too large for the GPU's limits? A point is at most 32767
 * from the model's origin; most models are far from both. */
static inline bool limbIsNear(const uint32_t g[8]) {
    auto mag = [](uint32_t v) { const int32_t s = (int16_t)v; return (uint32_t)(s < 0 ? -s : s); };
    const int32_t reach = (int32_t)((mag(g[3]) + mag(g[3] >> 16) + mag(g[4])) * 8u);
    return (int32_t)g[7] - reach < reach / 2 + 16;
}

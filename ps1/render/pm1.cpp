/* P06: GTE .pm1 model renderer + 1:1 Dreamcast DcpModel player runtime (scale, projection,
 * body/ball switching, full .dca joint animations, .dcv visibility animations, billboards). */
#pragma GCC optimize("O2")
#include "render/pm1.hh"
#include "srbuild.h"

#include <stdint.h>
#include <string.h>
#include <psyqo/gpu.hh>
#include <psyqo/gte-kernels.hh>
#include <psyqo/gte-registers.hh>
#include <psyqo/xprintf.h>
#include "debug_overlay.h"
#include "gpu_chain.hh"
#include "render/gte_mtx.hh"
#include "render/limb_hot.hh"
#if SR_CORE
#include "platform/cdread.hh"
#endif

#if SR_CORE
extern "C" {
#include "player/dcp_player.h"
#if SR_MODEL_BENCH
#include "objects/objects.h"
#include "boss/boss.h"
#endif
}
#if SR_MODEL_BENCH
#include "render/boss_ps1.hh"
#endif
#endif

extern psyqo::GPU *g_ps1GPU;

namespace {
using namespace sr;
constexpr uint32_t kPageBytes = 32768;
constexpr uint32_t kClutBytes = 32;
constexpr int kBenchH = 100;
/* Exact Dreamcast/DS stage 3D camera (model.c: STAGE_FOVY = 0x1555 = 30 deg,
 * dist = 96 * cot(30 deg) = 166.277 DS px, PM_SCALE = 0x34cc / 4096 = 3.299805,
 * so focal length H = 166 px and camera Z in model units = 166.277 / 3.299805 = 50.390). */
constexpr int kStageH = 166;
constexpr int kStageZMilli = 50390; /* 50.390 model units */
constexpr uint16_t kMfCullBack = 0x100u, kMfCullFront = 0x200u;

struct Section { char tag[4]; const uint8_t *data; uint32_t size; };
struct Header { uint8_t shift; uint16_t nj, np, nm, nt, nl, nv, nf; uint32_t fj, fp, fm, ft, fl, fv, ff; };

Section s_sec[16]; unsigned s_nsec;
Header s_h, s_models[8]; unsigned s_nmodels;
const uint8_t *s_img; uint32_t s_size;
unsigned s_frames, s_pals;
const uint8_t *s_pos;
uint16_t s_vramBaseX = 320, s_vramBaseY = 0, s_vramCols = 11, s_clutBaseY = 505;
uint16_t s_pageX[16], s_pageY[16];
int16_t s_pageMap[256];
uint16_t s_clutX[64], s_clutY[64];
int16_t s_clutMap[256];
unsigned s_npage, s_nclut;
int s_cx, s_cy, s_cz;
int s_zShift; /* right-shift applied to R & T in gteLoad to keep 16-bit SZ3 in range */
SrLimbRec s_rec[64];
uint16_t s_uv[64];
const uint8_t *s_anim, *s_animBase; unsigned s_animFrames, s_animNodes, s_animModel;
int32_t s_world[64][12], s_palette[64][12];
uint32_t s_gtePal[64][8];
uint8_t s_visBits[64];
bool s_useVisBits;

/* 2-level player pose & GTE palette cache: skips 36-joint quaternion/hierarchy walk when
 * (curRes, jntAnim, frameInt) is unchanged, and skips buildPalette + packGteMat when rootRot also matches. */
static int s_poseRes = -1, s_poseAnim = -1, s_poseFrame = -1;
static uint32_t s_poseSerial; /* the step whose blended pose s_world holds (0: not a blended pose) */
static uint32_t s_gteCacheRot = 0;
static bool s_gteCacheValid = false;
static int s_visCacheRes = -1, s_visCacheAnim = -1, s_visCacheFrame = -1;
static inline void invalidatePlayerCache() {
    s_poseRes = -1; s_poseAnim = -1; s_poseFrame = -1; s_poseSerial = 0;
    s_gteCacheValid = false;
    s_visCacheRes = -1; s_visCacheAnim = -1; s_visCacheFrame = -1;
}

/* 1:1 Dreamcast DcpModel player animation/visibility state */
struct PlayerAnimState {
    const uint8_t *atab; uint32_t atabSz;
    const uint8_t *dvis; uint32_t dvisSz;
    const uint8_t *dani; uint32_t daniSz;
    uint16_t nAnims;
    uint16_t nTab;
    int curRes;
    int jntAnim, visAnim;
    int32_t jntFrame, visFrame;
    int32_t speed, slotSpeed;
    uint8_t parts0, parts4;
    bool ok;
    /* DC dcp_model blend (disp_flags 0x400): the previous animation, frozen at its frame, mixed in by ratio */
    int blendAnim = -1;
    int32_t blendFrame = 0, ratio = 0x1000;
    /* Battle Play (P17): the player of this slot, its first model in the pack (0 Sonic, 4 Blaze) and its last step */
    const DcPlayer *who = nullptr;
    int mdlBase = 0;
    uint32_t serial = 0;
    bool compact = false; /* DANI flags bit 0: 8-byte channels */
};
/* one slot per player on screen: slot 0 is the only one outside Battle Play */
PlayerAnimState s_plv[2], *s_plp = &s_plv[0];
uint32_t s_plSerial;
#define s_pl (*s_plp)
inline void plFor(const DcPlayer *p) { s_plp = (p && p == s_plv[1].who) ? &s_plv[1] : &s_plv[0]; }
inline int plModel() { return s_plp->mdlBase + s_plp->curRes; }

inline __attribute__((always_inline)) uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline __attribute__((always_inline)) uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
const Section *sec(const char *t) {
    for (unsigned i = 0; i < s_nsec; i++)
        if (s_sec[i].tag[0] == t[0] && s_sec[i].tag[1] == t[1] && s_sec[i].tag[2] == t[2] && s_sec[i].tag[3] == t[3])
            return &s_sec[i];
    return nullptr;
}
inline uint32_t texpageAttr(unsigned p) { return (uint32_t)(s_pageX[p] / 64u) | (s_pageY[p] ? (1u << 4) : 0u); }
inline uint32_t clutAttr(unsigned p) { return ((uint32_t)s_clutY[p] << 6) | ((uint32_t)s_clutX[p] >> 4); }
inline __attribute__((always_inline)) int32_t qmul(int32_t a, int32_t b) { return (a * b) >> 12; }
inline __attribute__((always_inline)) int32_t qmul16(int32_t a, int32_t b) { return (a * b) >> 12; }

using namespace psyqo::GTE;
inline int32_t toVtxScale(int32_t q12, int effShift) {
    return effShift >= 12 ? (q12 << (effShift - 12)) : (q12 >> (12 - effShift));
}

inline void packGteMat(uint32_t dst[8], const int32_t *m, unsigned shift, int zShift, int32_t cz) {
    /* DS 3D (+X right, +Y up, +Z toward camera) -> PS1 GTE (+X right, +Y down, +Z into screen):
     * negate row 1 (Y) and row 2 (Z) — determinant +1 preserves CCW winding order. */
    const int effShift = (int)shift - zShift;
    const int16_t r11 = (int16_t)(m[0] >> zShift),  r12 = (int16_t)(m[1] >> zShift),  r13 = (int16_t)(m[2] >> zShift);
    const int16_t r21 = (int16_t)(-m[3] >> zShift), r22 = (int16_t)(-m[4] >> zShift), r23 = (int16_t)(-m[5] >> zShift);
    const int16_t r31 = (int16_t)(-m[6] >> zShift), r32 = (int16_t)(-m[7] >> zShift), r33 = (int16_t)(-m[8] >> zShift);
    dst[0] = (uint32_t)(uint16_t)r11 | ((uint32_t)(uint16_t)r12 << 16);
    dst[1] = (uint32_t)(uint16_t)r13 | ((uint32_t)(uint16_t)r21 << 16);
    dst[2] = (uint32_t)(uint16_t)r22 | ((uint32_t)(uint16_t)r23 << 16);
    dst[3] = (uint32_t)(uint16_t)r31 | ((uint32_t)(uint16_t)r32 << 16);
    dst[4] = (uint32_t)(uint16_t)r33;
    dst[5] = (uint32_t)toVtxScale(m[9], effShift);
    dst[6] = (uint32_t)(-toVtxScale(m[10], effShift));
    dst[7] = (uint32_t)(-toVtxScale(m[11], effShift) + cz);
}

inline __attribute__((always_inline)) void gteLoadFast(const uint32_t g[8]) {
    write<Register::R11R12>(g[0]);
    write<Register::R13R21>(g[1]);
    write<Register::R22R23>(g[2]);
    write<Register::R31R32>(g[3]);
    write<Register::R33>(g[4]);
    write<Register::TRX>(g[5]);
    write<Register::TRY>(g[6]);
    write<Register::TRZ>(g[7]);
}

bool loadHeader() {
    const Section *h = sec("MDLH");
    if (!h || h->size < 64) return false;
    s_nmodels = h->size / 64; if (s_nmodels > 8) s_nmodels = 8;
    for (unsigned i = 0; i < s_nmodels; i++) {
        const uint8_t *d = h->data + i * 64;
        Header &m = s_models[i];
        m.shift = d[20];
        m.nj = le16(d + 22); m.np = le16(d + 24); m.nm = le16(d + 26);
        m.nt = le16(d + 28); m.nl = le16(d + 30); m.nv = le16(d + 32); m.nf = le16(d + 34);
        m.fj = le32(d + 36); m.fp = le32(d + 40); m.fm = le32(d + 44); m.ft = le32(d + 48);
        m.fl = le32(d + 52); m.fv = le32(d + 56); m.ff = le32(d + 60);
    }
    s_h = s_models[0]; return s_nmodels != 0;
}

__attribute__((optimize("Os"))) void prepareMaps() {
    const Section *t = sec("MTEX");
    s_npage = s_nclut = 0;
    for (unsigned i = 0; i < 256; i++) { s_pageMap[i] = -1; s_clutMap[i] = -1; }
    if (!t) return;
    /* the battle pack (6 models) has 19 CLUTs and row 506 is the gimmicks': 20 in its row, x 0..319 */
    const unsigned perRow = (s_nmodels == 6 && sec("ATAB")) ? 20u : 16u;
    for (unsigned mi = 0; mi < s_nmodels; mi++) {
        const Header &mh = s_models[mi];
        for (unsigned i = 0; i < mh.nt; i++) {
            const uint8_t *e = t->data + (mh.ft + i) * 12;
            const unsigned page = e[0], pal = le16(e + 2);
            if (page < 256 && s_pageMap[page] < 0 && s_npage < 16) {
                unsigned k = s_npage++;
                s_pageMap[page] = (int16_t)k;
                unsigned col = k % s_vramCols;
                unsigned row = k / s_vramCols;
                s_pageX[k] = (uint16_t)(s_vramBaseX + col * 64u);
                s_pageY[k] = (uint16_t)(s_vramBaseY + row * 256u);
            }
            if (pal < 256 && s_clutMap[pal] < 0 && s_nclut < 64) {
                unsigned k = s_nclut++;
                s_clutMap[pal] = (int16_t)k;
                s_clutX[k] = (uint16_t)((k % perRow) * 16u);
                s_clutY[k] = (uint16_t)(s_clutBaseY + k / perRow);
            }
        }
    }
}

/* Exact integer Q14 (w, x, y, z) unit quaternion -> Q12 3x3 row matrix (1:1 with model.c quat_to_rows). */
inline void quatToRowsQ12(int32_t w, int32_t x, int32_t y, int32_t z, int32_t r[9]) {
    const int32_t xx = (x * x) >> 15;
    const int32_t yy = (y * y) >> 15;
    const int32_t zz = (z * z) >> 15;
    const int32_t xy = (x * y) >> 15;
    const int32_t xz = (x * z) >> 15;
    const int32_t yz = (y * z) >> 15;
    const int32_t wx = (w * x) >> 15;
    const int32_t wy = (w * y) >> 15;
    const int32_t wz = (w * z) >> 15;
    r[0] = 4096 - yy - zz; r[3] = xy - wz;        r[6] = xz + wy;
    r[1] = xy + wz;        r[4] = 4096 - xx - zz; r[7] = yz - wx;
    r[2] = xz - wy;        r[5] = yz + wx;        r[8] = 4096 - xx - yy;
}

/* Fast integer square root for unit-quaternion renormalization after odd-frame nlerp. */
inline uint32_t isqrt32(uint32_t n) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= r + bit) { n -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* Build s_palette from s_world (with optional row-vector root rotation R_root[9] in Q12). */
__attribute__((optimize("Os"))) void buildPalette(const int32_t *rootRot) {
    const Section *pal = sec("MPAL");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    for (unsigned p = 0; p < s_h.np && p < 64; p++) {
        const uint8_t *pe = pal->data + (s_h.fp + p) * 8;
        const unsigned kind = pe[0], joint = *(const uint16_t *)(pe + 2);
        int32_t *dst = s_palette[p];
        if (kind == 0 && joint < nj) {
            const int32_t *w = s_world[joint];
            if (rootRot) {
                /* Row-vector multiply W_final = W * R_root, then transpose 3x3 for GTE column-vector. */
                int32_t wf[12];
                sr::mtx43Mul(wf, w, w + 9, rootRot);
                dst[0] = wf[0]; dst[1] = wf[3]; dst[2] = wf[6];
                dst[3] = wf[1]; dst[4] = wf[4]; dst[5] = wf[7];
                dst[6] = wf[2]; dst[7] = wf[5]; dst[8] = wf[8];
                dst[9] = wf[9]; dst[10] = wf[10]; dst[11] = wf[11];
            } else {
                dst[0] = w[0]; dst[1] = w[3]; dst[2] = w[6];
                dst[3] = w[1]; dst[4] = w[4]; dst[5] = w[7];
                dst[6] = w[2]; dst[7] = w[5]; dst[8] = w[8];
                dst[9] = w[9]; dst[10] = w[10]; dst[11] = w[11];
            }
        } else if ((kind == 2 || kind == 3) && joint < s_h.np && joint < p) {
            /* DCM_PAL_BB / DCM_PAL_BBY (billboard: keep translation & axis lengths, face camera, model.c:795) */
            const int32_t *src = s_palette[joint];
            /* Column lengths of src (columns = original rows before transpose!) */
            int32_t l[3];
            for (int c = 0; c < 3; c++) {
                const int32_t a = src[c], b = src[3 + c], d = src[6 + c];
                l[c] = (int32_t)isqrt32((uint32_t)(a * a + b * b + d * d));
            }
            for (int k = 0; k < 9; k++) dst[k] = 0;
            dst[0] = l[0]; dst[4] = l[1]; dst[8] = l[2];
            if (kind == 3) {
                dst[1] = src[1]; dst[4] = src[4]; dst[7] = src[7];
            }
            dst[9] = src[9]; dst[10] = src[10]; dst[11] = src[11];
        } else {
            for (int k = 0; k < 12; k++) dst[k] = 0;
            dst[0] = dst[4] = dst[8] = 4096;
        }
    }
}

/* Propagate Si3d joint hierarchy from local (t, r, sc) in s_world (applying rootRot once on root joints). */
void propagateJoint(unsigned j, int parent, const int32_t t[3], const int32_t r[9], const int32_t sc[3],
                    int32_t acc[64][3], int32_t invAcc[64][3], bool one[64], unsigned nj, const int32_t *rootRot) {
    const bool unit = (sc[0] >= 4092 && sc[0] <= 4100 &&
                       sc[1] >= 4092 && sc[1] <= 4100 &&
                       sc[2] >= 4092 && sc[2] <= 4100);
    int32_t *w = s_world[j];
    if (parent >= 0 && (unsigned)parent < nj) {
        const int32_t *pw = s_world[parent];
        const bool pone = one[parent];
        if (pone && unit) {
            sr::mtx43Mul(w, r, t, pw);
            w[9] += pw[9]; w[10] += pw[10]; w[11] += pw[11];
            one[j] = true;
            return;
        }
        int32_t loc[12];
        for (int i = 0; i < 3; i++) {
            const int32_t fscale = pone ? sc[i] : qmul(sc[i], acc[parent][i]);
            loc[i * 3 + 0] = qmul16(r[i * 3 + 0], fscale);
            loc[i * 3 + 1] = qmul16(r[i * 3 + 1], fscale);
            loc[i * 3 + 2] = qmul16(r[i * 3 + 2], fscale);
            loc[9 + i] = pone ? t[i] : qmul(t[i], acc[parent][i]);
        }
        if (!pone) {
            for (int c = 0; c < 3; c++) {
                const int32_t inv = invAcc[parent][c];
                if (inv != 4096) {
                    loc[0 + c] = qmul(loc[0 + c], inv);
                    loc[3 + c] = qmul(loc[3 + c], inv);
                    loc[6 + c] = qmul(loc[6 + c], inv);
                    loc[9 + c] = qmul(loc[9 + c], inv);
                }
            }
        }
        for (int i = 0; i < 3; i++) {
            const int32_t l0 = loc[i * 3 + 0], l1 = loc[i * 3 + 1], l2 = loc[i * 3 + 2];
            w[i * 3 + 0] = (l0 * pw[0] + l1 * pw[3] + l2 * pw[6]) >> 12;
            w[i * 3 + 1] = (l0 * pw[1] + l1 * pw[4] + l2 * pw[7]) >> 12;
            w[i * 3 + 2] = (l0 * pw[2] + l1 * pw[5] + l2 * pw[8]) >> 12;
        }
        const int32_t lx = loc[9], ly = loc[10], lz = loc[11];
        w[9]  = pw[9]  + qmul(lx, pw[0]) + qmul(ly, pw[3]) + qmul(lz, pw[6]);
        w[10] = pw[10] + qmul(lx, pw[1]) + qmul(ly, pw[4]) + qmul(lz, pw[7]);
        w[11] = pw[11] + qmul(lx, pw[2]) + qmul(ly, pw[5]) + qmul(lz, pw[8]);
        one[j] = false;
        for (int c = 0; c < 3; c++) {
            const int32_t a = pone ? sc[c] : qmul(sc[c], acc[parent][c]);
            acc[j][c] = a;
            invAcc[j][c] = (a >= 4092 && a <= 4100) ? 4096 : (a ? ((4096 << 12) / a) : 4096);
        }
    } else {
        int32_t tmp[12];
        for (int i = 0; i < 3; i++) {
            if (unit) {
                tmp[i * 3 + 0] = r[i * 3 + 0]; tmp[i * 3 + 1] = r[i * 3 + 1]; tmp[i * 3 + 2] = r[i * 3 + 2];
            } else {
                tmp[i * 3 + 0] = qmul16(r[i * 3 + 0], sc[i]);
                tmp[i * 3 + 1] = qmul16(r[i * 3 + 1], sc[i]);
                tmp[i * 3 + 2] = qmul16(r[i * 3 + 2], sc[i]);
            }
            tmp[9 + i] = t[i];
            acc[j][i] = unit ? 4096 : sc[i];
            invAcc[j][i] = unit ? 4096 : (sc[i] ? ((4096 << 12) / sc[i]) : 4096);
        }
        if (rootRot) {
            for (int i = 0; i < 3; i++) {
                const int32_t a0 = tmp[i * 3 + 0], a1 = tmp[i * 3 + 1], a2 = tmp[i * 3 + 2];
                w[i * 3 + 0] = (a0 * rootRot[0] + a1 * rootRot[3] + a2 * rootRot[6]) >> 12;
                w[i * 3 + 1] = (a0 * rootRot[1] + a1 * rootRot[4] + a2 * rootRot[7]) >> 12;
                w[i * 3 + 2] = (a0 * rootRot[2] + a1 * rootRot[5] + a2 * rootRot[8]) >> 12;
            }
            const int32_t tx = tmp[9], ty = tmp[10], tz = tmp[11];
            w[9]  = (tx * rootRot[0] + ty * rootRot[3] + tz * rootRot[6]) >> 12;
            w[10] = (tx * rootRot[1] + ty * rootRot[4] + tz * rootRot[7]) >> 12;
            w[11] = (tx * rootRot[2] + ty * rootRot[5] + tz * rootRot[8]) >> 12;
        } else {
            for (int k = 0; k < 12; k++) w[k] = tmp[k];
        }
        one[j] = unit;
    }
}

/* Legacy single-anim evaluator (P06 benchmarks). */
void evalAnimation(unsigned frame) {
    const Section *mj = sec("MJNT");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    int32_t acc[64][3], invAcc[64][3]; bool one[64];
    const unsigned f = s_animFrames ? (frame % s_animFrames) : 0;
    const uint8_t *pool = s_anim ? (s_anim + s_animNodes * 16) : nullptr;
    for (unsigned j = 0; j < nj; j++) {
        const uint8_t *je = mj->data + (s_h.fj + j) * 64;
        const int32_t *je32 = reinterpret_cast<const int32_t *>(je);
        const int parent = *(const int16_t *)je;
        int32_t t[3], r[9], sc[3];
        unsigned tm = 0, rm = 0, sm = 0;
        uint32_t to = 0, ro = 0, so = 0;
        if (s_anim && j < s_animNodes) {
            const uint8_t *ch = s_anim + j * 16;
            tm = ch[0]; rm = ch[1]; sm = ch[2];
            to = le32(ch + 4); ro = le32(ch + 8); so = le32(ch + 12);
        }
        if (tm == 0) { t[0] = je32[1]; t[1] = je32[2]; t[2] = je32[3]; }
        else if (tm == 1) { t[0] = t[1] = t[2] = 0; }
        else {
            const uint8_t *p = pool + to + (tm == 3 ? f : 0) * 12;
            t[0] = (int32_t)le32(p); t[1] = (int32_t)le32(p + 4); t[2] = (int32_t)le32(p + 8);
        }
        if (sm == 0) { sc[0] = je32[13]; sc[1] = je32[14]; sc[2] = je32[15]; }
        else if (sm == 1) { sc[0] = sc[1] = sc[2] = 4096; }
        else {
            const uint8_t *p = pool + so + (sm == 3 ? f : 0) * 12;
            sc[0] = (int32_t)le32(p); sc[1] = (int32_t)le32(p + 4); sc[2] = (int32_t)le32(p + 8);
        }
        if (rm == 0) { for (int k = 0; k < 9; k++) r[k] = je32[4 + k]; }
        else if (rm == 1) { r[0] = r[4] = r[8] = 4096; r[1] = r[2] = r[3] = r[5] = r[6] = r[7] = 0; }
        else {
            const uint8_t *p = pool + ro + (rm == 3 ? f : 0) * 18;
            for (int k = 0; k < 9; k++) r[k] = (int16_t)le16(p + k * 2);
        }
        propagateJoint(j, parent, t, r, sc, acc, invAcc, one, nj, nullptr);
    }
    buildPalette(nullptr);
}

/* 1:1 Dreamcast DANI evaluator (all player anims, Q11 T, Q14 quat R, Q12 S, 60 Hz interpolation).
 * Evaluates local joint world matrices into s_world WITHOUT rootRot so s_world can be cached across frames. */
/* One animation's sampling position (DC dca_sample on the packed DANI: frame -> samples s0/s1 + lerp tQ12). */
struct DaniCursor {
    const uint8_t *chBase = nullptr, *pool = nullptr;
    unsigned aJoints = 0, s0 = 0, s1 = 0;
    int32_t tQ12 = 0;
    bool compact = false;
};

/* An animation that the pack does not hold (REG-069): said once, and the last one that was there goes on instead of the
 * bind pose, arms stretched out. The build checks that no pack leaves out what the game asks for (REG-068). */
volatile uint32_t g_srAnimMissing;
static int daniPresent(int animId) {
    static int16_t last;
    const auto there = [](int a) { return a >= 0 && (unsigned)a < s_pl.nAnims && le32(s_pl.dani + 4 + a * 4) != 0; };
    if (!s_pl.dani) return animId;
    if (there(animId)) return last = (int16_t)animId;
    if (!g_srAnimMissing) printf("SRUSH pm1: player animation %d is missing\n", animId);
    g_srAnimMissing = g_srAnimMissing + 1;
    return there(last) ? last : 0;
}

static DaniCursor daniCursor(int animId, int frameInt) {
    animId = daniPresent(animId);
    DaniCursor c;
    const uint8_t *chBase = nullptr;
    const uint8_t *pool = nullptr;
    unsigned aJoints = 0, s0 = 0, s1 = 0;
    int32_t tQ12 = 0;
    if (s_pl.dani && animId >= 0 && (unsigned)animId < s_pl.nAnims) {
        const uint32_t off = le32(s_pl.dani + 4 + animId * 4);
        if (off && off + 8 <= s_pl.daniSz) {
            const uint8_t *ah = s_pl.dani + off;
            const unsigned nf = le16(ah + 0);
            aJoints = le16(ah + 2);
            const unsigned stride = le16(ah + 4);
            const unsigned ns = le16(ah + 6);
            if (nf > 0 && ns > 0) {
                int f = frameInt;
                if (f < 0) f = 0;
                if ((unsigned)f >= nf) f = (int)nf - 1;
                if ((unsigned)f == nf - 1u || ns == 1u) {
                    s0 = s1 = ns - 1u;
                } else if (stride <= 1u) {
                    s0 = s1 = ((unsigned)f < ns) ? (unsigned)f : (ns - 1u);
                } else if (stride == 2u) {
                    s0 = (unsigned)(f >> 1);
                    if (s0 >= ns) s0 = ns - 1u;
                    if ((f & 1) && s0 + 1u < ns) { s1 = s0 + 1u; tQ12 = 2048; }
                    else s1 = s0;
                } else {
                    s0 = (unsigned)f / stride;
                    if (s0 >= ns - 1u) {
                        s0 = s1 = ns - 1u;
                    } else {
                        const unsigned f0 = s0 * stride;
                        const unsigned rem = (unsigned)f - f0;
                        if (rem != 0u) {
                            s1 = s0 + 1u;
                            const unsigned f1 = (s1 == ns - 1u) ? (nf - 1u) : (s1 * stride);
                            const unsigned span = (f1 > f0) ? (f1 - f0) : 1u;
                            if (rem >= span) {
                                s0 = s1;
                            } else {
                                tQ12 = (int32_t)((rem << 12) / span);
                            }
                        } else {
                            s1 = s0;
                        }
                    }
                }
                chBase = ah + 8;
                pool = chBase + aJoints * (s_pl.compact ? 8u : 16u);
            }
        }
    }
    c.chBase = chBase; c.pool = pool; c.aJoints = aJoints; c.s0 = s0; c.s1 = s1; c.tQ12 = tQ12;
    c.compact = s_pl.compact;
    return c;
}

/* Joint j's local transform at the cursor (bind pose where the animation has no channel). */
static void daniSampleJoint(const DaniCursor &cur, unsigned j, const int32_t *je32, int32_t t[3], int32_t r[9],
                            int32_t sc[3]) {
    const uint8_t *chBase = cur.chBase, *pool = cur.pool;
    const unsigned aJoints = cur.aJoints, s0 = cur.s0, s1 = cur.s1;
    const int32_t tQ12 = cur.tQ12;
    const bool interp = (tQ12 != 0);
        unsigned tm = 0, rm = 0, sm = 0, tShift = 1, sShift = 0;
    uint32_t to = 0, ro = 0, so = 0;
    if (chBase && j < aJoints && cur.compact) {
        const uint8_t *ch = chBase + j * 8;   /* pack_player.py pack_dani(compact): offsets in halfwords */
        tm = ch[0] & 3u; sm = (ch[0] >> 2) & 3u; rm = ch[0] >> 4;
        tShift = (unsigned)(ch[1] & 0x0Fu) + 1u;
        sShift = (unsigned)((ch[1] >> 4) & 0x0Fu);
        to = (uint32_t)le16(ch + 2) << 1; ro = (uint32_t)le16(ch + 4) << 1; so = (uint32_t)le16(ch + 6) << 1;
    } else if (chBase && j < aJoints) {
        const uint8_t *ch = chBase + j * 16;
        tm = ch[0]; rm = ch[1]; sm = ch[2];
        tShift = (unsigned)(ch[3] & 0x0Fu) + 1u;
        sShift = (unsigned)((ch[3] >> 4) & 0x0Fu);
        to = le32(ch + 4); ro = le32(ch + 8); so = le32(ch + 12);
    }
    /* Translation (adaptive Q(12-tShift) -> Q12) */
    if (tm == 0) { t[0] = je32[1]; t[1] = je32[2]; t[2] = je32[3]; }
    else if (tm == 1) { t[0] = t[1] = t[2] = 0; }
    else if (tm == 2 || !interp) {
        const int16_t *p = reinterpret_cast<const int16_t *>(pool + to + (tm == 3 ? s0 : 0) * 6);
        t[0] = (int32_t)p[0] << tShift;
        t[1] = (int32_t)p[1] << tShift;
        t[2] = (int32_t)p[2] << tShift;
    } else if (tQ12 == 2048) {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + to + s0 * 6);
        const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + to + s1 * 6);
        t[0] = ((int32_t)p0[0] + (int32_t)p1[0]) << (tShift - 1u);
        t[1] = ((int32_t)p0[1] + (int32_t)p1[1]) << (tShift - 1u);
        t[2] = ((int32_t)p0[2] + (int32_t)p1[2]) << (tShift - 1u);
    } else {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + to + s0 * 6);
        const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + to + s1 * 6);
        const int32_t a0 = (int32_t)p0[0] << tShift, b0 = (int32_t)p1[0] << tShift;
        const int32_t a1 = (int32_t)p0[1] << tShift, b1 = (int32_t)p1[1] << tShift;
        const int32_t a2 = (int32_t)p0[2] << tShift, b2 = (int32_t)p1[2] << tShift;
        t[0] = a0 + (int32_t)(((int64_t)(b0 - a0) * tQ12) >> 12);
        t[1] = a1 + (int32_t)(((int64_t)(b1 - a1) * tQ12) >> 12);
        t[2] = a2 + (int32_t)(((int64_t)(b2 - a2) * tQ12) >> 12);
    }
    /* Scale (adaptive Q(12-sShift) -> Q12) */
    if (sm == 0) { sc[0] = je32[13]; sc[1] = je32[14]; sc[2] = je32[15]; }
    else if (sm == 1) { sc[0] = sc[1] = sc[2] = 4096; }
    else if (sm == 2 || !interp) {
        const int16_t *p = reinterpret_cast<const int16_t *>(pool + so + (sm == 3 ? s0 : 0) * 6);
        sc[0] = (int32_t)p[0] << sShift;
        sc[1] = (int32_t)p[1] << sShift;
        sc[2] = (int32_t)p[2] << sShift;
    } else if (tQ12 == 2048) {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + so + s0 * 6);
        const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + so + s1 * 6);
        sc[0] = (((int32_t)p0[0] + (int32_t)p1[0]) << sShift) >> 1;
        sc[1] = (((int32_t)p0[1] + (int32_t)p1[1]) << sShift) >> 1;
        sc[2] = (((int32_t)p0[2] + (int32_t)p1[2]) << sShift) >> 1;
    } else {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + so + s0 * 6);
        const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + so + s1 * 6);
        const int32_t a0 = (int32_t)p0[0] << sShift, b0 = (int32_t)p1[0] << sShift;
        const int32_t a1 = (int32_t)p0[1] << sShift, b1 = (int32_t)p1[1] << sShift;
        const int32_t a2 = (int32_t)p0[2] << sShift, b2 = (int32_t)p1[2] << sShift;
        sc[0] = a0 + (int32_t)(((int64_t)(b0 - a0) * tQ12) >> 12);
        sc[1] = a1 + (int32_t)(((int64_t)(b1 - a1) * tQ12) >> 12);
        sc[2] = a2 + (int32_t)(((int64_t)(b2 - a2) * tQ12) >> 12);
    }
    /* Rotation (Q14 unit quaternion (w, x, y, z) -> Q12 3x3 rows) */
    if (rm == 0) { for (int k = 0; k < 9; k++) r[k] = je32[4 + k]; }
    else if (rm == 1) { r[0] = r[4] = r[8] = 4096; r[1] = r[2] = r[3] = r[5] = r[6] = r[7] = 0; }
    else if (rm == 2 || rm == 3) {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + ro + (rm == 3 ? s0 : 0) * 8);
        int32_t qw = p0[0], qx = p0[1], qy = p0[2], qz = p0[3];
        if (rm == 3 && interp) {
            const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + ro + s1 * 8);
            int32_t w1 = p1[0], x1 = p1[1], y1 = p1[2], z1 = p1[3];
            const int32_t dot = (qw * w1 + qx * x1 + qy * y1 + qz * z1) >> 14;
            if (dot < 0) { w1 = -w1; x1 = -x1; y1 = -y1; z1 = -z1; }
            if (tQ12 == 2048) {
                qw = (qw + w1) >> 1; qx = (qx + x1) >> 1; qy = (qy + y1) >> 1; qz = (qz + z1) >> 1;
            } else {
                qw += ((w1 - qw) * tQ12) >> 12;
                qx += ((x1 - qx) * tQ12) >> 12;
                qy += ((y1 - qy) * tQ12) >> 12;
                qz += ((z1 - qz) * tQ12) >> 12;
            }
            const int32_t l2q14 = (qw * qw + qx * qx + qy * qy + qz * qz) >> 14;
            if (l2q14 > 4096 && l2q14 < 16384) {
                const int32_t inv = (49152 - l2q14) >> 1;
                qw = (qw * inv) >> 14;
                qx = (qx * inv) >> 14;
                qy = (qy * inv) >> 14;
                qz = (qz * inv) >> 14;
            }
        }
        quatToRowsQ12(qw, qx, qy, qz, r);
    } else {
        const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + ro + (rm == 5 ? s0 : 0) * 18);
        if (rm == 5 && interp) {
            const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + ro + s1 * 18);
            if (tQ12 == 2048) {
                for (int k = 0; k < 9; k++) r[k] = ((int32_t)p0[k] + (int32_t)p1[k]) >> 1;
            } else {
                for (int k = 0; k < 9; k++) r[k] = (int32_t)p0[k] + ((((int32_t)p1[k] - (int32_t)p0[k]) * tQ12) >> 12);
            }
        } else {
            for (int k = 0; k < 9; k++) r[k] = p0[k];
        }
    }
}

static inline void normRowQ12(int32_t *v) {
    const int32_t a = v[0] >> 2, b = v[1] >> 2, c = v[2] >> 2;
    const uint32_t l = isqrt32((uint32_t)(a * a + b * b + c * c)) << 2;
    if (l == 0) return;
    v[0] = (int32_t)(((int64_t)v[0] << 12) / (int32_t)l);
    v[1] = (int32_t)(((int64_t)v[1] << 12) / (int32_t)l);
    v[2] = (int32_t)(((int64_t)v[2] << 12) / (int32_t)l);
}

/* Pose animId at frameInt into s_world; when blendAnim >= 0 every joint is first mixed with blendAnim at
 * blendFrame by ratioQ12 (DC dcp_model_step + blend_locals: old + (new - old) * ratio, rows 0 and 1 normalised,
 * row 2 = row 0 x row 1), joint by joint before propagation, so no second pose buffer is needed. */
void evalDaniLocalPose(int animId, int frameInt, int blendAnim = -1, int blendFrame = 0, int32_t ratioQ12 = 4096) {
    const Section *mj = sec("MJNT");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    int32_t acc[64][3], invAcc[64][3]; bool one[64];
    const DaniCursor cur = daniCursor(animId, frameInt);
    const bool blend = blendAnim >= 0 && ratioQ12 < 4096;
    const DaniCursor old = blend ? daniCursor(blendAnim, blendFrame) : DaniCursor{};
    for (unsigned j = 0; j < nj; j++) {
        const uint8_t *je = mj->data + (s_h.fj + j) * 64;
        const int32_t *je32 = reinterpret_cast<const int32_t *>(je);
        const int parent = *(const int16_t *)je;
        int32_t t[3], r[9], sc[3];
        daniSampleJoint(cur, j, je32, t, r, sc);
        if (blend) {
            int32_t ot[3], orr[9], os[3];
            daniSampleJoint(old, j, je32, ot, orr, os);
            for (int k = 0; k < 3; k++) {
                t[k] = ot[k] + (int32_t)(((int64_t)(t[k] - ot[k]) * ratioQ12) >> 12);
                sc[k] = os[k] + (int32_t)(((int64_t)(sc[k] - os[k]) * ratioQ12) >> 12);
            }
            for (int k = 0; k < 9; k++) r[k] = orr[k] + (int32_t)(((int64_t)(r[k] - orr[k]) * ratioQ12) >> 12);
            normRowQ12(&r[0]);
            normRowQ12(&r[3]);
            r[6] = (int32_t)(((int64_t)r[1] * r[5] - (int64_t)r[2] * r[4]) >> 12);
            r[7] = (int32_t)(((int64_t)r[2] * r[3] - (int64_t)r[0] * r[5]) >> 12);
            r[8] = (int32_t)(((int64_t)r[0] * r[4] - (int64_t)r[1] * r[3]) >> 12);
        }
        propagateJoint(j, parent, t, r, sc, acc, invAcc, one, nj, nullptr);
    }
}

/* The player's current pose, blended with the previous animation while a DC blend runs (no pose caching then). */
static inline bool plBlending() { return (s_pl.parts0 & 0x40) && s_pl.blendAnim >= 0; }
static void evalPlayerPose(int frameInt) {
    const bool blending = (s_pl.parts0 & 0x40) && s_pl.blendAnim >= 0;
    if (blending) evalDaniLocalPose(s_pl.jntAnim, frameInt, s_pl.blendAnim, s_pl.blendFrame >> 12, s_pl.ratio);
    else evalDaniLocalPose(s_pl.jntAnim, frameInt);
}

/* 1:1 Dreamcast dca_visibility() on raw son.dcv (DCA1 kind 2). */
void evalVisibility(int visAnim, int frameInt) {
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    memset(s_visBits, 1, nj);
    s_useVisBits = false;
    if (!s_pl.dvis || s_pl.dvisSz < 20 || visAnim < 0) return;
    const uint16_t nAnims = le16(s_pl.dvis + 12);
    const uint32_t ofsAnims = le32(s_pl.dvis + 16);
    if ((unsigned)visAnim >= nAnims || ofsAnims + (unsigned)(visAnim + 1) * 32 > s_pl.dvisSz) return;
    const uint8_t *a = s_pl.dvis + ofsAnims + visAnim * 32;
    const unsigned nf = le16(a + 16);
    const unsigned nn = le16(a + 18);
    const uint32_t ofsData = le32(a + 24);
    if (nf == 0 || nn == 0) return;
    int f = frameInt;
    if (f < 0) f = 0;
    if ((unsigned)f >= nf) f = (int)nf - 1;
    const unsigned cnt = nn < nj ? nn : nj;
    for (unsigned n = 0; n < cnt; n++) {
        const uint32_t bit = (uint32_t)f * nn + n;
        const uint32_t byteOff = ofsData + (bit >> 3);
        if (byteOff < s_pl.dvisSz) s_visBits[n] = (s_pl.dvis[byteOff] >> (bit & 7)) & 1u;
    }
    s_useVisBits = true;
}

/* Emit all visible limbs of currently selected model s_h using s_palette (or baked MPOS / cached s_gtePal). */
void emitCurrentModel(int screenX, int screenY, int hFocal, int zShift, int32_t cz, const int32_t *bakedM,
                      bool useCachedGtePal = false, uint32_t asmZShift = 8u, uint32_t *otOverride = nullptr,
                      int otBias = 0, uint32_t tint = 0x00808080u) {
    const Section *pal = sec("MPAL"), *lim = sec("MLIM"), *vtx = sec("MVTX"), *fac = sec("MFAC"),
                  *mat = sec("MMAT"), *tex = sec("MTEX");
    s_cx = screenX; s_cy = screenY; s_cz = cz; s_zShift = zShift;
    const unsigned np = s_h.np > 64 ? 64 : s_h.np;
    if (!useCachedGtePal) {
        for (unsigned p = 0; p < np; p++) {
            const int32_t *jm = bakedM ? (bakedM + (*(const uint16_t *)(pal->data + (s_h.fp + p) * 8 + 2)) * 12)
                                       : s_palette[p];
            packGteMat(s_gtePal[p], jm, s_h.shift, zShift, cz);
        }
    }
    write<Register::OFX>((uint32_t)(screenX + 160) << 16);
    write<Register::OFY>((uint32_t)(screenY + 120) << 16);
    write<Register::H>((uint32_t)hFocal);
#if SR_LIMB_ASM
    ChainFast cf;
    chainFastBegin(cf);
    SrLimbDrawArgs da;
    da.arena = cf.arena;
    /* otBias: the 3D boss player sits 6 buckets closer so large floor quads never Z-fight his feet (boss only:
     * it used to follow useCachedGtePal, which also moved the stage player on every pose-cache hit, RV-41).
     * otOverride: a sub-ordering table (title card / results close-up), indexed like the main one (160..860). */
    da.ot = otOverride ? otOverride : (cf.ot - otBias);
    da.used = cf.used;
    da.cap = cf.cap;
    da.prims = 0;
    da.words = 0;
    da.zShift = asmZShift;
    da.tintRgb = tint;
    da.near = 0;
    for (unsigned p = 0; p < np && !da.near; p++) da.near = limbIsNear(s_gtePal[p]);
#endif
    uint32_t lastPi = 0xffffffffu;
    const bool hidePlayerAlts = !s_useVisBits && (s_h.nj == 36 && s_h.np >= 18 && s_h.np <= 24);
    for (unsigned li = 0; li < s_h.nl; li++) {
        const uint8_t *le = lim->data + (s_h.fl + li) * 16;
        const unsigned vis = le[11];
        if (s_useVisBits) {
            if (vis < s_h.nj && !s_visBits[vis]) continue;
        } else {
            if (!le[12]) continue;
            if (hidePlayerAlts && ((vis >= 2 && vis <= 4) || (vis >= 6 && vis <= 8) || (vis >= 32 && vis <= 34)))
                continue;
        }
        const unsigned pi = *(const uint16_t *)le;
        const unsigned fv = *(const uint16_t *)(le + 2), nv = *(const uint16_t *)(le + 4);
        const unsigned ff = *(const uint16_t *)(le + 6), nf = *(const uint16_t *)(le + 8);
        const unsigned material = le[10];
        const bool mixedPal = (le[13] & 1u) != 0;
        const uint8_t *me = mat->data + (s_h.fm + material) * 28;
        const unsigned ti = *(const uint16_t *)me;
        const uint16_t mflags = *(const uint16_t *)(me + 2);
        if (ti >= s_h.nt) continue;
        const uint8_t *te = tex->data + (s_h.ft + ti) * 12;
        const int16_t page = s_pageMap[te[0]], cl = s_clutMap[*(const uint16_t *)(te + 2)];
        if (page < 0 || cl < 0) continue;
        const uint32_t pageHi = texpageAttr((unsigned)page) << 16;
        const uint32_t clutHi = clutAttr((unsigned)cl) << 16;
        const uint8_t *baseV = vtx->data + (s_h.fv + fv) * kVtxBytes;
        const unsigned countV = nv > 64 ? 64 : nv;
        const bool cullBack = (mflags & kMfCullBack) != 0;
        const bool cullFront = (mflags & kMfCullFront) != 0;
        const unsigned cullMode = (cullBack && !cullFront) ? 1u : ((cullFront && !cullBack) ? 2u : 0u);
        if (!mixedPal) {
            if (pi != lastPi && pi < np) {
                gteLoadFast(s_gtePal[pi]);
                lastPi = pi;
            }
#if SR_LIMB_ASM
            da.verts = baseV;
            da.faces = fac->data + (s_h.ff + ff) * 8;
            da.nv = countV;
            da.nf = nf;
            da.pageHi = pageHi;
            da.clutHi = clutHi;
            da.cullMode = cullMode;
            srLimbDraw(&da);
            continue;
#endif
        } else {
#if SR_LIMB_ASM
            da.verts = baseV;
            da.faces = fac->data + (s_h.ff + ff) * 8;
            da.nv = countV;
            da.nf = nf;
            da.pageHi = pageHi;
            da.clutHi = clutHi;
            da.cullMode = cullMode;
            srLimbDrawMixed(&da, &s_gtePal[0][0], &lastPi);
            continue;
#endif
        }
#if !SR_LIMB_ASM
        for (unsigned k = 0; k < countV; k++) {
            const uint8_t *vk = baseV + k * kVtxBytes;
            if (mixedPal) {
                const unsigned vpi = *(const uint16_t *)(vk + 6);
                if (vpi != lastPi && vpi < np) {
                    gteLoadFast(s_gtePal[vpi]);
                    lastPi = vpi;
                }
            }
            write<Register::VXY0>((uint32_t)le16(vk) | ((uint32_t)le16(vk + 2) << 16));
            write<Register::VZ0>(le16(vk + 4));
            asm volatile("nop\nnop" ::: "memory");
            Kernels::rtps();
            s_rec[k].sxy = (int32_t)readRaw<Register::SXY2>();
            s_rec[k].sz = (int32_t)(uint16_t)readRaw<Register::SZ3>();
            s_uv[k] = le16(vk + 8);
        }
        for (unsigned fi = 0; fi < nf; fi++) {
            const uint8_t *fe = fac->data + (s_h.ff + ff + fi) * 8;
            const unsigned n = fe[0] == 4 ? 4 : 3;
            const unsigned i0 = fe[4], i1 = fe[5], i2 = fe[6];
            if (s_rec[i0].sz < 16 || s_rec[i1].sz < 16 || s_rec[i2].sz < 16) continue;
            const int32_t sxy0 = s_rec[i0].sxy, sxy1 = s_rec[i1].sxy, sxy2 = s_rec[i2].sxy;
            const unsigned i3 = (n == 4) ? fe[7] : i2;
            if (n == 4 && s_rec[i3].sz < 16) continue;
            if (cullMode) {
                const int x0 = (int16_t)sxy0, y0 = sxy0 >> 16;
                const int x1 = (int16_t)sxy1, y1 = sxy1 >> 16;
                const int x2 = (int16_t)sxy2, y2 = sxy2 >> 16;
                const int cross1 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                bool cull = (cullMode == 1) ? (cross1 >= 0) : (cross1 <= 0);
                if (cull && n == 4) {
                    const int32_t sxy3 = s_rec[i3].sxy;
                    const int x3 = (int16_t)sxy3, y3 = sxy3 >> 16;
                    const int cross2 = (x3 - x1) * (y2 - y1) - (y3 - y1) * (x2 - x1);
                    cull = (cullMode == 1) ? (cross2 >= 0) : (cross2 <= 0);
                }
                if (cull) continue;
            }
            int dz = (s_rec[i0].sz + s_rec[i1].sz + s_rec[i2].sz + s_rec[i3].sz) >> 2;
            int b = 160 + (dz >> 6);
            if (b < 160) b = 160; else if (b > 860) b = 860;
            if (n == 4) {
                uint32_t *p = chainPrim(9, b);
                if (!p) break;
                p[0] = 0x2C808080u;
                p[1] = (uint32_t)sxy0;          p[2] = clutHi | s_uv[i0];
                p[3] = (uint32_t)sxy1;          p[4] = pageHi | s_uv[i1];
                p[5] = (uint32_t)sxy2;          p[6] = s_uv[i2];
                p[7] = (uint32_t)s_rec[i3].sxy; p[8] = s_uv[i3];
            } else {
                uint32_t *p = chainPrim(7, b);
                if (!p) break;
                p[0] = 0x24808080u;
                p[1] = (uint32_t)sxy0; p[2] = clutHi | s_uv[i0];
                p[3] = (uint32_t)sxy1; p[4] = pageHi | s_uv[i1];
                p[5] = (uint32_t)sxy2; p[6] = s_uv[i2];
            }
        }
#endif
    }
#if SR_LIMB_ASM
    cf.used = da.used;
    cf.prims = da.prims;
    cf.words = da.words;
    chainFastEnd(cf);
#endif
}

/* 3x3 row-vector Q12 matrix multiply: out = a * b. */
inline void mul3x3(int32_t out[9], const int32_t a[9], const int32_t b[9]) {
    int32_t r[9];
    for (int i = 0; i < 3; i++) {
        const int32_t a0 = a[i * 3 + 0], a1 = a[i * 3 + 1], a2 = a[i * 3 + 2];
        r[i * 3 + 0] = (a0 * b[0] + a1 * b[3] + a2 * b[6]) >> 12;
        r[i * 3 + 1] = (a0 * b[1] + a1 * b[4] + a2 * b[7]) >> 12;
        r[i * 3 + 2] = (a0 * b[2] + a1 * b[5] + a2 * b[8]) >> 12;
    }
    for (int k = 0; k < 9; k++) out[k] = r[k];
}

inline int32_t fxMul12(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b + 0x800) >> 12); }

void advanceAnimFrame(int32_t *frame, int32_t d, int nframes, uint8_t *flags) {
    const int32_t end = nframes << 12;
    if (d <= 0 || end <= 0) return;
    *frame += d;
    if (*frame >= end) {
        *flags |= 2;
        if (*flags & 4) *frame -= end;
        else *frame = end - 1;
        if (*frame >= end) *frame %= end;
    }
}

}  // namespace

namespace sr {

void pm1SetVramBase(uint16_t pageX0, uint16_t pageY0, uint16_t pageCols, uint16_t clutY0) {
    s_vramBaseX = pageX0; s_vramBaseY = pageY0; s_vramCols = pageCols ? pageCols : 1; s_clutBaseY = clutY0;
    if (s_nmodels) prepareMaps();
}

uint32_t s_pgOff, s_pgLen, s_plOff, s_plLen;

#if SR_CORE
/* Player_In's ModelPalette_ShiftColor (dcp_model_palette_shift): the player's CLUTs again with every colour moved by
 * (r, g, b), as GP0(A0h) packets ahead of the frame's drawing whenever the shift changes. Two slots as s_plv
 * (a battle is always Sonic against Blaze: never the same cells). */
constexpr unsigned kShiftCluts = 24;
uint16_t s_clutBase[kShiftCluts][16];   /* as uploaded (pm1UploadFromCd) */
uint32_t s_shiftNow[2];                 /* the shift in VRAM, r | g << 8 | b << 16 (s8 each) */

/* the CLUTs of a character's body and ball models: bit k = CLUT cell k */
uint32_t playerCluts(int mdlBase) {
    const Section *t = sec("MTEX");
    uint32_t set = 0;
    for (int m = mdlBase; t && m < mdlBase + 2 && m < (int)s_nmodels; m++)
        for (unsigned i = 0; i < s_models[m].nt; i++) {
            const int16_t k = s_clutMap[le16(t->data + (s_models[m].ft + i) * 12 + 2) & 0xff];
            if (k >= 0 && k < (int)kShiftCluts) set |= 1u << k;
        }
    return set;
}

inline uint16_t shiftColour(uint16_t c, int r, int g, int b) {
    if (c == 0) return 0; /* the transparent entry */
    r += c & 31; g += (c >> 5) & 31; b += (c >> 10) & 31;
    r = r < 0 ? 0 : r > 31 ? 31 : r;
    g = g < 0 ? 0 : g > 31 ? 31 : g;
    b = b < 0 ? 0 : b > 31 ? 31 : b;
    return (uint16_t)((c & 0x8000u) | (unsigned)b << 10 | (unsigned)g << 5 | (unsigned)r);
}

__attribute__((optimize("Os"))) void applyPaletteShift(const int sh[3]) {
    const unsigned slot = (unsigned)(s_plp - s_plv);
    const uint32_t want = (uint8_t)sh[0] | (uint32_t)(uint8_t)sh[1] << 8 | (uint32_t)(uint8_t)sh[2] << 16;
    if (want == s_shiftNow[slot]) return;
    const uint32_t set = playerCluts(s_pl.mdlBase);
    for (unsigned k = 0; k < kShiftCluts; k++) {
        if (!(set & (1u << k))) continue;
        uint32_t *p = chainPrim(12, 1014); /* behind everything: drawn (written) first */
        if (!p) return;                    /* arena full: again next frame */
        p[0] = 0xA0000000u;
        p[1] = (uint32_t)s_clutY[k] << 16 | s_clutX[k];
        p[2] = 1u << 16 | 16u;
        for (unsigned i = 0; i < 8; i++)
            p[3 + i] = shiftColour(s_clutBase[k][2 * i], sh[0], sh[1], sh[2]) |
                       (uint32_t)shiftColour(s_clutBase[k][2 * i + 1], sh[0], sh[1], sh[2]) << 16;
        p[11] = 0x01000000u; /* clear the texture / CLUT cache */
    }
    s_shiftNow[slot] = want;
}

/* dcp_model_lights: under water, else the stage's colours (lights.bin: only the boss acts differ from the usual ones) */
__attribute__((optimize("Os"))) uint32_t playerTint(const DcPlayer *p) {
    static const uint16_t water[3] = {0x7ef5, 0x4548, 0x2040};
    static const uint16_t boss[6][3] = {{0x7daa, 0x7daa, 0x7daa}, {0x73ff, 0x00c9, 0x1e19}, {0x7fff, 0x75ed, 0x2c39},
                                        {0x7fff, 0x08a6, 0x1064}, {0x7fff, 0x4e73, 0x4210}, {0x7fff, 0x2108, 0x0c64}};
    if (p->pf & 0x4000000) return pm1LitTint(water, kPlayerDiff, kPlayerAmb);
    const unsigned z = (unsigned)g_dcp_world.zone - 1u;
    if (g_dcp_world.act != 2 || z >= 6) return 0x00808080u;
    return pm1LitTint(boss[z], kPlayerDiff, kPlayerAmb);
}

void applyPlayerShift(const DcPlayer *p) {
    int sh[3] = {0, 0, 0};
    if (p) dcp_model_palette_shift(p, sh);
    applyPaletteShift(sh);
}
#endif

__attribute__((optimize("Os"))) bool pm1LoadCommon(const uint8_t *image, uint32_t resSize, uint32_t totalSize, bool requireTexturesInRam) {
    invalidatePlayerCache();
    s_img = image; s_size = resSize;
    s_pgOff = s_pgLen = s_plOff = s_plLen = 0;
    if (!image || resSize < 32 || totalSize < resSize || image[0] != 'R' || image[1] != 'P' || image[2] != 'A' || image[3] != 'K') return false;
    const unsigned n = le16(image + 6);
    if (n > 16 || le32(image + 8) != totalSize || 32 + n * 16 > resSize) return false;
    s_nsec = 0;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = image + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if ((off & 2047) || off > totalSize || len > totalSize - off) return false;
        if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && e[3] == 'G') { s_pgOff = off; s_pgLen = len; }
        if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && e[3] == 'L') { s_plOff = off; s_plLen = len; }
        if (off + len <= resSize) {
            for (int k = 0; k < 4; k++) s_sec[s_nsec].tag[k] = (char)e[k];
            s_sec[s_nsec].data = image + off; s_sec[s_nsec].size = len;
            s_nsec++;
        }
    }
    loadHeader();
    prepareMaps();
    const Section *pos = sec("MPOS");
    if (pos && pos->size >= 8) {
        s_frames = le16(pos->data); s_pals = le16(pos->data + 2); s_pos = pos->data + 8;
    } else {
        s_frames = 1; s_pals = 0; s_pos = nullptr;
    }
    const Section *an = sec("ANIM");
    if (an && an->size >= 8) {
        s_animModel = le16(an->data); s_animFrames = le16(an->data + 2); s_animNodes = le16(an->data + 4);
        s_animBase = an->data + 8;
        s_anim = s_animBase;
    } else {
        s_anim = s_animBase = nullptr; s_animFrames = s_animNodes = s_animModel = 0;
    }
    /* Optional 1:1 Dreamcast player sections (ATAB + DVIS + DANI) */
    memset(s_plv, 0, sizeof(s_plv));
    s_plp = &s_plv[0];
    s_pl.jntAnim = s_pl.visAnim = -1;
    s_pl.speed = 0x1000;
    s_pl.slotSpeed = 0x1000;
    const Section *at = sec("ATAB"), *dv = sec("DVIS"), *da = sec("DANI");
    if (at && dv && da && at->size >= 3u * 0x68u && da->size >= 8) {
        s_pl.atab = at->data; s_pl.atabSz = at->size;
        s_pl.nTab = 0x68u; /* DCP_ANIMTAB_N = 104 (animtab.bin has 4 x 104 = 416 B) */
        s_pl.dvis = dv->data; s_pl.dvisSz = dv->size;
        s_pl.dani = da->data; s_pl.daniSz = da->size;
        s_pl.nAnims = le16(da->data);
        s_pl.compact = (le16(da->data + 2) & 1u) != 0;
        s_pl.ok = true;
    }
    bool baseOk = sec("MDLH") && sec("MLIM") && sec("MVTX") && sec("MFAC");
    if (requireTexturesInRam) return baseOk && sec("MTPG") && sec("MTPL");
    return baseOk && s_pgLen >= kPageBytes && s_plLen >= kClutBytes;
}

bool pm1Load(const uint8_t *image, uint32_t size) { return pm1LoadCommon(image, size, size, true); }
__attribute__((optimize("Os"))) bool pm1LoadResident(const uint8_t *resImage, uint32_t resSize, uint32_t totalFileSize) {
    return pm1LoadCommon(resImage, resSize, totalFileSize, false);
}

unsigned pm1Models() { return s_nmodels; }
void pm1Select(unsigned model) {
    if (model < s_nmodels) s_h = s_models[model];
    s_anim = (s_animBase && model == s_animModel) ? s_animBase : nullptr;
}

void pm1Upload() {
    const Section *pg = sec("MTPG"), *pl = sec("MTPL");
    if (!pg || !pl) return;
    for (unsigned i = 0; i < 256; i++) {
        if (s_pageMap[i] < 0) continue;
        unsigned k = (unsigned)s_pageMap[i];
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(pg->data + i * kPageBytes),
                               {.pos = {{.x = (int16_t)s_pageX[k], .y = (int16_t)s_pageY[k]}},
                                .size = {{.w = 64, .h = 256}}});
        SR_DBG(sr_dbgVramMark((int)s_pageX[k], (int)s_pageY[k], 64, 256));
    }
    for (unsigned i = 0; i < 256; i++) {
        if (s_clutMap[i] < 0) continue;
        unsigned k = (unsigned)s_clutMap[i];
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(pl->data + i * kClutBytes),
                               {.pos = {{.x = (int16_t)s_clutX[k], .y = (int16_t)s_clutY[k]}},
                                .size = {{.w = 16, .h = 1}}});
        SR_DBG(sr_dbgVramMark((int)s_clutX[k], (int)s_clutY[k], 16, 1));
    }
}

__attribute__((optimize("Os"))) bool pm1UploadFromCd(uint32_t pakLba, uint8_t *scratch32k) {
#if SR_CORE
    if (!scratch32k || s_pgLen < kPageBytes || s_plLen < kClutBytes) return false;
    for (unsigned i = 0; i < 256;) { /* each run of wanted pages: one CD command */
        uint16_t px[8], py[8];
        unsigned n = 0;
        for (; n < 8 && i + n < 256 && s_pageMap[i + n] >= 0 && (i + n + 1u) * kPageBytes <= s_pgLen; n++) {
            const unsigned k = (unsigned)s_pageMap[i + n];
            px[n] = (uint16_t)s_pageX[k];
            py[n] = (uint16_t)s_pageY[k];
            SR_DBG(sr_dbgVramMark((int)px[n], (int)py[n], 64, 256));
        }
        if (n && !cdPagesToVram(pakLba + ((s_pgOff + i * kPageBytes) >> 11), n, scratch32k, px, py)) return false;
        i += n ? n : 1u;
    }
    const uint32_t plSectors = (s_plLen + 2047u) >> 11;
    if (plSectors == 0 || plSectors > 16) return false;
    if (!sr_cdReadBlocking(pakLba + (s_plOff >> 11), plSectors, scratch32k)) return false;
    for (unsigned i = 0; i < 256; i++) {
        if (s_clutMap[i] < 0) continue;
        if ((i + 1) * kClutBytes > s_plLen) continue;
        unsigned k = (unsigned)s_clutMap[i];
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k + i * kClutBytes),
                               {.pos = {{.x = (int16_t)s_clutX[k], .y = (int16_t)s_clutY[k]}},
                                .size = {{.w = 16, .h = 1}}});
        if (k < kShiftCluts) memcpy(s_clutBase[k], scratch32k + i * kClutBytes, kClutBytes);
        SR_DBG(sr_dbgVramMark((int)s_clutX[k], (int)s_clutY[k], 16, 1));
    }
    s_shiftNow[0] = s_shiftNow[1] = 0;
    return true;
#else
    (void)pakLba; (void)scratch32k;
    return false;
#endif
}

void pm1Draw(unsigned frame, int screenX, int screenY, int z) { pm1DrawModel(0, frame, screenX, screenY, z); }

void pm1DrawModel(unsigned model, unsigned frame, int screenX, int screenY, int z) {
    pm1DrawModelEx(model, frame, screenX, screenY, z, 0, 4096, 0, 4096);
}

void pm1DrawModelEx(unsigned model, unsigned frame, int screenX, int screenY, int z,
                    int32_t yawSin, int32_t yawCos, int32_t rollSin, int32_t rollCos) {
    invalidatePlayerCache();
    pm1Select(model);
    s_useVisBits = false;
    const int32_t *bakedM = nullptr;
    if (s_pos) {
        const unsigned f = s_frames ? (frame % s_frames) : 0;
        bakedM = reinterpret_cast<const int32_t *>(s_pos) + f * s_pals * 12;
    } else {
        evalAnimation(frame);
        if (yawSin != 0 || rollSin != 0) {
            const int32_t r00 = (rollCos * yawCos) >> 12;
            const int32_t r01 = -rollSin;
            const int32_t r02 = (rollCos * yawSin) >> 12;
            const int32_t r10 = (rollSin * yawCos) >> 12;
            const int32_t r11 = rollCos;
            const int32_t r12 = (rollSin * yawSin) >> 12;
            const int32_t r20 = -yawSin;
            const int32_t r21 = 0;
            const int32_t r22 = yawCos;
            for (unsigned p = 0; p < s_h.np && p < 64; p++) {
                int32_t *d = s_palette[p];
                for (int col = 0; col < 3; col++) {
                    const int32_t x = d[col], y = d[3 + col], zz = d[6 + col];
                    d[col]     = (r00 * x + r01 * y + r02 * zz) >> 12;
                    d[3 + col] = (r10 * x + r11 * y + r12 * zz) >> 12;
                    d[6 + col] = (r20 * x + r21 * y + r22 * zz) >> 12;
                }
                const int32_t tx = d[9], ty = d[10], tz = d[11];
                d[9]  = (r00 * tx + r01 * ty + r02 * tz) >> 12;
                d[10] = (r10 * tx + r11 * ty + r12 * tz) >> 12;
                d[11] = (r20 * tx + r21 * ty + r22 * tz) >> 12;
            }
        }
    }
    const int zShift = (s_h.shift > 9) ? (int)(s_h.shift - 9) : 0;
    const int32_t cz = z << (s_h.shift - zShift);
    emitCurrentModel(screenX, screenY, kBenchH, zShift, cz, bakedM);
}

/* =========================================================================
 * 1:1 Dreamcast DcpModel player runtime (dcp_model.c exact port in integer Q12)
 * ========================================================================= */
#if SR_CORE

static void hookAnim(void *, DcPlayer *p, s32 anim) { pm1PlayerSetAnim(p, anim); }
static void hookSpeed(void *, DcPlayer *p, s32 s) { plFor(p); pm1PlayerSetSpeed(s); }
static void hookModelSpeed(void *, DcPlayer *p, s32 fx) { plFor(p); s_pl.speed = fx; }

static void plReset(DcPlayer *p) {
    s_pl.who = p;
    s_pl.mdlBase = (s_pl.compact && s_nmodels >= 6 && p && p->chara) ? 4 : 0; /* the battle pack holds both characters */
    s_pl.curRes = 0;
    s_pl.jntAnim = s_pl.visAnim = -1;
    s_pl.jntFrame = s_pl.visFrame = 0;
    s_pl.parts0 = s_pl.parts4 = 0;
    s_pl.speed = 0x1000;
    s_pl.slotSpeed = 0x1000;
    s_pl.blendAnim = -1;
}

/* Battle Play: the second player's slot, on the same pack. After pm1PlayerAttach. */
bool pm1PlayerAttachSecond(DcPlayer *p) {
    if (!s_plv[0].ok || !p) return false;
    s_plv[1] = s_plv[0];
    s_plp = &s_plv[1];
    plReset(p);
    pm1PlayerSetAnim(p, p->anim);
    return true;
}

__attribute__((optimize("Os"))) bool pm1PlayerAttach(DcPlayer *p) {
    s_plv[1].who = nullptr;
    s_plp = &s_plv[0];
    if (!s_pl.ok) return false;
    invalidatePlayerCache();
    plReset(p);
    g_dcp_hooks.anim = hookAnim;
    g_dcp_hooks.anim_speed = hookSpeed;
    g_dcp_hooks.model_speed = hookModelSpeed;
    if (p) pm1PlayerSetAnim(p, p->anim);
    return true;
}

void pm1PlayerSetAnim(DcPlayer *p, int32_t anim) {
    plFor(p);
    if (!s_pl.ok || !p) return;
    s_pl.serial = ++s_plSerial;
    int32_t a = anim;
    if (p->chara != 0 && a >= 0x30) a = (int16_t)(a + p->chara * 0x1b);
    if (a < 0 || a >= (int32_t)s_pl.nTab) a = 0;
    const uint8_t *tabJnt = s_pl.atab;
    const uint8_t *tabRes = s_pl.atab + s_pl.nTab;
    const uint8_t *tabVis = s_pl.atab + 2u * s_pl.nTab;

    int res = tabRes[a];
    if (res > 1 || (unsigned)res >= s_nmodels) res = 0;
    if (res != s_pl.curRes) {
        s_pl.curRes = res;
        s_pl.visAnim = -1;
        s_pl.blendAnim = -1;
        p->disp_flags &= ~0x400;
    }
    /* DC dcp_model_set_anim: model+0x10C bit 0x40 <- the player's 0x400 blend request; the old animation keeps
     * its frame (frozen) and the ratio starts at 0 */
    if (p->disp_flags & 0x400) s_pl.parts0 |= 0x40;
    else s_pl.parts0 &= ~0x40u;
    if ((s_pl.parts0 & 0x40) && s_pl.jntAnim >= 0) {
        s_pl.parts0 &= ~0x80u;
        s_pl.blendAnim = s_pl.jntAnim;
        s_pl.blendFrame = s_pl.jntFrame;
        s_pl.ratio = 0;
    } else {
        s_pl.blendAnim = -1;
    }
    s_pl.jntAnim = tabJnt[a];
    s_pl.jntFrame = 0;
    s_pl.parts0 &= ~3u;
    if (tabVis[a] != 0) {
        s_pl.visAnim = tabVis[a];
        s_pl.visFrame = 0;
        s_pl.parts4 &= ~3u;
    }
    s_pl.speed = 0x1000;
}

void pm1PlayerSetSpeed(int32_t s) { s_pl.speed = (s << 12) >> 4; }
void pm1PlayerSetSlotSpeed(int32_t fx) { s_pl.slotSpeed = fx; }

void pm1PlayerStep(DcPlayer *p, int paused) {
    plFor(p);
    if (!s_pl.ok || !p) return;
    s_pl.serial = ++s_plSerial;
    if (s_pl.jntAnim < 0) pm1PlayerSetAnim(p, p->anim);
    uint16_t flags = p->disp_flags;
    const int32_t ts = g_dcp_world.timescale ? g_dcp_world.timescale : 0x100;
    const int frozen = (p->hitstop & 0xf) || paused;
    if (frozen) flags |= 0x10;
    s_pl.parts0 &= ~5u;
    s_pl.parts4 &= ~5u;
    if (flags & 4) { s_pl.parts0 |= 4; s_pl.parts4 |= 4; }
    flags &= ~8u;
    if (!(flags & 0x1000)) {
        const int32_t spd = (s_pl.speed * ts) >> 8;
        const int32_t bspd = (0x200 * ts) >> 8; /* blend speed: Player_InitState unk12C = 0x200 */
        s_pl.parts0 &= ~2u;
        s_pl.parts4 &= ~2u;
        if ((s_pl.parts0 & 0x40) && s_pl.blendAnim >= 0) {
            if (!(s_pl.parts0 & 0x80)) s_pl.ratio += bspd;
            if (0x1000 - s_pl.ratio <= 0) {
                s_pl.ratio = 0x1000;
                s_pl.parts0 &= ~0x40u;
                s_pl.parts0 |= 0x80u;
                s_pl.blendAnim = -1;
            }
        }
        const int32_t d = (flags & 0x10) ? 0 : fxMul12(spd, s_pl.slotSpeed);
        if (s_pl.jntAnim >= 0 && (unsigned)s_pl.jntAnim < s_pl.nAnims) {
            const uint32_t off = le32(s_pl.dani + 4 + s_pl.jntAnim * 4);
            if (off && off + 8 <= s_pl.daniSz) {
                const int nf = (int)le16(s_pl.dani + off);
                advanceAnimFrame(&s_pl.jntFrame, d, nf, &s_pl.parts0);
            }
        }
        if (s_pl.visAnim >= 0 && s_pl.dvis && s_pl.dvisSz >= 20) {
            const uint16_t nv = le16(s_pl.dvis + 12);
            const uint32_t ofs = le32(s_pl.dvis + 16);
            if ((unsigned)s_pl.visAnim < nv && ofs + (unsigned)(s_pl.visAnim + 1) * 32 <= s_pl.dvisSz) {
                const int nf = (int)le16(s_pl.dvis + ofs + s_pl.visAnim * 32 + 16);
                advanceAnimFrame(&s_pl.visFrame, d, nf, &s_pl.parts4);
            }
        }
    }
    if (s_pl.parts0 & 0x80) flags &= ~0x400u; /* blend finished */
    if (s_pl.parts0 & 2) {
        flags &= ~0x400u;
        flags |= 8u;
    }
    if (!frozen) p->disp_flags = flags;
}

/* s_world holds slot s_pl's pose at frameInt (a blended one only for the same step: the other view of a split screen) */
static inline bool plPoseCached(int frameInt) {
    if (s_poseRes != plModel() || s_poseAnim != s_pl.jntAnim || s_poseFrame != frameInt) return false;
    return plBlending() ? s_poseSerial == s_pl.serial : s_poseSerial == 0;
}
static void plPose(int frameInt) {
    evalPlayerPose(frameInt);
    s_poseRes = plModel();
    s_poseAnim = s_pl.jntAnim;
    s_poseFrame = frameInt;
    s_poseSerial = plBlending() ? s_pl.serial : 0;
}
static void plVisibility() {
    const int visFrameInt = s_pl.visFrame >> 12;
    if (s_visCacheRes == plModel() && s_visCacheAnim == s_pl.visAnim && s_visCacheFrame == visFrameInt) return;
    if (s_pl.curRes == 0 && s_pl.visAnim >= 0) evalVisibility(s_pl.visAnim, visFrameInt);
    else { memset(s_visBits, 1, s_h.nj > 64 ? 64 : s_h.nj); s_useVisBits = true; }
    s_visCacheRes = plModel();
    s_visCacheAnim = s_pl.visAnim;
    s_visCacheFrame = visFrameInt;
}

__attribute__((optimize("Os"))) uint32_t pm1LitTint(const uint16_t light[3], unsigned d, unsigned a) {
    static const uint8_t lambert[3] = {54, 158, 55}; /* Q8: mean of max(0, -N.L) for the vectors of Stage_Create */
    uint32_t out = 0;
    for (unsigned s = 0; s < 15; s += 5) {
        uint32_t v = 0;
        for (unsigned i = 0; i < 3; i++) v += (light[i] >> s & 31u) * (lambert[i] * (d >> s & 31u) + 256u * (a >> s & 31u));
        v /= 1658u;
        if (v > 112u) v = 112u + (v - 112u) * 5u / 9u; /* the DS clips each normal's colour */
        out |= (v > 148u ? 148u : v) << (s / 5 * 8);
    }
    return out;
}

/* Where pm1PlayerDraw's last packets are: a battle's second view repeats them (pm1PlayerRepeat). */
static Pm1Drawn s_lastDraw;
Pm1Drawn pm1PlayerLast() { return s_lastDraw; }
/* The second image of a fast player (REG-056) is one more model, up to 3,000 words: it waits here until the rest of the
 * picture is in the list, and is left out when it does not fit (REG-029: it took the place of the ground and the HUD). */
static struct Image { uint32_t from, to, tint; int16_t dx, dy; bool own; } s_image[2];
static unsigned s_images;
#if SR_DEBUG_OVERLAY || SR_TEST
volatile uint32_t g_srImages, g_srImagesLeftOut;
#define IMAGE_COUNT(v) (v = v + 1)
#else
#define IMAGE_COUNT(v) ((void)0)
#endif
__attribute__((optimize("Os"))) void pm1PlayerImages(uint32_t keep) {
    for (unsigned i = 0; i < s_images; i++) {
        const Image &m = s_image[i];
        if (chainRoom() >= m.to - m.from + keep) {
            chainReplay(m.from, m.to, 160, 860, m.dx, m.dy, m.tint, m.own);
            IMAGE_COUNT(g_srImages);
        } else IMAGE_COUNT(g_srImagesLeftOut);
    }
    s_images = 0;
}
bool pm1PlayerRepeat(const Pm1Drawn &d, int32_t camDx, int32_t camDy) {
    /* whole packets off the screen were dropped: only a model that was well inside it can be repeated */
    constexpr int kR = 64;
    const int x = d.sx + 160, y = d.sy + 120;
    if (d.to <= d.from || x < kR || x > 319 - kR || y < kR || y > 239 - kR) return false;
    if (!chainReplay(d.from, d.to, 160, 860, (int)camDx, (int)camDy)) return false;
    if (d.tint && s_images < 2)
        s_image[s_images++] = {d.from, d.to, d.tint, (int16_t)(d.dx + camDx), (int16_t)(d.dy + camDy), false};
    return true;
}

/* s_palette at (sx, sy) from the middle of a 240-line view and z px towards the camera, which looks from the view's middle */
__attribute__((noinline, optimize("Os"))) static void emitInDepth(int sx, int sy, int z, int zShift, int32_t cz,
                                                                    uint32_t tint) {
    constexpr int32_t kPx = 1241; /* 1 px in model units, Q12 (4096 / 0x34cc) */
    const int effShift = (int)s_h.shift - zShift, midY = g_srViewH / 2;
    const int32_t at[3] = {toVtxScale(sx * kPx, effShift), toVtxScale((sy + 120 - midY) * kPx, effShift),
                           -toVtxScale(z * kPx, effShift)};
    if (cz + at[2] < cz / 6) return; /* at the camera */
    const unsigned np = s_h.np > 64 ? 64 : s_h.np;
    for (unsigned i = 0; i < np; i++) {
        packGteMat(s_gtePal[i], s_palette[i], s_h.shift, zShift, cz);
        for (int k = 0; k < 3; k++) s_gtePal[i][5 + k] += (uint32_t)at[k];
    }
    s_gteCacheValid = false;
    emitCurrentModel(0, midY - 120, kStageH, zShift, cz + at[2], nullptr, true, 0, nullptr, 0, tint);
}

void pm1PlayerDraw(const DcPlayer *p, int32_t camX, int32_t camY) {
    s_lastDraw = {};
    plFor(p);
    if (!s_pl.ok || !p || (p->disp_flags & 0x20)) return;
    pm1Select((unsigned)plModel());

    /* Exact dcp_model_matrix() rotation order (row-vector):
     * R = RotY((disp_flags & 1) ? 0xC000 : 0x4000) * RotX(-rot2<<8) * RotY(-rot3<<8) * RotZ(-(angle+grav_rot)<<8) */
    const u16 aY0 = (p->disp_flags & 1) ? 0xC000u : 0x4000u;
    int32_t r[9], t[9];
    {
        const int32_t s = dcp_sin(aY0), c = dcp_cos(aY0);
        r[0] = c; r[1] = 0; r[2] = -s;
        r[3] = 0; r[4] = 4096; r[5] = 0;
        r[6] = s; r[7] = 0; r[8] = c;
    }
    if (p->rot2 != 0) {
        const u16 aX = (u16)(-(int32_t)(p->rot2) << 8);
        const int32_t s = dcp_sin(aX), c = dcp_cos(aX);
        t[0] = 4096; t[1] = 0; t[2] = 0;
        t[3] = 0;    t[4] = c; t[5] = s;
        t[6] = 0;    t[7] = -s; t[8] = c;
        mul3x3(r, r, t);
    }
    if (p->rot3 != 0) {
        const u16 aY = (u16)(-(int32_t)(p->rot3) << 8);
        const int32_t s = dcp_sin(aY), c = dcp_cos(aY);
        t[0] = c; t[1] = 0; t[2] = -s;
        t[3] = 0; t[4] = 4096; t[5] = 0;
        t[6] = s; t[7] = 0; t[8] = c;
        mul3x3(r, r, t);
    }
    const uint8_t rz = (uint8_t)(p->angle + p->grav_rot);
    if (rz != 0) {
        const u16 aZ = (u16)(-(int32_t)rz << 8);
        const int32_t s = dcp_sin(aZ), c = dcp_cos(aZ);
        t[0] = c;  t[1] = s; t[2] = 0;
        t[3] = -s; t[4] = c; t[5] = 0;
        t[6] = 0;  t[7] = 0; t[8] = 4096;
        mul3x3(r, r, t);
    }

    /* 2-level player pose & GTE matrix cache + visibility cache. */
    const int frameInt = s_pl.jntFrame >> 12;
    const uint32_t rotKey = ((uint32_t)(p->disp_flags & 1u) << 24) |
                            ((uint32_t)(uint8_t)p->rot2 << 16) |
                            ((uint32_t)(uint8_t)p->rot3 << 8) |
                            (uint32_t)rz;
    bool useCachedGte = false;
    const bool posed = plPoseCached(frameInt);
    /* 0x200 clear (on the rope of Leaf Storm, the hook of Night Carnival, a crane): seen from the view's middle at
     * the player's own depth, like the object that carries them (StageObj_Draw3DEx) */
    const bool inDepth = !(p->disp_flags & 0x200);
    if (!inDepth && posed && s_gteCacheValid && s_gteCacheRot == rotKey) {
        useCachedGte = true;
    } else {
        if (!posed) plPose(frameInt);
        buildPalette(r);
        s_gteCacheRot = rotKey;
        s_gteCacheValid = true;
    }
    plVisibility();

    /* Exact PM_OFS_Y = -16 DS px rotated by R (dcp_model.c finish):
     * World (Y up): out_x = tx + (-16)*r[3], out_y = ty + (-16)*r[4].
     * PS1 Screen (Y down, centered at (160,120)):
     *   sx = (px - camX + shake_x) + ((-16 * r[3]) >> 12) - 160
     *   sy = (py - camY + shake_y) - ((-16 * r[4]) >> 12) - 120 */
    const int32_t px = (p->x >> 8) - camX + p->shake_x;
    const int32_t py = (p->y >> 8) - camY + p->shake_y;
    const int sx = (int)(px + ((-16 * r[3]) >> 12) - 160);
    const int sy = (int)(py - ((-16 * r[4]) >> 12) - 120);

    const int zShift = (s_h.shift > 9) ? (int)(s_h.shift - 9) : 0;
    const int effShift = (int)s_h.shift - zShift;
    const int32_t cz = (int32_t)(((uint32_t)kStageZMilli << effShift) / 1000u);
    applyPlayerShift(p);
    if (inDepth) { /* pm1PlayerRepeat moves flat pictures only: s_lastDraw stays empty */
        emitInDepth(sx, sy, (p->z >> 8) + ((-16 * r[5]) >> 12), zShift, cz, playerTint(p));
        return;
    }
    const uint32_t from = chainUsed();
    emitCurrentModel(sx, sy, kStageH, zShift, cz, nullptr, useCachedGte, 0, nullptr, 0, playerTint(p));
    /* Player_Draw: in fast moves the same model at the last frame's place, in one dark colour (0x6182 / 0x1a98) */
    s32 ax, ay, az;
    s_lastDraw = {from, chainUsed(), (int16_t)sx, (int16_t)sy, 0, 0, 0};
    if (dcp_model_afterimage(p, &ax, &ay, &az)) {
        s_lastDraw.dx = (int16_t)((ax >> 8) - (p->x >> 8));
        s_lastDraw.dy = (int16_t)((ay >> 8) - (p->y >> 8));
        s_lastDraw.tint = p->chara == 1 ? 0x002e8484u : 0x00915d0fu;
        if (s_images < 2) s_image[s_images++] = {from, s_lastDraw.to, s_lastDraw.tint, s_lastDraw.dx, s_lastDraw.dy, true};
    }
}

/* The posed player (s_world + visibility ready) through a camera: model = v * S(scaleQ12) * rot + trans (Q12 DS px,
 * y up), view = camRot (Q12, DC dcm_camera view.m layout: columns x, y, z of the camera) at camEye (Q12), GTE
 * H / OFX / OFY. Shared by the 3D boss arenas, the title-card close-up and the results model (DC dcp_model_draw). */
void drawPoseInView(const int32_t rot[9], int32_t scaleQ12, const int32_t trans[3], const int32_t camRot[9],
                    const int32_t camEye[3], int camH, int camOfx, int camOfy, uint32_t *otOverride, int otBias,
                    uint32_t tint) {
    int32_t M12[12];
    for (int i = 0; i < 9; i++) M12[i] = (int32_t)(((int64_t)rot[i] * scaleQ12) >> 12);
    M12[9] = trans[0]; M12[10] = trans[1]; M12[11] = trans[2];


    int32_t V12[12];
    memcpy(V12, camRot, 9 * sizeof(int32_t));
    V12[9]  = -(int32_t)(((int64_t)camEye[0] * camRot[0] + (int64_t)camEye[1] * camRot[3] + (int64_t)camEye[2] * camRot[6]) >> 12);
    V12[10] = -(int32_t)(((int64_t)camEye[0] * camRot[1] + (int64_t)camEye[1] * camRot[4] + (int64_t)camEye[2] * camRot[7]) >> 12);
    V12[11] = -(int32_t)(((int64_t)camEye[0] * camRot[2] + (int64_t)camEye[1] * camRot[5] + (int64_t)camEye[2] * camRot[8]) >> 12);

    /* mv = M12 * V12 */
    int32_t mv[12];
    mtx43Mul(mv, M12, M12 + 9, V12);
    mv[9] += V12[9]; mv[10] += V12[10]; mv[11] += V12[11];

    /* Pack every palette joint (s_world[j] * mv) into s_gtePal[p] using highest safe zScale
     * (typically zScale = 6..7 instead of 3, giving Sonic & son_ball 8x-16x higher GTE rotation precision!). */
    const Section *pal = sec("MPAL");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    const unsigned np = s_h.np > 64 ? 64 : s_h.np;
    auto &pmvs = s_palette; /* reuse resident 64x12 matrix scratch (0 stack bytes!) */
    uint32_t mostR = 0, mostT = 0; /* no element is larger: its bits, with the sign taken off */
    for (unsigned pi = 0; pi < np; pi++) {
        const uint8_t *pe = pal->data + (s_h.fp + pi) * 8u;
        const unsigned kind = pe[0], joint = *(const uint16_t *)(pe + 2);
        int32_t *pmv = pmvs[pi];
        if (kind == 0 && joint < nj) {
            const int32_t *w = s_world[joint];
            mtx43Mul(pmv, w, w + 9, mv);
            pmv[9] += mv[9]; pmv[10] += mv[10]; pmv[11] += mv[11];
        } else if ((kind == 2 || kind == 3) && joint < pi) {
            /* Billboard palette entry (used by son_ball glow!): keep view translation & row lengths, face camera. */
            const int32_t *src = pmvs[joint];
            int32_t l[3];
            for (int r = 0; r < 3; r++) {
                const int32_t a = src[r * 3 + 0], b = src[r * 3 + 1], c = src[r * 3 + 2];
                l[r] = (int32_t)isqrt32((uint32_t)((int64_t)a * a + (int64_t)b * b + (int64_t)c * c));
            }
            memset(pmv, 0, sizeof(int32_t) * 9);
            pmv[0] = l[0]; pmv[4] = l[1]; pmv[8] = l[2];
            if (kind == 3) { pmv[3] = src[3]; pmv[4] = src[4]; pmv[5] = src[5]; }
            pmv[9] = src[9]; pmv[10] = src[10]; pmv[11] = src[11];
        } else {
            memcpy(pmv, mv, sizeof(int32_t) * 12);
        }
        for (int k = 0; k < 9; k++) mostR |= (uint32_t)(pmv[k] ^ (pmv[k] >> 31));
        for (int k = 9; k < 12; k++) mostT |= (uint32_t)(pmv[k] ^ (pmv[k] >> 31));
    }

    int zScale = (s_h.shift > 5) ? (int)(s_h.shift - 2) : 3;
    if (zScale > 8) zScale = 8;
    if (zScale < 3) zScale = 3;
    while (zScale > 3) {
        const int rShift = (int)s_h.shift - zScale;
        const int tShift = 12 - zScale;
        bool fits = true;
        const bool sure = rShift >= 0 && tShift >= 0 && (mostR >> rShift) < 30000u && (mostT >> tShift) < 28000u;
        for (unsigned pi = 0; pi < np && !sure; pi++) {
            const int32_t *pmv = pmvs[pi];
            for (int k = 0; k < 9; k++) {
                const int32_t v = rShift >= 0 ? (pmv[k] >> rShift) : (pmv[k] << -rShift);
                if (v < -30000 || v > 30000) { fits = false; break; }
            }
            if (!fits) break;
            const int32_t tx = tShift >= 0 ? (pmv[9] >> tShift) : (pmv[9] << -tShift);
            const int32_t ty = -(tShift >= 0 ? (pmv[10] >> tShift) : (pmv[10] << -tShift));
            const int32_t tz = -(tShift >= 0 ? (pmv[11] >> tShift) : (pmv[11] << -tShift));
            if (tx < -28000 || tx > 28000 || ty < -28000 || ty > 28000 || tz < -36000 || tz > 36000) {
                fits = false;
                break;
            }
        }
        if (fits) break;
        zScale--;
    }

    const int rShift = (int)s_h.shift - zScale;
    const int tShift = 12 - zScale;
    auto sh = [rShift](int32_t v) -> int16_t { return (int16_t)(rShift >= 0 ? (v >> rShift) : (v << -rShift)); };
    for (unsigned pi = 0; pi < np; pi++) {
        const int32_t *pmv = pmvs[pi];
        const int16_t c00 =  sh(pmv[0]), c01 =  sh(pmv[3]), c02 =  sh(pmv[6]);
        const int16_t c10 = -sh(pmv[1]), c11 = -sh(pmv[4]), c12 = -sh(pmv[7]);
        const int16_t c20 = -sh(pmv[2]), c21 = -sh(pmv[5]), c22 = -sh(pmv[8]);
        s_gtePal[pi][0] = (uint32_t)(uint16_t)c00 | ((uint32_t)(uint16_t)c01 << 16);
        s_gtePal[pi][1] = (uint32_t)(uint16_t)c02 | ((uint32_t)(uint16_t)c10 << 16);
        s_gtePal[pi][2] = (uint32_t)(uint16_t)c11 | ((uint32_t)(uint16_t)c12 << 16);
        s_gtePal[pi][3] = (uint32_t)(uint16_t)c20 | ((uint32_t)(uint16_t)c21 << 16);
        s_gtePal[pi][4] = (uint32_t)(uint16_t)c22;
        s_gtePal[pi][5] = (uint32_t)(tShift >= 0 ? (pmv[9] >> tShift) : (pmv[9] << -tShift));
        s_gtePal[pi][6] = (uint32_t)(-(tShift >= 0 ? (pmv[10] >> tShift) : (pmv[10] << -tShift)));
        s_gtePal[pi][7] = (uint32_t)(-(tShift >= 0 ? (pmv[11] >> tShift) : (pmv[11] << -tShift)));
    }

    /* Emit Sonic/Blaze using emitCurrentModel with useCachedGtePal = true and exact zShift! */
    emitCurrentModel(camOfx - 160, camOfy - 120, camH, 0, 0, nullptr, true, (uint32_t)(8 + (zScale - 3)), otOverride,
                     otBias, tint);
}

/* DC G3i_LookAt_ (dcp_model_titlecard_view): z = normalize(eye - at), x = normalize(up x z) with up = (0,1,0),
 * y = z x x; camRot[i*3+j] = view.m[i][j] (columns x, y, z). eye / at in Q12 DS units. */
static __attribute__((optimize("Os"))) void lookAtRot(const int32_t eye[3], const int32_t at[3], int32_t camRot[9]) {
    int32_t z[3], x[3], y[3];
    int32_t d[3] = {(eye[0] - at[0]) >> 6, (eye[1] - at[1]) >> 6, (eye[2] - at[2]) >> 6}; /* Q6: squares fit */
    uint32_t l = isqrt32((uint32_t)(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
    if (l == 0) l = 1;
    for (int i = 0; i < 3; i++) z[i] = (int32_t)(((int64_t)d[i] << 12) / (int32_t)l);
    x[0] = z[2]; x[1] = 0; x[2] = -z[0];
    uint32_t lx = isqrt32((uint32_t)((x[0] >> 2) * (x[0] >> 2) + (x[2] >> 2) * (x[2] >> 2))) << 2;
    if (lx == 0) lx = 1;
    x[0] = (int32_t)(((int64_t)x[0] << 12) / (int32_t)lx);
    x[2] = (int32_t)(((int64_t)x[2] << 12) / (int32_t)lx);
    y[0] = (z[1] * x[2] - z[2] * x[1]) >> 12;
    y[1] = (z[2] * x[0] - z[0] * x[2]) >> 12;
    y[2] = (z[0] * x[1] - z[1] * x[0]) >> 12;
    for (int i = 0; i < 3; i++) {
        camRot[i * 3 + 0] = x[i];
        camRot[i * 3 + 1] = y[i];
        camRot[i * 3 + 2] = z[i];
    }
}

/* The 30-degree title-card / results camera (TC_FOVY 0x1555 half angle, DS 96 px half height = PS1 120 lines):
 * H = 120 * cot(30 deg) = 207.85. */
constexpr int kTcH = 208;
constexpr unsigned kSubOtNodes = 701; /* limb buckets 160..860 */

static void posePlayerCurrent() {
    const int frameInt = s_pl.jntFrame >> 12;
    if (!plPoseCached(frameInt)) plPose(frameInt);
    plVisibility();
    s_gteCacheValid = false;
}

__attribute__((optimize("Os"))) void pm1PlayerDrawTitleCard(const DcPlayer *p, const int32_t eye[3], const int32_t at[3], int32_t mx, int32_t my,
                            int zoom, int32_t lightQ12, int bucket) {
    plFor(p);
    if (!p || !s_pl.ok || plModel() >= (int)s_nmodels) return;
    s_h = s_models[plModel()];
    posePlayerCurrent();
    /* dcp_model_titlecard_view: RotY(facing) * RotX(-rot2) * RotY(-rot3) * RotZ(-grav_rot), no ground angle */
    int32_t rot[9], t[9];
    {
        const u16 f = (p->disp_flags & 1) ? 0xc000u : 0x4000u;
        const int32_t fs = dcp_sin(f), fc = dcp_cos(f);
        rot[0] = fc; rot[1] = 0; rot[2] = -fs; rot[3] = 0; rot[4] = 4096; rot[5] = 0; rot[6] = fs; rot[7] = 0; rot[8] = fc;
    }
    if (p->rot2) {
        const u16 a = (u16)(-(int32_t)p->rot2 << 8);
        const int32_t sn = dcp_sin(a), c = dcp_cos(a);
        t[0] = 4096; t[1] = 0; t[2] = 0; t[3] = 0; t[4] = c; t[5] = sn; t[6] = 0; t[7] = -sn; t[8] = c;
        mul3x3(rot, rot, t);
    }
    if (p->rot3) {
        const u16 a = (u16)(-(int32_t)p->rot3 << 8);
        const int32_t sn = dcp_sin(a), c = dcp_cos(a);
        t[0] = c; t[1] = 0; t[2] = -sn; t[3] = 0; t[4] = 4096; t[5] = 0; t[6] = sn; t[7] = 0; t[8] = c;
        mul3x3(rot, rot, t);
    }
    if (p->grav_rot) {
        const u16 a = (u16)(-(int32_t)(uint8_t)p->grav_rot << 8);
        const int32_t sn = dcp_sin(a), c = dcp_cos(a);
        t[0] = c; t[1] = sn; t[2] = 0; t[3] = -sn; t[4] = c; t[5] = 0; t[6] = 0; t[7] = 0; t[8] = 4096;
        mul3x3(rot, rot, t);
    }
    /* finish(): translation (tx, ty, 0) + PM_OFS_Y (-16) along the rotated y axis. zoom: the model stays at the
     * screen centre (128, -96) and the off-axis frustum moves its image to (mx, -my): a GTE OFX / OFY shift. */
    const int32_t tx = zoom ? (128 << 12) : mx, ty = zoom ? -(96 << 12) : my;
    const int32_t trans[3] = {tx - 16 * rot[3], ty - 16 * rot[4], -16 * rot[5]};
    int ofx = 160, ofy = 120;
    if (zoom) {
        ofx += (int)((((mx >> 12) - 128) * 5) >> 2);
        ofy += (int)((((-my) >> 12) - 96) * 5 >> 2);
    }
    int32_t camRot[9];
    lookAtRot(eye, at, camRot);
    uint32_t *sub = chainSubOtBegin(kSubOtNodes);
    if (!sub) return;
    const uint32_t full = playerTint(p), lv = lightQ12 < 0 ? 0 : lightQ12 > 4096 ? 4096 : (uint32_t)lightQ12;
    uint32_t tint = 0;
    for (unsigned s = 0; s < 24; s += 8) tint |= (((full >> s & 0xffu) * lv) >> 12) << s;
    drawPoseInView(rot, 0x34cc, trans, camRot, eye, kTcH, ofx, ofy, sub - 160, 0, tint);
    chainSubOtEnd(sub, kSubOtNodes, bucket);
}

__attribute__((optimize("Os"))) void pm1PlayerDrawResults(const int32_t pos[3], int32_t scaleQ12, uint16_t rotY, int32_t jnt, int32_t vis,
                          int32_t frameFx, int bucket) {
    if (!s_pl.ok || s_nmodels == 0) return;
    s_h = s_models[0];
    /* draw_results_model: dca_sample(jnt, frame) / dca_visibility(vis, frame) of the body model */
    evalDaniLocalPose(jnt, frameFx >> 12);
    if (vis >= 0) evalVisibility(vis, frameFx >> 12);
    else { memset(s_visBits, 1, s_h.nj > 64 ? 64 : s_h.nj); s_useVisBits = true; }
    s_poseRes = -1;          /* the stage player's caches are stale now */
    s_visCacheRes = -1;
    s_gteCacheValid = false;
    /* dcm_stage_model_matrix(scale, rotY, 0, pos): v * S * RotY(rotY) + pos */
    const int32_t sn = dcp_sin(rotY), c = dcp_cos(rotY);
    const int32_t rot[9] = {c, 0, -sn, 0, 4096, 0, sn, 0, c};
    /* ClearDemo_DrawModel's eye / at */
    static const int32_t eye[3] = {0x80000, -0x86666, 0x1bb6 * 0x60}, at[3] = {0x80000, -0x60000, 0};
    int32_t camRot[9];
    lookAtRot(eye, at, camRot);
    applyPlayerShift(nullptr); /* Player_Action_ReachGoal takes the shift back */
    uint32_t *sub = chainSubOtBegin(kSubOtNodes);
    if (!sub) return;
    drawPoseInView(rot, scaleQ12, pos, camRot, eye, kTcH, 160, 120, sub - 160, 0, 0x00808080u);
    chainSubOtEnd(sub, kSubOtNodes, bucket);
}

void pm1PlayerDrawBoss(const DcPlayer *p) {
#if SR_MODEL_BENCH
    if (!p || !s_pl.ok || (p->disp_flags & 0x20)) return;
    if (plModel() >= (int)s_nmodels) return;
    s_h = s_models[plModel()];
    applyPlayerShift(p);

    /* Evaluate joint pose & visibility (reusing pose/vis caches!) */
    const int frameInt = s_pl.jntFrame >> 12;
    if (!plPoseCached(frameInt)) plPose(frameInt);
    plVisibility();
    s_gteCacheValid = false;

    /* Build world model matrix M12 (row vectors, Q12 DS pixel units), 1:1 with Dreamcast main.c:337-353. */
    constexpr int32_t kPmScale = 0x34cc; /* 3.299805 */
    int32_t rot[9], trans[3];
    s32 bt[3], br[9];
    if (boss_player_model(bt, br)) {
        /* The boss module (circular arenas of Boss 2/3/4, BossF HandRide) leaves the player's own quarter turn to
         * the caller, as in main.c place_player_model: ry(0x4000) * br. */
        const int32_t ry[9] = { 0, 0, -4096,  0, 4096, 0,  4096, 0, 0 };
        mul3x3(rot, ry, br);
        trans[0] = bt[0] + ((-16 * rot[3]));
        trans[1] = bt[1] + ((-16 * rot[4]));
        trans[2] = bt[2] + ((-16 * rot[5]));
    } else {
        const u16 facing = (p->disp_flags & 1) ? 0xc000u : 0x4000u;
        const int32_t fs = dcp_sin(facing), fc = dcp_cos(facing);
        rot[0] = fc; rot[1] = 0;    rot[2] = -fs;
        rot[3] = 0;  rot[4] = 4096; rot[5] = 0;
        rot[6] = fs; rot[7] = 0;    rot[8] = fc;
        int32_t t[9];
        if (p->rot2 != 0) {
            const u16 aX = (u16)(-(int32_t)(p->rot2) << 8);
            const int32_t s = dcp_sin(aX), c = dcp_cos(aX);
            t[0] = 4096; t[1] = 0; t[2] = 0; t[3] = 0; t[4] = c; t[5] = s; t[6] = 0; t[7] = -s; t[8] = c;
            mul3x3(rot, rot, t);
        }
        if (p->rot3 != 0) {
            const u16 aY = (u16)(-(int32_t)(p->rot3) << 8);
            const int32_t s = dcp_sin(aY), c = dcp_cos(aY);
            t[0] = c; t[1] = 0; t[2] = -s; t[3] = 0; t[4] = 4096; t[5] = 0; t[6] = s; t[7] = 0; t[8] = c;
            mul3x3(rot, rot, t);
        }
        const uint8_t rz = (uint8_t)(p->angle + p->grav_rot);
        if (rz != 0) {
            const u16 aZ = (u16)(-(int32_t)rz << 8);
            const int32_t s = dcp_sin(aZ), c = dcp_cos(aZ);
            t[0] = c; t[1] = s; t[2] = 0; t[3] = -s; t[4] = c; t[5] = 0; t[6] = 0; t[7] = 0; t[8] = 4096;
            mul3x3(rot, rot, t);
        }
        trans[0] = (p->x << 4) + (-16 * rot[3]);
        trans[1] = -(p->y << 4) + (-16 * rot[4]);
        trans[2] = (p->z << 4) + (-16 * rot[5]);
    }

    int32_t camRot[9], camEye[3];
    int camH = 208, camOfx = 160, camOfy = 120;
    bossCamGet(camRot, camEye, &camH, &camOfx, &camOfy);
    drawPoseInView(rot, 0x34cc, trans, camRot, camEye, camH, camOfx, camOfy, nullptr, 6,
                   bossLights() ? pm1LitTint(bossLights(), kPlayerDiff, kPlayerAmb) : playerTint(p));
#else
    (void)p;
#endif
}

/* --------------------------------------------------------------------------
 * P14: Front-end orthographic 3D menu models (MN3D.PAK: 0=son, 1=blz, sets 0/1/2)
 * -------------------------------------------------------------------------- */
namespace {
struct Menu3DSet {
    const uint8_t *dani = nullptr;
    uint32_t daniSz = 0;
    uint16_t nAnims = 0;
    const uint8_t *dvis = nullptr;
    uint32_t dvisSz = 0;
};
Menu3DSet s_mn3d[3];
bool s_mn3dOk = false;
}  // namespace

__attribute__((section(".text.menusovl"))) bool pm1MenuAttach() {
    static const char *const kDan[3] = {"DAN0", "DAN1", "DAN2"};
    static const char *const kDvs[3] = {"DVS0", "DVS1", "DVS2"};
    s_mn3dOk = false;
    if (s_nmodels < 2) return false;
    for (int i = 0; i < 3; i++) {
        const Section *da = sec(kDan[i]);
        const Section *dv = sec(kDvs[i]);
        s_mn3d[i].dani = da ? da->data : nullptr;
        s_mn3d[i].daniSz = da ? da->size : 0;
        s_mn3d[i].nAnims = (da && da->size >= 4) ? le16(da->data) : 0;
        s_mn3d[i].dvis = dv ? dv->data : nullptr;
        s_mn3d[i].dvisSz = dv ? dv->size : 0;
    }
    s_poseRes = -1; s_visCacheRes = -1; s_gteCacheValid = false;
    s_mn3dOk = true;
    return true;
}

__attribute__((section(".text.menusovl"))) int pm1MenuAnimFrames(int set, int idx) {
    if (!s_mn3dOk || set < 0 || set > 2) return 0;
    const Menu3DSet &st = s_mn3d[set];
    if (!st.dani || idx < 0 || (unsigned)idx >= st.nAnims) return 0;
    const uint32_t off = le32(st.dani + 4u + (unsigned)idx * 4u);
    if (!off || off + 8u > st.daniSz) return 0;
    return (int)le16(st.dani + off);
}

__attribute__((section(".text.menusovl"))) void pm1MenuDrawOrtho(const Pm1MenuDesc &d) {
    if (!s_mn3dOk || d.mdl < 0 || (unsigned)d.mdl >= s_nmodels || d.set < 0 || d.set > 2) return;
    const Menu3DSet &st = s_mn3d[d.set];
    pm1Select((unsigned)d.mdl);

    /* Temporarily bind s_pl.dani/dvis to the requested menu animation set and evaluate pose + vis. */
    const uint8_t *oldDani = s_pl.dani, *oldDvis = s_pl.dvis;
    const uint32_t oldDaniSz = s_pl.daniSz, oldDvisSz = s_pl.dvisSz;
    const uint16_t oldNAnims = s_pl.nAnims;
    s_pl.dani = st.dani; s_pl.daniSz = st.daniSz; s_pl.nAnims = st.nAnims;
    s_pl.dvis = st.dvis; s_pl.dvisSz = st.dvisSz;

    const int nf = pm1MenuAnimFrames(d.set, d.jidx);
    int frameInt = 0;
    if (nf > 0) {
        uint32_t f = (uint32_t)d.frameFx12 >> 12;
        if (d.loop) f %= (uint32_t)nf;
        else if (f >= (uint32_t)nf) f = (uint32_t)nf - 1u;
        frameInt = (int)f;
    }
    evalDaniLocalPose(d.jidx, frameInt);
    if (st.dvis && d.vidx >= 0) {
        evalVisibility(d.vidx, frameInt);
    } else {
        memset(s_visBits, 1, s_h.nj > 64 ? 64 : s_h.nj);
        s_useVisBits = true;
    }
    s_pl.dani = oldDani; s_pl.daniSz = oldDaniSz; s_pl.nAnims = oldNAnims;
    s_pl.dvis = oldDvis; s_pl.dvisSz = oldDvisSz;
    invalidatePlayerCache(); /* the joints, the matrices and the parts are this model's now (REG-087) */

    /* LookAt(eye, at, up=(0,1,0)) row-vector view matrix in Q12 (eye/at are Q8).
     * Keep zx/zy/zz scaled down before squaring so zx^2+zy^2+zz^2 never overflows uint32_t! */
    int32_t zx = d.eye[0] - d.at[0];
    int32_t zy = d.eye[1] - d.at[1];
    int32_t zz = d.eye[2] - d.at[2];
    while ((zx > 16384 || zx < -16384) || (zy > 16384 || zy < -16384) || (zz > 16384 || zz < -16384)) {
        zx >>= 1; zy >>= 1; zz >>= 1;
    }
    const int32_t zl = (int32_t)isqrt32((uint32_t)((int32_t)zx * zx + (int32_t)zy * zy + (int32_t)zz * zz));
    int32_t zv[3];
    if (zl <= 0) { zv[0] = 0; zv[1] = 0; zv[2] = 4096; }
    else {
        zv[0] = (int32_t)(((int64_t)zx << 12) / zl);
        zv[1] = (int32_t)(((int64_t)zy << 12) / zl);
        zv[2] = (int32_t)(((int64_t)zz << 12) / zl);
    }
    int32_t xv[3] = {zv[2], 0, -zv[0]};
    int32_t xl = (int32_t)isqrt32((uint32_t)((int64_t)xv[0] * xv[0] + (int64_t)xv[2] * xv[2]));
    if (xl > 0) {
        xv[0] = (int32_t)(((int64_t)xv[0] << 12) / xl);
        xv[2] = (int32_t)(((int64_t)xv[2] << 12) / xl);
    } else {
        xv[0] = 4096; xv[2] = 0;
    }
    int32_t yv[3] = {
        (int32_t)(((int64_t)zv[1] * xv[2]) >> 12),
        (int32_t)(((int64_t)zv[2] * xv[0] - (int64_t)zv[0] * xv[2]) >> 12),
        (int32_t)((-(int64_t)zv[1] * xv[0]) >> 12),
    };
    /* V row-vector: columns 0,1,2 are xv,yv,zv (Q12); translation in Q12 = -(eye_q12 . axis). */
    int32_t V[12] = {
        xv[0], yv[0], zv[0],
        xv[1], yv[1], zv[1],
        xv[2], yv[2], zv[2],
        -(int32_t)(((int64_t)(d.eye[0] << 4) * xv[0] + (int64_t)(d.eye[1] << 4) * xv[1] + (int64_t)(d.eye[2] << 4) * xv[2]) >> 12),
        -(int32_t)(((int64_t)(d.eye[0] << 4) * yv[0] + (int64_t)(d.eye[1] << 4) * yv[1] + (int64_t)(d.eye[2] << 4) * yv[2]) >> 12),
        -(int32_t)(((int64_t)(d.eye[0] << 4) * zv[0] + (int64_t)(d.eye[1] << 4) * zv[1] + (int64_t)(d.eye[2] << 4) * zv[2]) >> 12),
    };

    /* Model matrix mm = S * RotY(d.rotY) + pos (row-vector, Q12). */
    const int32_t sy = dcp_sin(d.rotY), cy = dcp_cos(d.rotY);
    const int32_t sc0 = d.scale[0] << 4, sc1 = d.scale[1] << 4, sc2 = d.scale[2] << 4;
    int32_t mm[12] = {
        (int32_t)(((int64_t)sc0 * cy) >> 12),  0,   (int32_t)((-(int64_t)sc0 * sy) >> 12),
        0,                                      sc1, 0,
        (int32_t)(((int64_t)sc2 * sy) >> 12),  0,   (int32_t)(((int64_t)sc2 * cy) >> 12),
        d.pos[0] << 4, d.pos[1] << 4, d.pos[2] << 4,
    };

    /* mv = mm * V (row-vector, Q12). */
    int32_t mv[12];
    for (int i = 0; i < 3; i++) {
        const int64_t a0 = mm[i * 3 + 0], a1 = mm[i * 3 + 1], a2 = mm[i * 3 + 2];
        mv[i * 3 + 0] = (int32_t)((a0 * V[0] + a1 * V[3] + a2 * V[6]) >> 12);
        mv[i * 3 + 1] = (int32_t)((a0 * V[1] + a1 * V[4] + a2 * V[7]) >> 12);
        mv[i * 3 + 2] = (int32_t)((a0 * V[2] + a1 * V[5] + a2 * V[8]) >> 12);
    }
    mv[9]  = (int32_t)(((int64_t)mm[9] * V[0] + (int64_t)mm[10] * V[3] + (int64_t)mm[11] * V[6]) >> 12) + V[9];
    mv[10] = (int32_t)(((int64_t)mm[9] * V[1] + (int64_t)mm[10] * V[4] + (int64_t)mm[11] * V[7]) >> 12) + V[10];
    mv[11] = (int32_t)(((int64_t)mm[9] * V[2] + (int64_t)mm[10] * V[5] + (int64_t)mm[11] * V[8]) >> 12) + V[11];

    /* Build per-palette model-view matrices in Q8 (pmvs_q8 = (s_world[j] * mv) >> 4). */
    const Section *pal = sec("MPAL"), *lim = sec("MLIM"), *vtx = sec("MVTX"),
                  *fac = sec("MFAC"), *mat = sec("MMAT"), *tex = sec("MTEX");
    if (!pal || !lim || !vtx || !fac || !mat || !tex) return;
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    const unsigned np = s_h.np > 64 ? 64 : s_h.np;
    const int32_t spanX = d.r - d.l;
    const int32_t spanY = d.t - d.b;
    const int32_t spanZ = d.f - d.n;
    if (spanX <= 0 || spanY <= 0 || spanZ <= 0) return;
    /* Pre-fold ortho screen projection (kx, ky) and OT depth scale (kz) directly into pmvs[pi]
     * so the per-vertex and per-face loops execute ZERO 64-bit ops and ZERO divisions! */
    const int32_t kx = (int32_t)(((int64_t)d.vpW << 12) / spanX);
    const int32_t ky = (int32_t)(((int64_t)d.vpH << 12) / spanY);
    const int otRange = d.otFar - d.otNear;
    const int32_t kz = (otRange > 0) ? (int32_t)(((int64_t)otRange << 16) / spanZ) : 0;

    /* DS lighting, light colour * (diffuse * max(0, -L.n) + ambient), for the one white light of the character select and
     * the title demo: grey, 128 = 1. The zone map's lights are over 1 with the ambient alone: no shading there. */
    const int ambQ = (d.amb & 31) * 128 / 31, difQ = (d.diff & 31) * 128 / 31;
    const bool lit = d.lit && ambQ < 128;
    const int vShift = (int)s_h.shift;
    uint32_t lp[64][2]; /* the light in each matrix's own space, for the GTE's light matrix: +127 .. -127 of a normal give the
                         * diffuse part of the shade in IR1 */

    for (unsigned pi = 0; pi < np; pi++) {
        const uint8_t *pe = pal->data + (s_h.fp + pi) * 8u;
        const unsigned kind = pe[0], joint = *(const uint16_t *)(pe + 2);
        int32_t dst[12];
        int32_t tmp[12];
        if (kind == 0 && joint < nj) {
            const int32_t *w = s_world[joint];
            for (int i = 0; i < 3; i++) {
                const int64_t a0 = w[i * 3 + 0], a1 = w[i * 3 + 1], a2 = w[i * 3 + 2];
                tmp[i * 3 + 0] = (int32_t)((a0 * mv[0] + a1 * mv[3] + a2 * mv[6]) >> 16);
                tmp[i * 3 + 1] = (int32_t)((a0 * mv[1] + a1 * mv[4] + a2 * mv[7]) >> 16);
                tmp[i * 3 + 2] = (int32_t)((a0 * mv[2] + a1 * mv[5] + a2 * mv[8]) >> 16);
            }
            tmp[9]  = (int32_t)(((int64_t)w[9] * mv[0] + (int64_t)w[10] * mv[3] + (int64_t)w[11] * mv[6]) >> 16) + (mv[9] >> 4);
            tmp[10] = (int32_t)(((int64_t)w[9] * mv[1] + (int64_t)w[10] * mv[4] + (int64_t)w[11] * mv[7]) >> 16) + (mv[10] >> 4);
            tmp[11] = (int32_t)(((int64_t)w[9] * mv[2] + (int64_t)w[10] * mv[5] + (int64_t)w[11] * mv[8]) >> 16) + (mv[11] >> 4);
        } else {
            for (int k = 0; k < 12; k++) tmp[k] = mv[k] >> 4;
        }
        if (lit) { /* the scale is the same on the three axes */
            const int32_t len = (int32_t)isqrt32((uint32_t)(tmp[0] * tmp[0] + tmp[1] * tmp[1] + tmp[2] * tmp[2]));
            const int32_t k = len ? (difQ << 18) / (len * 127) : 0;
            int32_t v[3];
            for (int r = 0; r < 3; r++)
                v[r] = -((((tmp[r * 3 + 0] * d.lvec[0] + tmp[r * 3 + 1] * d.lvec[1] + tmp[r * 3 + 2] * d.lvec[2]) >> 8) * k) >> 10);
            lp[pi][0] = (uint32_t)(uint16_t)v[0] | (uint32_t)v[1] << 16;
            lp[pi][1] = (uint32_t)(uint16_t)v[2];
        }
        /* Fold screen X/Y (Q8) and OT depth (Q8, scaled by 1<<8 for precision before vertex >>vShift) into dst. */
        for (int r = 0; r < 3; r++) {
            dst[r * 3 + 0] = (int32_t)(((int64_t)tmp[r * 3 + 0] * kx) >> 12);
            dst[r * 3 + 1] = (int32_t)((-(int64_t)tmp[r * 3 + 1] * ky) >> 12);
            dst[r * 3 + 2] = (int32_t)((-(int64_t)tmp[r * 3 + 2] * kz) >> 8);
        }
        dst[9]  = d.vpX + (int32_t)(((int64_t)(tmp[9] - d.l) * kx) >> 12);
        dst[10] = d.vpY + (int32_t)(((int64_t)(d.t - tmp[10]) * ky) >> 12);
        dst[11] = (int32_t)(((int64_t)(-tmp[11] - d.n) * kz) >> 8);
        /* for MVMVA: x, y and the depth step come out in Q8 */
        uint32_t *g = s_gtePal[pi];
        int16_t rm[10];
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) rm[r * 3 + c] = (int16_t)toVtxScale(dst[c * 3 + r], 24 - vShift);
        rm[9] = 0;
        for (int k = 0; k < 5; k++) g[k] = (uint32_t)(uint16_t)rm[k * 2] | (uint32_t)(uint16_t)rm[k * 2 + 1] << 16;
        for (int k = 0; k < 3; k++) g[5 + k] = (uint32_t)dst[9 + k];
    }
    struct Pt {
        int32_t sxy, sz;
        uint32_t uv, shade; /* shade 0: not computed yet (a grey is never 0: the packet's 24 bits, bit 24 set here) */
    };
    Pt pt[64]; /* on the stack: the scratchpad is limb_hot.S's (REG-019) */
    ChainFast cf{};
    chainFastBegin(cf);
    /* the list's end and the settings in registers: from memory they cost more than the packets */
    uint32_t *w = cf.arena + cf.used, *const wEnd = cf.arena + cf.cap;
    uint32_t prims = 0;
    uint32_t *const otBase = cf.ot + d.otNear;
    const unsigned cull = d.cull == 1 || d.cull == 2 ? (unsigned)d.cull : 0u;
    bool full = false;
    unsigned lastPi = ~0u;
    auto bind = [&](unsigned p) {
        if (p >= np) p = 0;
        if (p == lastPi) return;
        lastPi = p;
        gteLoadFast(s_gtePal[p]);
        if (lit) {
            write<Register::L11L12, Unsafe>(lp[p][0]);
            write<Register::L13L21, Safe>(lp[p][1]);
        }
    };

    auto lightOf = [&](uint32_t w1, uint32_t w2) -> uint32_t {
        write<Register::VXY1, Unsafe>((uint32_t)(uint16_t)((int32_t)w1 >> 24) | ((uint32_t)((int32_t)(w2 << 8) >> 24) << 16));
        write<Register::VZ1, Safe>((uint32_t)((int32_t)w2 >> 24));
        Kernels::mvmva<Kernels::MX::LL, Kernels::MV::V1, Kernels::TV::Zero, Kernels::SF::Shifted, Kernels::LM::Limited>();
        uint32_t c = readRaw<Register::IR1>() + (uint32_t)ambQ;
        if (c > 128u) c = 128u;
        return c | c << 8 | c << 16 | 1u << 24;
    };

    /* Shade RGB (neutral 0x80 modulated slightly by ambient/diffuse; semi-transparent if alpha < 31) */
    const bool semi = (d.alpha > 0 && d.alpha < 31);
    const uint32_t cmdTri = semi ? 0x26808080u : 0x24808080u;
    const uint32_t cmdQuad = semi ? 0x2E808080u : 0x2C808080u;

    for (unsigned li = 0; li < s_h.nl; li++) {
        const uint8_t *le = lim->data + (s_h.fl + li) * 16u;
        const unsigned vis = le[11];
        if (vis < s_h.nj && !s_visBits[vis]) continue;
        const unsigned pi = *(const uint16_t *)le;
        const unsigned fv = *(const uint16_t *)(le + 2), nv = *(const uint16_t *)(le + 4);
        const unsigned ff = *(const uint16_t *)(le + 6), nf = *(const uint16_t *)(le + 8);
        const unsigned material = le[10];
        const bool mixedPal = (le[13] & 1u) != 0;
        const uint8_t *me = mat->data + (s_h.fm + material) * 28u;
        const unsigned ti = *(const uint16_t *)me;
        if (ti >= s_h.nt) continue;
        const uint8_t *te = tex->data + (s_h.ft + ti) * 12u;
        const int16_t page = s_pageMap[te[0]], cl = s_clutMap[*(const uint16_t *)(te + 2)];
        if (page < 0 || cl < 0) continue;
        const uint32_t pageHi = texpageAttr((unsigned)page) << 16;
        const uint32_t clutHi = clutAttr((unsigned)cl) << 16;
        const uint8_t *baseV = vtx->data + (s_h.fv + fv) * kVtxBytes;
        const unsigned countV = nv > 64 ? 64 : nv;
        if (!mixedPal) bind(pi);

        const uint32_t *vk = reinterpret_cast<const uint32_t *>(baseV); /* 12 B a point (pack_menus.py vtx12n) */
        unsigned k = 0;
#ifdef __mips__
        if (!mixedPal && countV) {
            /* the loop below for a limb with one matrix (a figure has 2,700 points): straight into the GTE, and what does
             * not need its answer while it works */
            Pt *o = pt, *const oEnd = pt + countV;
            const uint32_t *v = vk;
            uint32_t x, y, z;
            asm volatile(
                ".set push\n\t.set noreorder\n"
                "1:\n\t"
                "lwc2 $0, 0(%[v])\n\t"
                "lwc2 $1, 4(%[v])\n\t"
                "lhu %[x], 8(%[v])\n\t"
                "addiu %[v], %[v], 12\n\t"
                "cop2 0x0480012\n\t"
                "sw %[x], 8(%[o])\n\t"
                "sw $zero, 12(%[o])\n\t"
                "mfc2 %[x], $25\n\t"
                "mfc2 %[y], $26\n\t"
                "mfc2 %[z], $27\n\t"
                "sra %[x], %[x], 8\n\t"
                "sra %[y], %[y], 8\n\t"
                "andi %[x], %[x], 0xffff\n\t"
                "sll %[y], %[y], 16\n\t"
                "or %[x], %[x], %[y]\n\t"
                "sra %[z], %[z], 8\n\t"
                "sw %[x], 0(%[o])\n\t"
                "sw %[z], 4(%[o])\n\t"
                "addiu %[o], %[o], 16\n\t"
                "bne %[o], %[e], 1b\n\t"
                "nop\n\t"
                ".set pop"
                : [v] "+r"(v), [o] "+r"(o), [x] "=&r"(x), [y] "=&r"(y), [z] "=&r"(z)
                : [e] "r"(oEnd)
                : "memory");
            k = countV;
        }
#endif
        for (; k < countV; k++, vk += 3) {
            const uint32_t w1 = vk[1], w2 = vk[2];
            Pt &o = pt[k];
            if (mixedPal) bind((w1 >> 16) & 0xffu); /* the byte after it is the normal's x */
            write<Register::VXY0, Unsafe>(vk[0]);
            write<Register::VZ0, Safe>(w1);
            Kernels::rtv0tr();
            const int32_t sx = (int32_t)readRaw<Register::MAC1>() >> 8;
            const int32_t sy = (int32_t)readRaw<Register::MAC2>() >> 8;
            o.sxy = (int32_t)((uint32_t)(uint16_t)sx | (uint32_t)sy << 16);
            o.sz = (int32_t)readRaw<Register::MAC3>() >> 8;
            o.uv = w2 & 0xffffu;
            o.shade = lit && mixedPal ? lightOf(w1, w2) : 0u; /* (the light matrix is the point's own now) */
        }

        const uint32_t *fw = reinterpret_cast<const uint32_t *>(fac->data + (s_h.ff + ff) * 8u);
        for (unsigned fi = 0; fi < nf; fi++, fw += 2) {
            const uint32_t ix = fw[1];
            const bool quad = (fw[0] & 0xffu) == 4u;
            Pt &a = pt[ix & 63u], &b = pt[(ix >> 8) & 63u], &c = pt[(ix >> 16) & 63u];
            Pt &e = quad ? pt[(ix >> 24) & 63u] : c;
            if (cull) {
                /* Ortho screen Y flips handedness: d.cull == 2 (CULL_BACK) culls cross >= 0; d.cull == 1 (CULL_FRONT) culls cross <= 0. */
                auto area = [](const Pt &p0, const Pt &p1, const Pt &p2) -> int32_t {
#ifdef __mips__
                    int32_t v;
                    asm volatile(
                        "lwc2 $12, %1\n\tlwc2 $13, %2\n\tlwc2 $14, %3\n\tnop\n\tnop\n\tcop2 0x1400006\n\tmfc2 %0, $24\n\tnop"
                        : "=r"(v) : "m"(p0.sxy), "m"(p1.sxy), "m"(p2.sxy));
                    return v;
#else
                    write<Register::SXY0, Unsafe>((uint32_t)p0.sxy);
                    write<Register::SXY1, Unsafe>((uint32_t)p1.sxy);
                    write<Register::SXY2, Safe>((uint32_t)p2.sxy);
                    Kernels::nclip();
                    return (int32_t)readRaw<Register::MAC0>();
#endif
                };
                int32_t cross = area(a, b, c);
                bool culled = (cull == 2u) ? (cross >= 0) : (cross <= 0);
                if (culled && quad) {
                    cross = area(b, e, c);
                    culled = (cull == 2u) ? (cross >= 0) : (cross <= 0);
                }
                if (culled) continue;
            }
            int rel = (a.sz + b.sz + c.sz + e.sz) >> 2;
            if (rel < 0) rel = 0;
            else if (rel > otRange) rel = otRange;
            const uint32_t words = lit ? (quad ? 12u : 9u) : (quad ? 9u : 7u);
            if (wEnd - w < (int)words + 1) {
                full = true;
                break;
            }
            uint32_t *const o = otBase + rel;
            uint32_t *const p = w;
            w += words + 1u;
            prims++;
            p[0] = words << 24 | (*o & 0xffffffu);
            *o = (uint32_t)(uintptr_t)p & 0xffffffu;
            if (lit) {
                /* the light of a point is computed when the first face in sight needs it: half the faces look away */
                auto shade = [&](Pt &q) {
                    if (!q.shade) {
                        const uint32_t *v = reinterpret_cast<const uint32_t *>(baseV) + (unsigned)(&q - pt) * 3u;
                        q.shade = lightOf(v[1], v[2]);
                    }
                    return q.shade;
                };
                p[1] = ((quad ? 0x3B000000u : 0x33000000u) | (semi ? 0x02000000u : 0u)) + shade(a); /* (+ the 1 of bit 24) */
                p[2] = (uint32_t)a.sxy; p[3] = clutHi | a.uv;
                p[4] = shade(b); p[5] = (uint32_t)b.sxy; p[6] = pageHi | b.uv;
                p[7] = shade(c); p[8] = (uint32_t)c.sxy; p[9] = c.uv;
                if (quad) {
                    p[10] = shade(e); p[11] = (uint32_t)e.sxy; p[12] = e.uv;
                }
            } else {
                p[1] = quad ? cmdQuad : cmdTri;
                p[2] = (uint32_t)a.sxy; p[3] = clutHi | a.uv;
                p[4] = (uint32_t)b.sxy; p[5] = pageHi | b.uv;
                p[6] = (uint32_t)c.sxy; p[7] = c.uv;
                if (quad) {
                    p[8] = (uint32_t)e.sxy; p[9] = e.uv;
                }
            }
        }
        if (full) break;
    }
    const uint32_t end = (uint32_t)(w - cf.arena);
    cf.prims = prims;
    cf.words = end - cf.used - prims;
    cf.used = end;
    chainFastEnd(cf);
}

void pm1GetPlayerDani(const uint8_t **out, uint32_t *outSz) {
    if (out) *out = s_pl.ok ? s_pl.dani : nullptr;
    if (outSz) *outSz = s_pl.ok ? s_pl.daniSz : 0u;
}
void pm1GetPlayerDvis(const uint8_t **out, uint32_t *outSz) {
    if (out) *out = s_pl.ok ? s_pl.dvis : nullptr;
    if (outSz) *outSz = s_pl.ok ? s_pl.dvisSz : 0u;
}

#if SR_MODEL_BENCH
/* Secondary bank for per-zone 3D stage gimmicks (Z<N>GMK.PAK: 0..2 models, 1 VRAM page at (960,256), CLUT row 506). */
struct GmkBank {
    Section sec[12];
    unsigned nsec;
    Header models[4];
    char names[4][16];
    unsigned nmodels;
    uint16_t pageX, pageY, clutY;
    bool ok;
};
static GmkBank s_gmk;

static const Section *gmkSec(const char *t) {
    for (unsigned i = 0; i < s_gmk.nsec; i++)
        if (s_gmk.sec[i].tag[0] == t[0] && s_gmk.sec[i].tag[1] == t[1] &&
            s_gmk.sec[i].tag[2] == t[2] && s_gmk.sec[i].tag[3] == t[3])
            return &s_gmk.sec[i];
    return nullptr;
}

void pm1ClearGmk() { memset(&s_gmk, 0, sizeof(s_gmk)); }

__attribute__((optimize("Os"))) bool pm1LoadGmkFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resDst, uint32_t resCap,
                      uint8_t *scratch32k, uint32_t *outResEnd) {
    memset(&s_gmk, 0, sizeof(s_gmk));
    if (outResEnd) *outResEnd = 0;
    if (!resDst || !scratch32k || pakSize < 2048) return false;
    if (!sr_cdReadBlocking(pakLba, 1, scratch32k)) return false;
    if (scratch32k[0] != 'R' || scratch32k[1] != 'P' || scratch32k[2] != 'A' || scratch32k[3] != 'K') return false;

    const unsigned n = le16(scratch32k + 6);
    uint32_t resEnd = 0, pgOff = 0, pgLen = 0, plOff = 0, plLen = 0;
    for (unsigned i = 0; i < n && 32u + (i + 1u) * 16u <= 2048u; i++) {
        const uint8_t *e = scratch32k + 32u + i * 16u;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if (off > pakSize || len > pakSize - off) return false;
        if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && e[3] == 'G') { pgOff = off; pgLen = len; }
        else if (e[0] == 'M' && e[1] == 'T' && e[2] == 'P' && e[3] == 'L') { plOff = off; plLen = len; }
        else if (off + len > resEnd) resEnd = off + len;
    }
    if (resEnd == 0) return true; /* Zone 7 has 0 3D stage gimmick models */
    const uint32_t resAligned = (resEnd + 2047u) & ~2047u;
    if (resAligned > resCap) return false;
    if (!sr_cdReadBlocking(pakLba, resAligned >> 11, resDst)) return false;

    s_gmk.nsec = 0;
    for (unsigned i = 0; i < n && s_gmk.nsec < 12; i++) {
        const uint8_t *e = resDst + 32u + i * 16u;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if (off + len <= resEnd) {
            for (int k = 0; k < 4; k++) s_gmk.sec[s_gmk.nsec].tag[k] = (char)e[k];
            s_gmk.sec[s_gmk.nsec].data = resDst + off;
            s_gmk.sec[s_gmk.nsec].size = len;
            s_gmk.nsec++;
        }
    }
    const Section *mh = gmkSec("MDLH");
    if (!mh || mh->size < 64) return false;
    s_gmk.nmodels = mh->size / 64u;
    if (s_gmk.nmodels > 4) s_gmk.nmodels = 4;
    for (unsigned i = 0; i < s_gmk.nmodels; i++) {
        const uint8_t *d = mh->data + i * 64u;
        memcpy(s_gmk.names[i], d + 4, 16);
        s_gmk.names[i][15] = 0;
        Header &m = s_gmk.models[i];
        m.shift = d[20];
        m.nj = le16(d + 22); m.np = le16(d + 24); m.nm = le16(d + 26);
        m.nt = le16(d + 28); m.nl = le16(d + 30); m.nv = le16(d + 32); m.nf = le16(d + 34);
        m.fj = le32(d + 36); m.fp = le32(d + 40); m.fm = le32(d + 44); m.ft = le32(d + 48);
        m.fl = le32(d + 52); m.fv = le32(d + 56); m.ff = le32(d + 60);
    }

    s_gmk.pageX = 960;
    s_gmk.pageY = 256;
    s_gmk.clutY = 506;
    if (pgLen >= kPageBytes) {
        if (!sr_cdReadBlocking(pakLba + (pgOff >> 11), 16, scratch32k)) return false;
        sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k),
                               {.pos = {{.x = (int16_t)s_gmk.pageX, .y = (int16_t)s_gmk.pageY}},
                                .size = {{.w = 64, .h = 256}}});
        SR_DBG(sr_dbgVramMark((int)s_gmk.pageX, (int)s_gmk.pageY, 64, 256));
    }
    if (plLen >= kClutBytes) {
        const uint32_t clSec = (plLen + 2047u) >> 11;
        if (clSec == 0 || clSec > 16 || !sr_cdReadBlocking(pakLba + (plOff >> 11), clSec, scratch32k)) return false;
        const unsigned nc = plLen / kClutBytes;
        for (unsigned i = 0; i < nc && i < 20u; i++) {
            sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k + i * kClutBytes),
                                   {.pos = {{.x = (int16_t)(i * 16u), .y = (int16_t)s_gmk.clutY}},
                                    .size = {{.w = 16, .h = 1}}});
            SR_DBG(sr_dbgVramMark((int)(i * 16u), (int)s_gmk.clutY, 16, 1));
        }
    }
    if (outResEnd) *outResEnd = resAligned;
    s_gmk.ok = true;
    return true;
}

/* Render one 3D stage gimmick from s_gmk (StageObj_LoadModelSimple: Wheel2D, Hand2d, GmkTable,
 * CraneSlide, Crane, Glider, RopeC). `shapes`: the parts the object shows (ObjModelView.shapes; the packer put each
 * limb's DS shape in its last field). `offaxis` (disp_flags 0x200): seen from its own middle, else from the
 * view's (om_place: dcm_camera_stage). */
static void emitGmkModel(unsigned mIdx, int screenX, int screenY, int hFocal, int zShift, int32_t cz,
                         const int32_t rot[9], uint32_t shapes, bool offaxis) {
    const Section *lim = gmkSec("MLIM"), *vtx = gmkSec("MVTX"), *fac = gmkSec("MFAC"),
                  *mat = gmkSec("MMAT"), *tex = gmkSec("MTEX");
    if (!lim || !vtx || !fac || !mat || !tex || mIdx >= s_gmk.nmodels) return;
    const Header &mh = s_gmk.models[mIdx];

    int32_t m[12];
    m[0] = rot[0]; m[1] = rot[3]; m[2] = rot[6];
    m[3] = rot[1]; m[4] = rot[4]; m[5] = rot[7];
    m[6] = rot[2]; m[7] = rot[5]; m[8] = rot[8];
    m[9] = 0;      m[10] = 0;     m[11] = 0;
    int ofx = screenX + 160, ofy = screenY + 120;
    if (!offaxis) { /* the place in model units (1 px = 4096 / 0x34cc = 1241 / 4096), y up */
        const int midY = g_srViewH / 2;
        m[9] = (ofx - 160) * 1241;
        m[10] = (midY - ofy) * 1241;
        ofx = 160;
        ofy = midY;
    }

    uint32_t gteMat[8];
    packGteMat(gteMat, m, mh.shift, zShift, cz);
    gteLoadFast(gteMat);
    write<Register::OFX>((uint32_t)ofx << 16);
    write<Register::OFY>((uint32_t)ofy << 16);
    write<Register::H>((uint32_t)hFocal);

#if SR_LIMB_ASM /* the player's loop (limb_hot.S); every part of these models is textured and opaque (pack_zone_gmk.py) */
    ChainFast cf;
    chainFastBegin(cf);
    SrLimbDrawArgs da = {};
    da.arena = cf.arena;
    da.ot = cf.ot;
    da.used = cf.used;
    da.cap = cf.cap;
    da.zShift = 8;
    da.tintRgb = 0x00808080u;
    da.near = limbIsNear(gteMat);
    da.pageHi = ((uint32_t)(s_gmk.pageX / 64u) | (s_gmk.pageY ? (1u << 4) : 0u)) << 16;
    for (unsigned li = 0; li < mh.nl; li++) {
        const uint8_t *le = lim->data + (mh.fl + li) * 16u;
        if (!((shapes >> (le[14] & 31u)) & 1u)) continue;
        const uint8_t *me = mat->data + (mh.fm + le[10]) * 28u;
        const unsigned ti = le16(me), cull = le16(me + 2) & (kMfCullBack | kMfCullFront);
        if (ti >= mh.nt) continue;
        da.clutHi = (((uint32_t)s_gmk.clutY << 6) | le16(tex->data + (mh.ft + ti) * 12u + 2)) << 16;
        da.verts = vtx->data + (mh.fv + le16(le + 2)) * kVtxBytes;
        da.nv = le16(le + 4);
        da.faces = fac->data + (mh.ff + le16(le + 6)) * 8u;
        da.nf = le16(le + 8);
        da.cullMode = cull == kMfCullBack ? 1u : cull == kMfCullFront ? 2u : 0u;
        srLimbDraw(&da);
    }
    cf.used = da.used;
    cf.prims = da.prims;
    cf.words = da.words;
    chainFastEnd(cf);
#endif
}

/* Render a StageObj_LoadModelSimple 3D effect model (eff_barrier / eff_magnet):
 * supports both textured and untextured flat-shaded materials + PS1 semi-transparency. */
static void emitEffectModel(int screenX, int screenY, int hFocal, int zShift, int32_t cz,
                            const int32_t rot[9], uint32_t visMask) {
    const Section *lim = sec("MLIM"), *vtx = sec("MVTX"), *fac = sec("MFAC"),
                  *mat = sec("MMAT"), *tex = sec("MTEX");
    if (!lim || !vtx || !fac || !mat) return;

    /* Transpose row-vector rot[9] into column-vector 3x4 with zero translation (shape-local origin). */
    int32_t m[12];
    m[0] = rot[0]; m[1] = rot[3]; m[2] = rot[6];
    m[3] = rot[1]; m[4] = rot[4]; m[5] = rot[7];
    m[6] = rot[2]; m[7] = rot[5]; m[8] = rot[8];
    m[9] = 0;      m[10] = 0;     m[11] = 0;

    uint32_t gteMat[8];
    packGteMat(gteMat, m, s_h.shift, zShift, cz);
    gteLoadFast(gteMat);
    write<Register::OFX>((uint32_t)(screenX + 160) << 16);
    write<Register::OFY>((uint32_t)(screenY + 120) << 16);
    write<Register::H>((uint32_t)hFocal);

    for (unsigned li = 0; li < s_h.nl; li++) {
        const uint8_t *le = lim->data + (s_h.fl + li) * 16;
        const unsigned vis = le[11];
        if (vis < 32 && !((visMask >> vis) & 1u)) continue;

        const unsigned fv = *(const uint16_t *)(le + 2), nv = *(const uint16_t *)(le + 4);
        const unsigned ff = *(const uint16_t *)(le + 6), nf = *(const uint16_t *)(le + 8);
        const unsigned material = le[10];
        const uint8_t *me = mat->data + (s_h.fm + material) * 28;
        const unsigned ti = *(const uint16_t *)me;
        const uint16_t mflags = *(const uint16_t *)(me + 2);
        if (mflags & 0x80u) continue; /* MF_WIREFRAME (alpha == 0) */

        const bool semiTrans = (mflags & 0x10u) != 0; /* MF_TRANSLUCENT */
        const bool hasTex = (ti < s_h.nt) && tex;
        uint32_t pageHi = 0, clutHi = 0, flatBgr = 0x00808080u;
        if (hasTex) {
            const uint8_t *te = tex->data + (s_h.ft + ti) * 12;
            const int16_t page = s_pageMap[te[0]], cl = s_clutMap[*(const uint16_t *)(te + 2)];
            if (page < 0 || cl < 0) continue;
            /* ABR = 0 (0.5*B + 0.5*F) for clean translucent energy bubble over Sonic. */
            pageHi = texpageAttr((unsigned)page) << 16;
            clutHi = clutAttr((unsigned)cl) << 16;
        } else {
            const uint32_t diff = le32(me + 4);
            const uint32_t r = (diff >> 16) & 0xFFu;
            const uint32_t g = (diff >> 8) & 0xFFu;
            const uint32_t b = diff & 0xFFu;
            flatBgr = (b << 16) | (g << 8) | r;
        }

        const uint8_t *baseV = vtx->data + (s_h.fv + fv) * kVtxBytes;
        const unsigned countV = nv > 64 ? 64 : nv;
        const bool cullBack = (mflags & kMfCullBack) != 0;
        const bool cullFront = (mflags & kMfCullFront) != 0;
        /* Keep untextured shield rings visible from both sides as they spin 360 deg around the player. */
        const unsigned cullMode = !hasTex ? 0u : ((cullBack && !cullFront) ? 1u : ((cullFront && !cullBack) ? 2u : 0u));

#if SR_LIMB_ASM
        if (hasTex) { /* the player's loop (limb_hot.S) */
            ChainFast cf;
            chainFastBegin(cf);
            SrLimbDrawArgs da = {};
            da.verts = baseV;
            da.faces = fac->data + (s_h.ff + ff) * 8;
            da.nv = countV;
            da.nf = nf;
            da.pageHi = pageHi;
            da.clutHi = clutHi;
            da.cullMode = cullMode;
            da.arena = cf.arena;
            da.ot = cf.ot;
            da.used = cf.used;
            da.cap = cf.cap;
            da.zShift = 8;
            da.tintRgb = semiTrans ? 0x02808080u : 0x00808080u; /* 2C -> 2E */
            da.near = limbIsNear(gteMat);
            srLimbDraw(&da);
            cf.used = da.used;
            cf.prims = da.prims;
            cf.words = da.words;
            chainFastEnd(cf);
            continue;
        }
#endif

        for (unsigned k = 0; k < countV; k++) {
            const uint8_t *vk = baseV + k * kVtxBytes;
            write<Register::VXY0>((uint32_t)le16(vk) | ((uint32_t)le16(vk + 2) << 16));
            write<Register::VZ0>(le16(vk + 4));
            asm volatile("nop\nnop" ::: "memory");
            Kernels::rtps();
            s_rec[k].sxy = (int32_t)readRaw<Register::SXY2>();
            s_rec[k].sz = (int32_t)(uint16_t)readRaw<Register::SZ3>();
            s_uv[k] = le16(vk + 8);
        }

        for (unsigned fi = 0; fi < nf; fi++) {
            const uint8_t *fe = fac->data + (s_h.ff + ff + fi) * 8;
            const unsigned n = fe[0] == 4 ? 4 : 3;
            const unsigned i0 = fe[4], i1 = fe[5], i2 = fe[6];
            if (s_rec[i0].sz < 16 || s_rec[i1].sz < 16 || s_rec[i2].sz < 16) continue;
            const unsigned i3 = (n == 4) ? fe[7] : i2;
            if (n == 4 && s_rec[i3].sz < 16) continue;
            const int32_t sxy0 = s_rec[i0].sxy, sxy1 = s_rec[i1].sxy, sxy2 = s_rec[i2].sxy;
            if (cullMode) {
                const int x0 = (int16_t)sxy0, y0 = sxy0 >> 16;
                const int x1 = (int16_t)sxy1, y1 = sxy1 >> 16;
                const int x2 = (int16_t)sxy2, y2 = sxy2 >> 16;
                const int cross1 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                bool cull = (cullMode == 1) ? (cross1 >= 0) : (cross1 <= 0);
                if (cull && n == 4) {
                    const int32_t sxy3 = s_rec[i3].sxy;
                    const int x3 = (int16_t)sxy3, y3 = sxy3 >> 16;
                    const int cross2 = (x3 - x1) * (y2 - y1) - (y3 - y1) * (x2 - x1);
                    cull = (cullMode == 1) ? (cross2 >= 0) : (cross2 <= 0);
                }
                if (cull) continue;
            }
            const int dz = (s_rec[i0].sz + s_rec[i1].sz + s_rec[i2].sz + s_rec[i3].sz) >> 2;
            int b = 160 + (dz >> 6);
            if (b < 160) b = 160;
            else if (b > 860) b = 860;
            if (hasTex) {
                if (n == 4) {
                    uint32_t *p = chainPrim(9, b);
                    if (!p) break;
                    p[0] = semiTrans ? 0x2E808080u : 0x2C808080u;
                    p[1] = (uint32_t)sxy0;          p[2] = clutHi | s_uv[i0];
                    p[3] = (uint32_t)sxy1;          p[4] = pageHi | s_uv[i1];
                    p[5] = (uint32_t)sxy2;          p[6] = s_uv[i2];
                    p[7] = (uint32_t)s_rec[i3].sxy; p[8] = s_uv[i3];
                } else {
                    uint32_t *p = chainPrim(7, b);
                    if (!p) break;
                    p[0] = semiTrans ? 0x26808080u : 0x24808080u;
                    p[1] = (uint32_t)sxy0; p[2] = clutHi | s_uv[i0];
                    p[3] = (uint32_t)sxy1; p[4] = pageHi | s_uv[i1];
                    p[5] = (uint32_t)sxy2; p[6] = s_uv[i2];
                }
            } else {
                if (n == 4) {
                    uint32_t *p = chainPrim(6, b);
                    if (!p) break;
                    p[0] = 0xE1000200u; /* DR_TPAGE: ABR=0 (50/50 semi-trans), DFE=1 */
                    p[1] = (semiTrans ? 0x2A000000u : 0x28000000u) | flatBgr;
                    p[2] = (uint32_t)sxy0;
                    p[3] = (uint32_t)sxy1;
                    p[4] = (uint32_t)sxy2;
                    p[5] = (uint32_t)s_rec[i3].sxy;
                } else {
                    uint32_t *p = chainPrim(5, b);
                    if (!p) break;
                    p[0] = 0xE1000200u;
                    p[1] = (semiTrans ? 0x22000000u : 0x20000000u) | flatBgr;
                    p[2] = (uint32_t)sxy0;
                    p[3] = (uint32_t)sxy1;
                    p[4] = (uint32_t)sxy2;
                }
            }
        }
    }
}

/* The magnet shield's layers turn once a frame: `advance` on the first view that draws the player. */
struct MagnetSpin { uint16_t a, b, c; uint32_t frame; };
static MagnetSpin s_magSpin[2];
static void drawMagnet(const DcPlayer *p, int32_t camX, int32_t camY, bool advance);

void pm1DrawObjectModels(const DcPlayer *p, int32_t camX, int32_t camY, const DcPlayer *p2, bool advance) {
    if (!s_plv[0].ok || s_nmodels < 3) return;

    /* 1. Active ObjModelView instances from Dreamcast objects (Barrier + all 9 3D stage gimmicks). */
    const int n = objects_model_count();
    for (int i = 0; i < n; i++) {
        ObjModelView v;
        if (!objects_model_get(i, &v) || !v.visible || !v.model) continue;
        if (strcmp(v.model, "mod__eff_barrier__eff_barrier") == 0) {
            pm1Select(2);
            /* Map Barrier shape bitmask (v.shapes) to eff_barrier vis_node bits:
             * shape 0 -> vis 1, shape 1 -> vis 2 (stripped wireframe), shape 2 -> vis 3, shapes 3..5 -> vis 4. */
            uint32_t visMask = 0;
            if (v.shapes & 0x01u) visMask |= (1u << 1);
            if (v.shapes & 0x04u) visMask |= (1u << 3);
            if (v.shapes & 0x38u) visMask |= (1u << 4);
            if (!visMask) continue;

            const int sx = (int)((v.x >> 8) - camX - 160);
            const int sy = (int)((v.y >> 8) - camY - 120);
            if (sx < -224 || sx > 224 || sy < -184 || sy > g_srViewH - 56) continue;

            int32_t ident[9] = {4096, 0, 0, 0, 4096, 0, 0, 0, 4096};
            const int32_t *rot = v.mtx ? v.mtx : ident;
            const int zShift = (s_h.shift > 9) ? (int)(s_h.shift - 9) : 0;
            const int effShift = (int)s_h.shift - zShift;
            const int32_t cz = (int32_t)(((uint32_t)kStageZMilli << effShift) / 1000u);
            emitEffectModel(sx, sy, kStageH, zShift, cz, rot, visMask);
            continue;
        }
        if (!s_gmk.ok) continue;
        /* Extract short model name after last "__" (e.g. "mod__gmk_wheel__gmk_wheel" -> "gmk_wheel"). */
        const char *shortName = v.model;
        for (const char *q = v.model; q[0] && q[1]; q++)
            if (q[0] == '_' && q[1] == '_') shortName = q + 2;
        int mIdx = -1;
        for (unsigned k = 0; k < s_gmk.nmodels; k++) {
            if (strcmp(s_gmk.names[k], shortName) == 0) { mIdx = (int)k; break; }
        }
        if (mIdx < 0) continue;

        /* Build scaled row-vector rotation relative to PM_SCALE (0x34cc = 13516):
         * matches om_place() v' = v * S * R + T with stage camera dist = 166.277 DS px. */
        int32_t ident[9] = {4096, 0, 0, 0, 4096, 0, 0, 0, 4096};
        const int32_t *baseM = v.mtx ? v.mtx : ident;
        int32_t scaledM[9];
        for (int row = 0; row < 3; row++) {
            const int32_t sc = v.scale ? ((v.scale[row] * 4096) / 0x34cc) : 1241;
            scaledM[row * 3 + 0] = (baseM[row * 3 + 0] * sc) >> 12;
            scaledM[row * 3 + 1] = (baseM[row * 3 + 1] * sc) >> 12;
            scaledM[row * 3 + 2] = (baseM[row * 3 + 2] * sc) >> 12;
        }

        const Header &mh = s_gmk.models[mIdx];
        const int zShift = (mh.shift > 9) ? (int)(mh.shift - 9) : 0;
        const int effShift = (int)mh.shift - zShift;
        int32_t zMilli = kStageZMilli - (((v.z >> 8) * 1000 * 4096) / 0x34cc);
        if (zMilli < 8000) zMilli = 8000;
        const int32_t cz = (int32_t)(((uint32_t)zMilli << effShift) / 1000u);

        const int reps = v.reps > 0 ? v.reps : 1;
        for (int rep = 0; rep < reps; rep++) {
            const int sx = (int)((v.x >> 8) - camX - 160);
            const int sy = (int)(((v.y + rep * v.rep_dy) >> 8) - camY - 120);
            if (sx < -280 || sx > 280 || sy < -240 || sy > g_srViewH) continue;
            emitGmkModel((unsigned)mIdx, sx, sy, kStageH, zShift, cz, scaledM, v.shapes, v.persp != 0);
        }
    }

    drawMagnet(p, camX, camY, advance);
    if (p2) drawMagnet(p2, camX, camY, advance);
}

/* 2. Magnet shield (p->pf & 0x20000000, item box kind 7): 1:1 Magnet_State_Main.c 3-layer rotation. */
static void drawMagnet(const DcPlayer *p, int32_t camX, int32_t camY, bool advance) {
    if (p && (p->pf & 0x20000000u) && !(p->disp_flags & 0x20u) && s_nmodels >= 4) {
        MagnetSpin &mg = s_magSpin[p == s_plv[1].who ? 1 : 0];
        if (advance) {
            if ((mg.frame & 7u) == 0) {
                mg.a = (uint16_t)(mg.a + 0x2aaau);
                mg.b = (uint16_t)(mg.b * 0x41c6u + 0x3039u);
            }
            mg.c = (uint16_t)((mg.c + 0x600u) & 0x7fffu);
            mg.frame++;
        }

        const int sx = (int)((p->x >> 8) - camX - 160);
        const int sy = (int)((p->y >> 8) - camY - 120);
        if (sx >= -224 && sx <= 224 && sy >= -184 && sy <= g_srViewH - 56) {
            pm1Select(3);
            const int zShift = (s_h.shift > 9) ? (int)(s_h.shift - 9) : 0;
            const int effShift = (int)s_h.shift - zShift;
            const int32_t cz = (int32_t)(((uint32_t)kStageZMilli << effShift) / 1000u);

            int32_t r[9], ry[9], rz[9];
            /* Group 1 (vis 2, 3, 4): RotZ(mg.a) */
            {
                const int32_t s = dcp_sin(mg.a), c = dcp_cos(mg.a);
                r[0] = c; r[1] = s; r[2] = 0;
                r[3] = -s; r[4] = c; r[5] = 0;
                r[6] = 0; r[7] = 0; r[8] = 4096;
                emitEffectModel(sx, sy, kStageH, zShift, cz, r, (1u << 2) | (1u << 3) | (1u << 4));
            }
            /* Group 2 (vis 1): RotZ(mg.b) */
            {
                const int32_t s = dcp_sin(mg.b), c = dcp_cos(mg.b);
                r[0] = c; r[1] = s; r[2] = 0;
                r[3] = -s; r[4] = c; r[5] = 0;
                r[6] = 0; r[7] = 0; r[8] = 4096;
                emitEffectModel(sx, sy, kStageH, zShift, cz, r, (1u << 1));
            }
            /* Group 3 (vis 5, 6): RotY(-mg.c) * RotZ(-22.5 deg) */
            {
                const int32_t sy_ = dcp_sin((uint16_t)(-(int32_t)mg.c));
                const int32_t cy_ = dcp_cos((uint16_t)(-(int32_t)mg.c));
                ry[0] = cy_; ry[1] = 0; ry[2] = -sy_;
                ry[3] = 0;   ry[4] = 4096; ry[5] = 0;
                ry[6] = sy_; ry[7] = 0; ry[8] = cy_;
                rz[0] = 3784; rz[1] = -1567; rz[2] = 0;
                rz[3] = 1567; rz[4] = 3784;  rz[5] = 0;
                rz[6] = 0;    rz[7] = 0;     rz[8] = 4096;
                mul3x3(r, ry, rz);
                emitEffectModel(sx, sy, kStageH, zShift, cz, r, (1u << 5) | (1u << 6));
            }
        }
    }
}
#else
__attribute__((optimize("Os"))) bool pm1LoadGmkFromCd(uint32_t, uint32_t, uint8_t *, uint32_t, uint8_t *, uint32_t *) { return false; }
void pm1ClearGmk() {}
void pm1DrawObjectModels(const DcPlayer *, int32_t, int32_t, const DcPlayer *, bool) {}
#endif

#else
bool pm1PlayerAttach(DcPlayer *) { return false; }
void pm1PlayerSetAnim(DcPlayer *, int32_t) {}
void pm1PlayerSetSpeed(int32_t) {}
void pm1PlayerSetSlotSpeed(int32_t) {}
void pm1PlayerStep(DcPlayer *, int) {}
void pm1PlayerDraw(const DcPlayer *, int32_t, int32_t) {}
void pm1PlayerImages(uint32_t) {}
void pm1PlayerDrawBoss(const DcPlayer *) {}
void pm1GetPlayerDani(const uint8_t **out, uint32_t *outSz) { if (out) *out = nullptr; if (outSz) *outSz = 0; }
void pm1GetPlayerDvis(const uint8_t **out, uint32_t *outSz) { if (out) *out = nullptr; if (outSz) *outSz = 0; }
__attribute__((optimize("Os"))) bool pm1LoadGmkFromCd(uint32_t, uint32_t, uint8_t *, uint32_t, uint8_t *, uint32_t *) { return false; }
void pm1ClearGmk() {}
void pm1DrawObjectModels(const DcPlayer *, int32_t, int32_t, const DcPlayer *, bool) {}
__attribute__((section(".text.menusovl"))) bool pm1MenuAttach() { return false; }
int pm1MenuAnimFrames(int, int) { return 0; }
void pm1MenuDrawOrtho(const Pm1MenuDesc &) {}
#endif

}  // namespace sr

/* P12: Integer Q12 PS1 GTE 3D Boss Camera, Model Runtime, Hurt-Blink CLUTs, and Pack Loader. */
#include "render/boss_ps1.hh"
#include "srbuild.h"

#include <stdint.h>
#include <string.h>
#include <common/syscalls/syscalls.h>
#include <psyqo/gpu.hh>
#include <psyqo/gte-kernels.hh>
#include <psyqo/gte-registers.hh>
#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "render/gte_mtx.hh"
#include "render/limb_hot.hh"
#include "render/pm1.hh"
#include "render/ps1_spr.hh"

extern "C" {
#include "boss/boss_internal.h"
}

extern psyqo::GPU *g_ps1GPU;


namespace {

using namespace sr;
using namespace psyqo::GTE;

constexpr uint32_t kPageBytes = 32768;
constexpr uint32_t kClutBytes = 32;
constexpr unsigned kMaxBossModels = 48;
constexpr unsigned kMaxMatOvr = 40;
constexpr unsigned kMaxBossPages = 12;
constexpr unsigned kMaxBossCluts = 138;
constexpr uint16_t kMfCullBack = 0x100u, kMfCullFront = 0x200u;
constexpr uint16_t kMfUvAnim = 0x1000u, kMfClearTex = 0x2000u; /* pack_boss.py: MF_UVANIM, MF_CLEARTEX */
constexpr unsigned kMaxMats = 64;                              /* the largest boss model has 58 */
constexpr unsigned kMaxLooks = 160;                            /* materials in a pack: the most is 143 */
constexpr int kBossZScaleBits = 3; /* 8 GTE units per DS pixel -> SZ3=16..44800 maps 2..5600 DS px */

struct Section { char tag[4]; const uint8_t *data; uint32_t size; };
struct MdlHeader {
    uint8_t shift;
    uint16_t nj, np, nm, nt, nl, nv, nf;
    uint32_t fj, fp, fm, ft, fl, fv, ff;
};

struct LocalJnt { int32_t t[3]; int32_t r[9]; int32_t s[3]; };

struct PalFree { dcm_mtx_t *ptr; uint16_t cap; };

/* what the material animations give one material at this frame (REG-147) */
struct MatState { uint8_t what, alpha, tex, pad; uint16_t dif, amb; int16_t a, d, e, f; };

/* Boss-lifetime work scratch (~28 KiB), allocated in OverlaySlot/PackArena only during boss fights
 * (zero .bss penalty on normal acts!). */
struct BossPs1Work {
    MdlHeader mdls[kMaxBossModels];
    dcm_header_t fakeHdr[kMaxBossModels];
    uint8_t hurtBlink[kMaxBossModels];
    uint32_t modelTint[kMaxBossModels];
    uint32_t modelCol[kMaxBossModels]; /* boss_model_set_colors: diffuse | ambient << 16 */
    uint16_t light[3], lightOn;         /* the stage lights (boss_ps1_set_lights) */
    uint16_t matClutOvr[kMaxBossModels][kMaxMatOvr];
    const BossModel *worldOwner;
    /* the poses put off in this picture's first step, with their animations as they were (boss_model_pose) */
    struct Later { const BossModel *m; BossAnmObj a, b; bool hasA, hasB; } later[24];
    uint8_t laterN, laterOf;
    PalFree palFree[48];
    uint32_t palFreeN;
    LocalJnt locA[64], locB[64];
    int32_t world[64][12];
    int32_t palMv[64][12];
    uint32_t gtePal[64][8];
    SrLimbRec rec[64];
    uint8_t modelAlpha[kMaxBossModels];  /* boss_ps1_set_alpha: 0..31, 0xff: the materials' own */
    MatState mat[kMaxMats];
    SrLimbLook look[kMaxLooks];          /* the looks of the models' materials, for srLimbRun (lookKeep) */
    uint32_t lookKey[kMaxBossModels][3]; /* what a model's looks were made from */
    uint8_t uvVerts[64 * kVtxBytes];     /* a limb whose uv moves, in one repeat of its texture; or a piece of a face */
    int32_t uvAt[64][2];
    /* the pack's sections every draw and every pose asks for (packSections) */
    struct { const Section *jnt, *pal, *mat, *tex, *lim, *vtx, *fac, *ball, *manm; } sec;
    /* world -> view and the four side planes, kept until the camera moves (viewReady) */
    bool viewReady;
    int32_t view[12], plane[4];
};
static BossPs1Work *s_w = nullptr;
static_assert(sizeof(void *) != 4 || sizeof(BossPs1Work) <= 36 * 1024, "ps1/heapcap.ld keeps 36 KiB for it after two overlays");
/* a light or a palette has changed: every look is made again */
static void looksDrop() {
    for (unsigned i = 0; i < kMaxBossModels; i++) s_w->lookKey[i][0] = ~0u;
}

/* Tiny resident B<N>.PAK state (< 512 B .bss) */
static Section s_sec[24];
static unsigned s_nsec = 0;
static unsigned s_nmdls = 0;
static uint16_t s_pageX[kMaxBossPages], s_pageY[kMaxBossPages];
static uint16_t s_clutX[kMaxBossCluts], s_clutY[kMaxBossCluts];
static unsigned s_npage = 0, s_nclut = 0;
static uint32_t s_whiteClutHi = 0, s_redClutHi = 0;
static bool s_pakReady = false;

/* Extra Boss streamed tail files (ZEXD/ZEXT/VSSH) cached LBA/size if present */
static uint32_t s_pakLba = 0;
struct TailFile { char tag[4]; uint32_t off, sz; };
static TailFile s_tails[6];
static unsigned s_ntails = 0;

/* Active integer Q12 LookAt camera (row vectors in DS pixel space; +X right, +Y up, +Z toward viewer) */
static int32_t s_camRot[9] = { 4096,0,0, 0,4096,0, 0,0,4096 }; /* rows = view axes x, y, z (Q12) */
static int32_t s_camEye[3] = { 0, 0, 166 << 12 };
static int s_camH = 208;
static int s_camOfx = 160;
static int s_camOfy = 120;

#define s_mdls      (s_w->mdls)
#define s_fakeHdr   (s_w->fakeHdr)
#define s_hurtBlink (s_w->hurtBlink)
#define s_locA      (s_w->locA)
#define s_locB      (s_w->locB)
#define s_world     (s_w->world)
#define s_gtePal    (s_w->gtePal)
#define s_rec       (s_w->rec)

inline __attribute__((always_inline)) uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline __attribute__((always_inline)) uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
__attribute__((noinline)) static const Section *findTag(uint32_t t) {
    for (const Section *s = s_sec, *end = s_sec + s_nsec; s < end; s++)
        if (*reinterpret_cast<const uint32_t *>(s->tag) == t) return s;
    return nullptr;
}
static inline __attribute__((always_inline)) const Section *findSec(const char *t) {
    return findTag((uint32_t)(uint8_t)t[0] | (uint32_t)(uint8_t)t[1] << 8 | (uint32_t)(uint8_t)t[2] << 16 | (uint32_t)(uint8_t)t[3] << 24);
}

__attribute__((noinline)) static void packSections() {
    s_w->sec = {findSec("MJNT"), findSec("MPAL"), findSec("MMAT"), findSec("MTEX"), findSec("MLIM"),
                findSec("MVTX"), findSec("MFAC"), findSec("MLBB"), findSec("MANM")};
}
static inline const auto &packSecs() {
    if (!s_w->sec.jnt) packSections();
    return s_w->sec;
}

static uint32_t isqrt32(uint32_t n) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= r + bit) { n -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

static uint64_t isqrt64(uint64_t n) {
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= r + bit) { n -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

static void normVecQ12(int32_t v[3]) {
    if ((((uint32_t)v[0] + 0x8000u) | ((uint32_t)v[1] + 0x8000u) | ((uint32_t)v[2] + 0x8000u)) < 0x10000u) { /* the same in 32 bits */
        const int32_t n = (int32_t)isqrt32((uint32_t)(v[0] * v[0]) + (uint32_t)(v[1] * v[1]) + (uint32_t)(v[2] * v[2]));
        if (n) {
            v[0] = v[0] * 4096 / n; v[1] = v[1] * 4096 / n; v[2] = v[2] * 4096 / n;
            return;
        }
    }
    uint64_t l2 = (uint64_t)((int64_t)v[0] * v[0] + (int64_t)v[1] * v[1] + (int64_t)v[2] * v[2]);
    uint64_t l = isqrt64(l2);
    if (l == 0) { v[0] = v[1] = 0; v[2] = 4096; return; }
    v[0] = (int32_t)(((int64_t)v[0] << 12) / (int64_t)l);
    v[1] = (int32_t)(((int64_t)v[1] << 12) / (int64_t)l);
    v[2] = (int32_t)(((int64_t)v[2] << 12) / (int64_t)l);
}

static inline void quatToRowsQ12(int32_t w, int32_t x, int32_t y, int32_t z, int32_t r[9]) {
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

static inline uint32_t texpageAttr(unsigned p) {
    if (p >= s_npage) p = 0;
    return (uint32_t)(s_pageX[p] / 64u) | (s_pageY[p] ? (1u << 4) : 0u);
}
static inline uint32_t clutAttr(unsigned c) {
    if (c >= s_nclut) c = 0;
    return ((uint32_t)s_clutY[c] << 6) | ((uint32_t)s_clutX[c] >> 4);
}

static inline void gteLoadFast(const uint32_t g[8]) {
    write<Register::R11R12>(g[0]);
    write<Register::R13R21>(g[1]);
    write<Register::R22R23>(g[2]);
    write<Register::R31R32>(g[3]);
    write<Register::R33>(g[4]);
    write<Register::TRX>(g[5]);
    write<Register::TRY>(g[6]);
    write<Register::TRZ>(g[7]);
}

/* Row-vector 4x3 Q12 matrix multiply: out = a * b (both stored as 12 fx32: r0[3], r1[3], r2[3], t[3]). */
static void mtx43MulQ12(int32_t out[12], const int32_t a[12], const int32_t b[12]) {
    const int32_t t0 = b[9], t1 = b[10], t2 = b[11];
    sr::mtx43Mul(out, a, a + 9, b);
    out[9] += t0; out[10] += t1; out[11] += t2;
}

/* a dcm_mtx_t holds twelve fx32 in its floats */
typedef int32_t __attribute__((may_alias)) MtxWord;
static_assert(sizeof(dcm_mtx_t) == 48, "a matrix is copied as twelve words");
__attribute__((noinline, optimize("O2"))) static void copyMtx(MtxWord *o, const MtxWord *w) {
    for (const MtxWord *end = o + 12; o < end; o += 4, w += 4) {
        const int32_t a = w[0], b = w[1], c = w[2], d = w[3];
        o[0] = a; o[1] = b; o[2] = c; o[3] = d;
    }
}
static inline void readDcmMtxFx(const dcm_mtx_t *m, int32_t out[12]) { copyMtx(out, reinterpret_cast<const MtxWord *>(m)); }
static inline void writeDcmMtxFx(dcm_mtx_t *m, const int32_t in[12]) { copyMtx(reinterpret_cast<MtxWord *>(m), in); }

/* Load bind locals for model mi from MJNT into dst[0..nj-1]. */
__attribute__((optimize("O2")))
static void loadBindLocals(unsigned mi, LocalJnt *dst) {
    const MdlHeader &mh = s_mdls[mi];
    /* a joint of the pack: its parent, then the fifteen words of a LocalJnt */
    static_assert(sizeof(LocalJnt) == 60, "a pack's joint is copied as it is");
    const int32_t *q = reinterpret_cast<const int32_t *>(packSecs().jnt->data + mh.fj * 64u) + 1;
    int32_t *o = dst->t;
    for (unsigned j = mh.nj > 64 ? 64 : mh.nj; j; j--, q++)
        for (const int32_t *end = o + 15; o < end; o += 5, q += 5) {
            const int32_t a = q[0], b = q[1], c = q[2], d = q[3], e = q[4];
            o[0] = a; o[1] = b; o[2] = c; o[3] = d; o[4] = e;
        }
}

/* Sample a packed DANI animation (pack_dani format from pack_player.py) into dst[0..nj-1]
 * (bind pose already loaded in dst). Supports any stride >= 1, Q11 trans, Q14 quat, Q12 mat/scale. */
__attribute__((optimize("O2")))
static void sampleDani(const uint8_t *dani, int animIdx, int frameInt, unsigned mi, LocalJnt *dst) {
    if (!dani) return;
    const uint16_t na = le16(dani + 0);
    if (animIdx < 0 || (unsigned)animIdx >= na) return;
    const uint32_t off = le32(dani + 4u + (unsigned)animIdx * 4u);
    if (off == 0) return;

    const uint8_t *ah = dani + off;
    const unsigned nf = le16(ah + 0);
    const unsigned aJoints = le16(ah + 2);
    const unsigned stride = le16(ah + 4);
    const unsigned ns = le16(ah + 6);
    if (nf == 0 || aJoints == 0 || ns == 0) return;

    int f = frameInt;
    if (f < 0) f = 0;
    if ((unsigned)f >= nf) f = (int)nf - 1;

    unsigned s0 = 0, s1 = 0, rem = 0, span = 1;
    if ((unsigned)f == nf - 1u || ns == 1u) {
        s0 = s1 = ns - 1u;
    } else if (stride <= 1u) {
        s0 = s1 = ((unsigned)f < ns) ? (unsigned)f : (ns - 1u);
    } else {
        s0 = (unsigned)f / stride;
        rem = (unsigned)f % stride;
        if (s0 >= ns - 1u) {
            s0 = s1 = ns - 1u;
            rem = 0;
        } else if (rem == 0) {
            s1 = s0;
        } else {
            s1 = s0 + 1u;
            const unsigned f0 = s0 * stride;
            const unsigned f1 = (s1 == ns - 1u) ? (nf - 1u) : (s1 * stride);
            span = (f1 > f0) ? (f1 - f0) : 1u;
            if (rem >= span) {
                s0 = s1;
                rem = 0;
                span = 1u;
            }
        }
    }
    const bool interp = (s0 != s1 && rem != 0);
    const int32_t wa = (int32_t)(span - rem);
    const int32_t wb = (int32_t)rem;
    const int32_t sp = (int32_t)span;

    const MdlHeader &mh = s_mdls[mi];
    const unsigned nj = mh.nj > 64 ? 64 : mh.nj;
    const unsigned lim = (aJoints < nj) ? aJoints : nj;
    /* flags bit 0: the compact form (pack_player.py pack_dani), 8-byte channels with offsets in halfwords. The Special
     * Stage packs use it; read as the 16-byte form it gave wild addresses (RV-88). */
    const bool compact = (le16(dani + 2) & 1u) != 0;
    const unsigned chSize = compact ? 8u : 16u;
    const uint8_t *chBase = ah + 8u;
    const uint8_t *pool = chBase + aJoints * chSize;

    /* three values of key s0 (moving), or of the only one: Q(12-shift) int16 -> Q12 int32 */
    auto vec = [&](int32_t *o, const uint8_t *keys, bool moving, unsigned shift) __attribute__((noinline)) {
        const int16_t *p = reinterpret_cast<const int16_t *>(keys + (moving ? s0 : 0u) * 6u);
        if (!moving || !interp) {
            o[0] = (int32_t)p[0] << shift; o[1] = (int32_t)p[1] << shift; o[2] = (int32_t)p[2] << shift;
            return;
        }
        const int16_t *q = reinterpret_cast<const int16_t *>(keys + s1 * 6u);
        for (unsigned k = 0; k < 3; k++) o[k] = (((int32_t)p[k] * wa + (int32_t)q[k] * wb) << shift) / sp;
    };
    for (unsigned j = 0; j < lim; j++) {
        const uint8_t *ch = chBase + j * chSize;
        unsigned tm, rm, sm, shifts;
        uint32_t to, ro, so;
        if (compact) {
            tm = ch[0] & 3u;
            sm = (ch[0] >> 2) & 3u;
            rm = ch[0] >> 4;
            shifts = ch[1];
            to = (uint32_t)le16(ch + 2) << 1;
            ro = (uint32_t)le16(ch + 4) << 1;
            so = (uint32_t)le16(ch + 6) << 1;
        } else {
            tm = ch[0];
            rm = ch[1];
            sm = ch[2];
            shifts = ch[3];
            to = le32(ch + 4);
            ro = le32(ch + 8);
            so = le32(ch + 12);
        }
        const unsigned tShift = (shifts & 0x0Fu) + 1u;
        const unsigned sShift = (shifts >> 4) & 0x0Fu;

        /* Translation, scale: adaptive Q(12-shift) int16[3] -> Q12 int32[3]; 0: the bind pose's, 1: none, 2: one, 3: a key a step */
        LocalJnt &d = dst[j];
        if (tm == 1u) d.t[0] = d.t[1] = d.t[2] = 0;
        else if (tm > 1u) vec(d.t, pool + to, tm == 3u, tShift);
        if (sm == 1u) d.s[0] = d.s[1] = d.s[2] = 4096;
        else if (sm > 1u) vec(d.s, pool + so, sm == 3u, sShift);

        /* Rotation: rm=1 identity, rm=2/3 Q14 unit quat (w,x,y,z), rm=4/5 Q12 3x3 row matrix */
        if (rm == 1u) {
            dst[j].r[0] = dst[j].r[4] = dst[j].r[8] = 4096;
            dst[j].r[1] = dst[j].r[2] = dst[j].r[3] = dst[j].r[5] = dst[j].r[6] = dst[j].r[7] = 0;
        } else if (rm == 2u || rm == 3u) {
            const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + ro + (rm == 3u ? s0 : 0u) * 8u);
            int32_t qw = p0[0], qx = p0[1], qy = p0[2], qz = p0[3];
            if (rm == 3u && interp) {
                const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + ro + s1 * 8u);
                int32_t w1 = p1[0], x1 = p1[1], y1 = p1[2], z1 = p1[3];
                if (qw * w1 + qx * x1 + qy * y1 + qz * z1 < 0) {
                    w1 = -w1; x1 = -x1; y1 = -y1; z1 = -z1;
                }
                qw = (qw * wa + w1 * wb) / sp;
                qx = (qx * wa + x1 * wb) / sp;
                qy = (qy * wa + y1 * wb) / sp;
                qz = (qz * wa + z1 * wb) / sp;
                const uint32_t len = isqrt32((uint32_t)(qw * qw + qx * qx + qy * qy + qz * qz));
                if (len > 0) {
                    qw = (qw * 16384) / (int32_t)len;
                    qx = (qx * 16384) / (int32_t)len;
                    qy = (qy * 16384) / (int32_t)len;
                    qz = (qz * 16384) / (int32_t)len;
                }
            }
            quatToRowsQ12(qw, qx, qy, qz, dst[j].r);
        } else if (rm == 4u || rm == 5u) {
            const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + ro + (rm == 5u ? s0 : 0u) * 18u);
            if (rm == 5u && interp) {
                const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + ro + s1 * 18u);
                for (int k = 0; k < 9; k++)
                    dst[j].r[k] = ((int32_t)p0[k] * wa + (int32_t)p1[k] * wb) / sp;
            } else {
                for (int k = 0; k < 9; k++)
                    dst[j].r[k] = p0[k];
            }
        }
    }
}

/* Blend s_locA and s_locB with Q12 weights ra, rb and Gram-Schmidt re-orthonormalize rows. */
static void blendLocalsQ12(LocalJnt *a, const LocalJnt *b, unsigned nj, fx32 ra, fx32 rb) {
    for (unsigned j = 0; j < nj; j++) {
        for (int k = 0; k < 3; k++) {
            a[j].t[k] = (int32_t)(((int64_t)a[j].t[k] * ra + (int64_t)b[j].t[k] * rb) >> 12);
            a[j].s[k] = (int32_t)(((int64_t)a[j].s[k] * ra + (int64_t)b[j].s[k] * rb) >> 12);
        }
        int32_t *r = a[j].r;
        for (int k = 0; k < 9; k++)
            r[k] = (int32_t)(((int64_t)r[k] * ra + (int64_t)b[j].r[k] * rb) >> 12);
        normVecQ12(&r[0]);
        int32_t dot = (int32_t)(((int64_t)r[0] * r[3] + (int64_t)r[1] * r[4] + (int64_t)r[2] * r[5]) >> 12);
        r[3] -= (int32_t)(((int64_t)dot * r[0]) >> 12);
        r[4] -= (int32_t)(((int64_t)dot * r[1]) >> 12);
        r[5] -= (int32_t)(((int64_t)dot * r[2]) >> 12);
        normVecQ12(&r[3]);
        r[6] = (int32_t)(((int64_t)r[1] * r[5] - (int64_t)r[2] * r[4]) >> 12);
        r[7] = (int32_t)(((int64_t)r[2] * r[3] - (int64_t)r[0] * r[5]) >> 12);
        r[8] = (int32_t)(((int64_t)r[0] * r[4] - (int64_t)r[1] * r[3]) >> 12);
    }
}

/* Build s_world[0..nj-1] (Si3d scaling rule) and optionally write palette matrices into outPal[0..np-1]. */
__attribute__((optimize("O2")))
__attribute__((optimize("O2")))
static void poseHierarchy(unsigned mi, const LocalJnt *loc, dcm_mtx_t *outPal) {
    const Section *jnt = packSecs().jnt, *pal = s_w->sec.pal;
    const MdlHeader &mh = s_mdls[mi];
    const unsigned nj = mh.nj > 64 ? 64 : mh.nj;
    int32_t acc[64][3], invAcc[64][3];
    bool one[64];

    for (unsigned j = 0; j < nj; j++) {
        const uint8_t *je = jnt->data + (mh.fj + j) * 64u;
        const int parent = (int16_t)le16(je + 0);
        const int32_t *t = loc[j].t;
        const int32_t *r = loc[j].r;
        const int32_t *sc = loc[j].s;
        const bool unit = (sc[0] >= 4092 && sc[0] <= 4100 &&
                           sc[1] >= 4092 && sc[1] <= 4100 &&
                           sc[2] >= 4092 && sc[2] <= 4100);
        int32_t *w = s_world[j];
        if (parent >= 0 && (unsigned)parent < nj) {
            const int32_t *pw = s_world[parent];
            if (one[parent] && unit) {
                sr::mtx43Mul(w, r, t, pw);
                for (int k = 9; k < 12; k++) w[k] += pw[k];
                acc[j][0] = acc[j][1] = acc[j][2] = 4096;
                invAcc[j][0] = invAcc[j][1] = invAcc[j][2] = 4096;
                one[j] = true;
            } else {
                const int32_t *pa = acc[parent];
                const int32_t *pi = invAcc[parent];
                int32_t ps[3] = {
                    (int32_t)(((int64_t)t[0] * pa[0]) >> 12),
                    (int32_t)(((int64_t)t[1] * pa[1]) >> 12),
                    (int32_t)(((int64_t)t[2] * pa[2]) >> 12),
                };
                int32_t rs[9];
                for (int i = 0; i < 3; i++) {
                    const int32_t fscale = (int32_t)(((int64_t)sc[i] * pa[i]) >> 12);
                    rs[i * 3 + 0] = (int32_t)(((int64_t)r[i * 3 + 0] * fscale) >> 12);
                    rs[i * 3 + 1] = (int32_t)(((int64_t)r[i * 3 + 1] * fscale) >> 12);
                    rs[i * 3 + 2] = (int32_t)(((int64_t)r[i * 3 + 2] * fscale) >> 12);
                }
                /* pw_unscaled = diag(pi) * pw_rot */
                int32_t pwu[9];
                const bool plain = pi[0] == 4096 && pi[1] == 4096 && pi[2] == 4096;
                for (int i = 0; i < 3 && !plain; i++) {
                    pwu[i * 3 + 0] = (int32_t)(((int64_t)pw[i * 3 + 0] * pi[i]) >> 12);
                    pwu[i * 3 + 1] = (int32_t)(((int64_t)pw[i * 3 + 1] * pi[i]) >> 12);
                    pwu[i * 3 + 2] = (int32_t)(((int64_t)pw[i * 3 + 2] * pi[i]) >> 12);
                }
                sr::mtx43Mul(w, rs, ps, plain ? pw : pwu);
                for (int k = 9; k < 12; k++) w[k] += pw[k];
                for (int c = 0; c < 3; c++) {
                    acc[j][c] = (int32_t)(((int64_t)pa[c] * sc[c]) >> 12);
                    invAcc[j][c] = (acc[j][c] != 0) ? (int32_t)((16777216) / acc[j][c]) : 4096;
                }
                one[j] = false;
            }
        } else {
            for (int i = 0; i < 3; i++) {
                w[i * 3 + 0] = (int32_t)(((int64_t)r[i * 3 + 0] * sc[i]) >> 12);
                w[i * 3 + 1] = (int32_t)(((int64_t)r[i * 3 + 1] * sc[i]) >> 12);
                w[i * 3 + 2] = (int32_t)(((int64_t)r[i * 3 + 2] * sc[i]) >> 12);
            }
            w[9] = t[0]; w[10] = t[1]; w[11] = t[2];
            for (int c = 0; c < 3; c++) {
                acc[j][c] = sc[c];
                invAcc[j][c] = (sc[c] != 0) ? (int32_t)((16777216) / sc[c]) : 4096;
            }
            one[j] = unit;
        }
    }

    if (!outPal) return;
    const unsigned np = mh.np > 64 ? 64 : mh.np;
    for (unsigned p = 0; p < np; p++) {
        const uint8_t *pe = pal->data + (mh.fp + p) * 8;
        const unsigned kind = pe[0], joint = le16(pe + 2);
        int32_t m12[12];
        if (kind == 0 && joint < nj) {
            writeDcmMtxFx(&outPal[p], s_world[joint]);
            continue;
        } else if ((kind == 2 || kind == 3) && joint < np && joint < p) {
            readDcmMtxFx(&outPal[joint], m12);
            int32_t l[3];
            for (int r = 0; r < 3; r++) {
                const int64_t a = m12[r * 3 + 0], b = m12[r * 3 + 1], c = m12[r * 3 + 2];
                l[r] = (int32_t)isqrt64((uint64_t)(a * a + b * b + c * c));
            }
            int32_t keepY[3] = { m12[3], m12[4], m12[5] };
            for (int k = 0; k < 9; k++) m12[k] = 0;
            m12[0] = l[0]; m12[4] = l[1]; m12[8] = l[2];
            if (kind == 3) { m12[3] = keepY[0]; m12[4] = keepY[1]; m12[5] = keepY[2]; }
        } else {
            memset(m12, 0, sizeof(m12));
            m12[0] = m12[4] = m12[8] = 4096;
        }
        writeDcmMtxFx(&outPal[p], m12);
    }
}

/* Pack one row-vector Q12 matrix `mv` (world*view, DS pixel units) into GTE registers at `zScaleBits`.
 * Returns true if it fits cleanly inside s16 R and safe TRZ, false if zScaleBits must be lowered. */
static bool tryPackGte(uint32_t dst[8], const int32_t mv[12], unsigned shift, int zScaleBits) {
    /* DS view (+X right, +Y up, +Z toward viewer) -> PS1 GTE (+X right, +Y down, +Z into screen).
     * Transpose 3x3 (row-vector -> GTE column-vector) AND negate Y and Z rows. */
    const int rShift = (int)shift - zScaleBits;
    auto sr = [rShift](int32_t v) -> int32_t {
        return rShift >= 0 ? (v >> rShift) : (v << -rShift);
    };
    const int32_t c00 =  sr(mv[0]), c01 =  sr(mv[3]), c02 =  sr(mv[6]);
    const int32_t c10 = -sr(mv[1]), c11 = -sr(mv[4]), c12 = -sr(mv[7]);
    const int32_t c20 = -sr(mv[2]), c21 = -sr(mv[5]), c22 = -sr(mv[8]);
    auto ok16 = [](int32_t v) { return v >= -31000 && v <= 31000; };
    if (!ok16(c00) || !ok16(c01) || !ok16(c02) ||
        !ok16(c10) || !ok16(c11) || !ok16(c12) ||
        !ok16(c20) || !ok16(c21) || !ok16(c22))
        return false;
    const int tShift = 12 - zScaleBits;
    const int32_t tx = (tShift >= 0) ? (mv[9] >> tShift) : (mv[9] << -tShift);
    const int32_t ty = -((tShift >= 0) ? (mv[10] >> tShift) : (mv[10] << -tShift));
    const int32_t tz = -((tShift >= 0) ? (mv[11] >> tShift) : (mv[11] << -tShift));
    if (tz > 36000 || tz < -36000 || tx > 28000 || tx < -28000 || ty > 28000 || ty < -28000)
        return false;
    dst[0] = (uint32_t)(uint16_t)(int16_t)c00 | ((uint32_t)(uint16_t)(int16_t)c01 << 16);
    dst[1] = (uint32_t)(uint16_t)(int16_t)c02 | ((uint32_t)(uint16_t)(int16_t)c10 << 16);
    dst[2] = (uint32_t)(uint16_t)(int16_t)c11 | ((uint32_t)(uint16_t)(int16_t)c12 << 16);
    dst[3] = (uint32_t)(uint16_t)(int16_t)c20 | ((uint32_t)(uint16_t)(int16_t)c21 << 16);
    dst[4] = (uint32_t)(uint16_t)(int16_t)c22;
    dst[5] = (uint32_t)tx;
    dst[6] = (uint32_t)ty;
    dst[7] = (uint32_t)tz;
    return true;
}

/* C++ fallback face emitter (handles translucent STP, untextured flat polys, non-default zScaleBits / skybox). */
__attribute__((optimize("O2")))
/* Sky faces too large for the GPU (a vertex behind the near limit, or outside the 11-bit / 1023x511 limits):
 * split in model space at the edge midpoints, each new vertex through GTE RTPS with the limb's matrix still
 * loaded, until the pieces fit. Sky only: a dome around the camera has
 * faces that cross the view's side planes; other models are small enough that a drop is one face at the edge. */
/* g_boss_depth_fine (TransformDemo, RV-93): 2^n times more buckets a unit. That scene is ~25 units deep, so the
 * stages' 1/8 bucket a unit put a whole character into 3 buckets (hands and feet through the body). What lies past
 * the near models' range (860, the assembly's limit) keeps its coarse order behind them, below the sky. */
extern "C" int g_boss_depth_fine;
int g_boss_depth_fine = 0;
static inline int modelOtz(int32_t avg, int toBase) {
    if (toBase > 0) avg <<= toBase;
    else if (toBase < 0) avg >>= -toBase;
    int otz;
    if (g_boss_depth_fine > 0) {
        otz = 160 + ((avg << g_boss_depth_fine) >> 6);
        if (otz > 860) {
            otz = 861 + (avg >> 7);
            if (otz > 899) otz = 899;
        }
        return otz;
    }
    otz = 160 + (avg >> 6);
    if (otz < 120) otz = 120;
    if (otz > 880) otz = 880;
    return otz;
}
/* the word before each primitive of a limb: the blend mode of a see-through face without a texture. s_paint: the limb's
 * vertices carry their own colours (REG-149) */
static uint32_t s_before = 0;
static bool s_paint = false;
static uint32_t *limbPrim(unsigned words, int otz) {
    const bool window = s_before >> 24 == 0xe2u; /* a texture window goes back after the primitive */
    uint32_t *p = chainPrim(words + (s_before ? 1u : 0u) + (window ? 1u : 0u), otz);
    if (p && s_before) *p++ = s_before;
    if (p && window) p[words] = 0xe2000000u;
    return p;
}
/* a DS colour (5 bits a channel) as a GPU tint, 0x80 = the texture as it is */
static inline uint32_t tint15(uint32_t c) {
    const uint32_t k = (c & 31u) | (c & 0x3e0u) << 3 | (c & 0x7c00u) << 6; /* (each channel * 132 + 16) >> 5 */
    return (k << 2) + ((k + 0x040404u) >> 3 & 0x070707u);
}
static inline uint32_t vertTint(const uint8_t *v) { return tint15(le16(v + 10)); }
struct SkyV { int16_t x, y, z; uint8_t u, v; int32_t sxy, sz, vz; uint32_t rgb; bool out; /* the GPU cannot draw to it */ };
/* the split also serves the models (REG-082): their pieces sort at model depth (s_splitSky
 * false: OT 120..880 from s_splitZShift) and keep the model's back-face culling (s_splitCull) */
static bool s_splitSky = true;
static int s_splitZShift = 0;
static unsigned s_splitCull = 0;
__attribute__((noinline, optimize("O2"))) static void skyProject(SkyV &a) {
    write<Register::VXY0, Unsafe>((uint32_t)(uint16_t)a.x | ((uint32_t)(uint16_t)a.y << 16));
    write<Register::VZ0, Safe>((uint32_t)(uint16_t)a.z);
    Kernels::rtps();
    a.sxy = (int32_t)readRaw<Register::SXY2>();
    a.sz = (int32_t)readRaw<Register::SZ3>();
    a.vz = (int32_t)readRaw<Register::MAC3>();
    const int x = (int16_t)a.sxy, y = a.sxy >> 16;
    a.out = a.sz < 2 || (unsigned)(x + 1020) > 2040u || (unsigned)(y + 1020) > 2040u;
}
__attribute__((noinline, optimize("O2"))) static SkyV skyMid(const SkyV &a, const SkyV &b) {
    SkyV m;
    m.x = (int16_t)((a.x + b.x) >> 1); m.y = (int16_t)((a.y + b.y) >> 1); m.z = (int16_t)((a.z + b.z) >> 1);
    m.u = (uint8_t)((a.u + b.u + 1) >> 1); m.v = (uint8_t)((a.v + b.v + 1) >> 1);
    m.rgb = ((a.rgb & 0xfefefeu) >> 1) + ((b.rgb & 0xfefefeu) >> 1);
    skyProject(m);
    return m;
}
/* an edge the GPU cannot draw: an end behind the near limit or outside the coordinates' range, or its length */
static inline bool skyLong(const SkyV &a, const SkyV &b) {
    const int dx = (int16_t)a.sxy - (int16_t)b.sxy, dy = (a.sxy >> 16) - (b.sxy >> 16);
    return a.out || b.out || (unsigned)(dx + 1019) > 2038u || (unsigned)(dy + 507) > 1014u;
}
__attribute__((noinline, optimize("O2"))) static int skyTri(const SkyV &a, const SkyV &b, const SkyV &c, int depth, uint32_t cmd, bool untextured,
                  uint32_t pageHi, uint32_t clutHi) {
    const int minSz = 2;
    if (a.sz < minSz && b.sz < minSz && c.sz < minSz) return 0;   /* wholly behind */
    /* what is too large is asked of each edge, not of the triangle: the face on the other side of an edge then cuts it at
     * the same points, and no line of missing pixels is left between the two (REG-151) */
    const unsigned cut = (skyLong(a, b) ? 1u : 0u) | (skyLong(b, c) ? 2u : 0u) | (skyLong(c, a) ? 4u : 0u);
    if (a.sz >= minSz && b.sz >= minSz && c.sz >= minSz) {
        const int16_t x0 = (int16_t)(a.sxy & 0xFFFF), y0 = (int16_t)(a.sxy >> 16);
        const int16_t x1 = (int16_t)(b.sxy & 0xFFFF), y1 = (int16_t)(b.sxy >> 16);
        const int16_t x2 = (int16_t)(c.sxy & 0xFFFF), y2 = (int16_t)(c.sxy >> 16);
        if ((x0 < 0 && x1 < 0 && x2 < 0) || (x0 >= 320 && x1 >= 320 && x2 >= 320) || (y0 < 0 && y1 < 0 && y2 < 0) ||
            (y0 >= 240 && y1 >= 240 && y2 >= 240)) return 0;
        if (!cut) {
            int32_t avg = ((a.sz + b.sz + c.sz) * 1365) >> 12;
            int otz;
            if (s_splitSky) {
                otz = 900 + (avg >> 7);
                if (otz < 900) otz = 900;
                if (otz > 990) otz = 990;
            } else {
                if (s_splitCull) {
                    const int32_t cross = (int32_t)(x1 - x0) * (y2 - y0) - (int32_t)(y1 - y0) * (x2 - x0);
                    if (s_splitCull == 1 ? cross >= 0 : cross <= 0) return 0;
                }
                otz = modelOtz(avg, s_splitZShift);
            }
            uint32_t *p = limbPrim(untextured ? 4 : s_paint ? 9 : 7, otz);
            if (!p) return 0;
            if (s_paint && !untextured) {
                p[0] = (cmd & 0xff000000u) | 0x10000000u | a.rgb;
                p[1] = (uint32_t)a.sxy; p[2] = (uint32_t)(a.u | a.v << 8) | clutHi;
                p[3] = b.rgb;
                p[4] = (uint32_t)b.sxy; p[5] = (uint32_t)(b.u | b.v << 8) | pageHi;
                p[6] = c.rgb;
                p[7] = (uint32_t)c.sxy; p[8] = (uint32_t)(c.u | c.v << 8);
            } else if (untextured) {
                p[0] = cmd; p[1] = (uint32_t)a.sxy; p[2] = (uint32_t)b.sxy; p[3] = (uint32_t)c.sxy;
            } else {
                p[0] = cmd;
                p[1] = (uint32_t)a.sxy; p[2] = (uint32_t)(a.u | a.v << 8) | clutHi;
                p[3] = (uint32_t)b.sxy; p[4] = (uint32_t)(b.u | b.v << 8) | pageHi;
                p[5] = (uint32_t)c.sxy; p[6] = (uint32_t)(c.u | c.v << 8);
            }
            return 1;
        }
    }
    if (depth <= 0) return 0;
    auto go = [&](const SkyV &p, const SkyV &q, const SkyV &r) {
        return skyTri(p, q, r, depth - 1, cmd, untextured, pageHi, clutHi);
    };
    if (cut == 7) {
        const SkyV ab = skyMid(a, b), bc = skyMid(b, c), ca = skyMid(c, a);
        return go(a, ab, ca) + go(ab, b, bc) + go(ca, bc, c) + go(ab, bc, ca);
    }
    if (!(cut & 1u)) return skyTri(b, c, a, depth, cmd, untextured, pageHi, clutHi); /* turned until its first edge is cut */
    if (cut == 5) return skyTri(c, a, b, depth, cmd, untextured, pageHi, clutHi);
    const SkyV ab = skyMid(a, b);
    if (cut == 1) return go(a, ab, c) + go(ab, b, c);
    const SkyV bc = skyMid(b, c);
    return go(ab, b, bc) + go(a, ab, bc) + go(a, bc, c);
}
__attribute__((noinline, optimize("O2"))) static SkyV skyVert(const uint8_t *verts, unsigned i) {
    const uint8_t *v = verts + i * kVtxBytes;
    SkyV r;
    r.x = (int16_t)le16(v + 0); r.y = (int16_t)le16(v + 2); r.z = (int16_t)le16(v + 4);
    r.u = v[8]; r.v = v[9];
    r.rgb = s_paint ? vertTint(v) : 0;
    skyProject(r);
    return r;
}

/* the near-plane clip (view z >= s_splitNear, Sutherland-Hodgman in model space, the new vertices through RTPS),
 * then the pieces in front that still overflow the GPU's limits split by skyTri (depth 7) */
static int32_t s_splitNear = 16;
__attribute__((noinline, optimize("Os"))) static SkyV skyLerpNear(const SkyV &a, const SkyV &b) {
    const int32_t t = (int32_t)(((int64_t)(s_splitNear - a.vz) << 12) / (b.vz - a.vz));
    SkyV m;
    m.x = (int16_t)(a.x + (((b.x - a.x) * t) >> 12));
    m.y = (int16_t)(a.y + (((b.y - a.y) * t) >> 12));
    m.z = (int16_t)(a.z + (((b.z - a.z) * t) >> 12));
    m.u = (uint8_t)(a.u + (((b.u - a.u) * t) >> 12));
    m.v = (uint8_t)(a.v + (((b.v - a.v) * t) >> 12));
    m.rgb = 0;
    if (s_paint)
        for (unsigned k = 0; k < 24; k += 8) {
            const int32_t ca = a.rgb >> k & 255u, cb = b.rgb >> k & 255u;
            m.rgb |= (uint32_t)(ca + (((cb - ca) * t) >> 12)) << k;
        }
    skyProject(m);
    return m;
}
__attribute__((noinline, optimize("O2"))) static int skyClipTri(const SkyV &a, const SkyV &b, const SkyV &c, uint32_t cmd, bool untextured,
                      uint32_t pageHi, uint32_t clutHi) {
    const SkyV *in[3] = {&a, &b, &c};
    SkyV out[4];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        const SkyV &p = *in[i], &q = *in[(i + 1) % 3];
        const bool pin = p.vz >= s_splitNear, qin = q.vz >= s_splitNear;
        if (pin) out[n++] = p;
        if (pin != qin) out[n++] = pin ? skyLerpNear(p, q) : skyLerpNear(q, p); /* the same point from both faces */
    }
    if (n < 3) return 0;
    if (!s_splitSky && s_splitCull) { /* facing away: before it is split, where no point is past the GTE's screen range */
        int x[3], y[3], most = 0;
        for (int i = 0; i < 3; i++) {
            x[i] = (int16_t)out[i].sxy;
            y[i] = out[i].sxy >> 16;
            const int m = (x[i] < 0 ? -x[i] : x[i]) | (y[i] < 0 ? -y[i] : y[i]);
            if (m > most) most = m;
        }
        if (most < 1023) {
            const int cross = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
            if (s_splitCull == 1 ? cross > 0 : cross < 0) return 0;
        }
    }
    int d = skyTri(out[0], out[1], out[2], 7, cmd, untextured, pageHi, clutHi);
    if (n == 4) d += skyTri(out[0], out[2], out[3], 7, cmd, untextured, pageHi, clutHi);
    return d;
}
__attribute__((noinline, optimize("Os"))) static int skySplitFace(const uint8_t *verts, const uint8_t *fe, uint32_t cmd, bool untextured,
                        uint32_t pageHi, uint32_t clutHi) {
    const SkyV a = skyVert(verts, fe[4]), b = skyVert(verts, fe[5]), c = skyVert(verts, fe[6]);
    int d = skyClipTri(a, b, c, cmd, untextured, pageHi, clutHi);
    if (fe[0] == 4) d += skyClipTri(b, skyVert(verts, fe[7]), c, cmd, untextured, pageHi, clutHi);
    return d;
}

/* the GTE's division is right from half the projection distance on: nearer, a point slides to the middle of the screen */
static inline int32_t modelNear() { return s_camH / 2 + 1; }

#ifndef SR_LIMB_PAD
#define SR_LIMB_PAD reinterpret_cast<const uint8_t *>(0x1f800000u) /* srLimbDraw's points: sxy, u16 sz, u16 uv */
#endif
/* the sides of the view a point is out of (1 left, 2 right, 4 above, 8 below) from the view's planes, for one with no
 * place on the screen. The limb's matrix is loaded. */
__attribute__((noinline, optimize("O2"))) static unsigned planeSides(const uint8_t *v) {
    write<Register::VXY0, Unsafe>(le32(v));
    write<Register::VZ0, Safe>(le32(v + 4));
    Kernels::rtps();
    const int32_t vx = (int32_t)readRaw<Register::MAC1>() * s_camH, vy = (int32_t)readRaw<Register::MAC2>() * s_camH,
                  vz = (int32_t)readRaw<Register::MAC3>();
    unsigned c = 0;
    if (vx + s_camOfx * vz < 0) c |= 1;
    if (vx - (320 - s_camOfx) * vz > 0) c |= 2;
    if (vy + s_camOfy * vz < 0) c |= 4;
    if (vy - (240 - s_camOfy) * vz > 0) c |= 8;
    return c;
}
/* The faces of a limb that srLimbDraw has just left out: one that passes the camera's plane, one larger than the GPU can
 * draw. The limb's matrix is still loaded. */
__attribute__((noinline, optimize("O2"))) static int nearFaces(const SrLimbDrawArgs &da, int zScale) {
    /* What each point says about its faces: outside one side of the view (all of a face's points: it cannot be seen), or
     * behind / far enough out that a face may be left out. Most limbs have none of the last two, most faces the first. */
    enum { kSides = 15, kBehind = 16, kWide = 32, kAsked = 64 };
    uint8_t code[64];
    const unsigned nv = da.nv > 64 ? 64 : da.nv;
    srLimbCodes(nv, code);
    s_splitSky = false;
    s_splitZShift = kBossZScaleBits - zScale;
    s_splitCull = da.cullMode;
    s_splitNear = modelNear();
    int drawn = 0;
    for (unsigned f = 0; f < da.left; f++) {
        const uint8_t *fe = da.faces + da.list[f] * 8u;
        const unsigned n = fe[0], c0 = code[fe[4]], c1 = code[fe[5]], c2 = code[fe[6]], c3 = n == 4 ? code[fe[7]] : c2;
        const unsigned any = c0 | c1 | c2 | c3;
        if (c0 & c1 & c2 & c3 & (kSides | kBehind)) continue;
        if (any & kBehind) {
            /* a point with no place on the screen is asked the planes only when all the others are out of one side */
            unsigned out = kSides;
            for (unsigned k = 0; k < n; k++)
                if (!(code[fe[4 + k]] & kBehind)) out &= code[fe[4 + k]];
            for (unsigned k = 0; k < n && out; k++) {
                uint8_t &c = code[fe[4 + k]];
                if ((c & (kBehind | kAsked)) == kBehind) c |= kAsked | planeSides(da.verts + fe[4 + k] * kVtxBytes);
                out &= c;
            }
            if (out) continue;
        }
        int x0 = 32767, x1 = -32768, y0 = 32767, y1 = -32768;
        for (unsigned k = 0; k < n; k++) {
            const uint8_t *r = SR_LIMB_PAD + fe[4 + k] * 8u;
            const int x = (int16_t)le16(r), y = (int16_t)le16(r + 2);
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
        if (!(any & kBehind) && x1 - x0 < 1020 && y1 - y0 < 508 && x0 >= -1020 && x1 <= 1020 && y0 >= -510 && y1 <= 510) continue;
        drawn += skySplitFace(da.verts, fe, 0x24000000u | (da.tintRgb & 0x02ffffffu), false, da.pageHi, da.clutHi);
    }
    return drawn;
}

/* the vertices are in s_rec already: each by its own matrix (a face at the camera is left out) */
/* how much a limb's matrix can enlarge, in 1/16 (rounded up, and a little more for a bent one); 255 = far too much */
__attribute__((noinline, optimize("O2"))) static uint8_t matReach(const uint32_t g[8]) {
    const int32_t m[9] = {(int16_t)g[0], (int32_t)g[0] >> 16, (int16_t)g[1], (int32_t)g[1] >> 16, (int16_t)g[2], (int32_t)g[2] >> 16,
                          (int16_t)g[3], (int32_t)g[3] >> 16, (int16_t)g[4]};
    uint32_t most = 0;
    for (unsigned c = 0; c < 3; c++) {
        const uint32_t q = (uint32_t)(m[c] * m[c]) + (uint32_t)(m[c + 3] * m[c + 3]) + (uint32_t)(m[c + 6] * m[c + 6]);
        if (q > most) most = q;
    }
    const uint32_t s = isqrt32(most);
    const uint32_t k = ((s + (s >> 3)) >> 8) + 1u;
    return (uint8_t)(k > 255u ? 255u : k);
}
enum PreTransformed { kPreNone, kPreMixed };
enum { kFaceNo, kFaceYes, kFaceSplit };
/* the sides of the view a point of s_rec is out of, from the planes where the division is not right (`side` keeps them,
 * kNoSide: not asked yet) */
constexpr unsigned kNoSide = 0xff;
static unsigned recSide(const uint8_t *verts, uint8_t *side, unsigned i) {
    if (side[i] == kNoSide) {
        const int32_t sxy = s_rec[i].sxy;
        const int x = (int16_t)sxy, y = sxy >> 16;
        side[i] = (uint8_t)(s_rec[i].sz <= s_camH / 2 ? planeSides(verts + i * kVtxBytes)
                                                      : (x < 0 ? 1u : x >= 320 ? 2u : 0u) | (y < 0 ? 4u : y >= 240 ? 8u : 0u));
    }
    return side[i];
}
/* what becomes of a face whose points are in s_rec: not seen, drawn as it is, or cut to fit the GPU */
static inline __attribute__((always_inline)) int faceSeen(const uint8_t *fe, unsigned cullMode, int minSz) {
    const SrLimbRec &r0 = s_rec[fe[4]], &r1 = s_rec[fe[5]], &r2 = s_rec[fe[6]], &r3 = s_rec[fe[0] == 4 ? fe[7] : fe[6]];
    if (r0.sz < minSz || r1.sz < minSz || r2.sz < minSz || r3.sz < minSz)
        return r0.sz | r1.sz | r2.sz | r3.sz ? kFaceSplit : kFaceNo; /* all behind the camera */
    const int x0 = (int16_t)r0.sxy, y0 = r0.sxy >> 16, x1 = (int16_t)r1.sxy, y1 = r1.sxy >> 16, x2 = (int16_t)r2.sxy, y2 = r2.sxy >> 16,
              x3 = (int16_t)r3.sxy, y3 = r3.sxy >> 16;
    int minX = x0, maxX = x0, minY = y0, maxY = y0;
    if (x1 < minX) minX = x1; if (x1 > maxX) maxX = x1;
    if (y1 < minY) minY = y1; if (y1 > maxY) maxY = y1;
    if (x2 < minX) minX = x2; if (x2 > maxX) maxX = x2;
    if (y2 < minY) minY = y2; if (y2 > maxY) maxY = y2;
    if (x3 < minX) minX = x3; if (x3 > maxX) maxX = x3;
    if (y3 < minY) minY = y3; if (y3 > maxY) maxY = y3;
    if (maxX < 0 || minX >= 320 || maxY < 0 || minY >= 240) return kFaceNo;
    /* the GPU's limits: 11-bit signed places [-1020..1020] and a span < 1020 x 508 */
    if (minX < -1020 || maxX > 1020 || minY < -510 || maxY > 510 || maxX - minX >= 1020 || maxY - minY >= 508) return kFaceSplit;
    if (cullMode != 0) {
        const int cross = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
        if (cullMode == 1 ? cross >= 0 : cross <= 0) {
            const int c2 = (x3 - x1) * (y2 - y1) - (y3 - y1) * (x2 - x1); /* a triangle's is 0 */
            if (cullMode == 1 ? c2 >= 0 : c2 <= 0) return kFaceNo;
        }
    }
    return kFaceYes;
}
static inline int faceOtz(const uint8_t *fe, bool isSky, int zToBaseShift) {
    const int32_t s = s_rec[fe[4]].sz + s_rec[fe[5]].sz + s_rec[fe[6]].sz;
    const int32_t avg = fe[0] == 4 ? (s + s_rec[fe[7]].sz) >> 2 : (s * 1365) >> 12;
    if (!isSky) return modelOtz(avg, zToBaseShift);
    /* Depth-sort multi-layer skyboxes cleanly in OT 900..990 (so skyline/clouds draw in front of sky dome). */
    const int otz = 900 + (avg >> 7);
    return otz > 990 ? 990 : otz;
}
/* a face with its corners' texels: false when the list is full */
static inline bool faceFT(const uint8_t *fe, int otz, uint32_t cmdTri, uint32_t pageHi, uint32_t clutHi, const uint32_t uv[4]) {
    const bool quad = fe[0] == 4;
    uint32_t *p = limbPrim(quad ? 9 : 7, otz);
    if (!p) return false;
    p[0] = quad ? cmdTri | 0x08000000u : cmdTri;
    p[1] = (uint32_t)s_rec[fe[4]].sxy; p[2] = uv[0] | clutHi;
    p[3] = (uint32_t)s_rec[fe[5]].sxy; p[4] = uv[1] | pageHi;
    p[5] = (uint32_t)s_rec[fe[6]].sxy; p[6] = uv[2];
    if (quad) { p[7] = (uint32_t)s_rec[fe[7]].sxy; p[8] = uv[3]; }
    return true;
}
static inline void splitAs(bool isSky, int zToBaseShift, unsigned cullMode) {
    s_splitSky = isSky;
    s_splitZShift = zToBaseShift;
    s_splitCull = isSky ? 0 : cullMode;
    s_splitNear = isSky ? 16 : modelNear();
}
__attribute__((noinline, optimize("O2"))) static bool outOneSide(const uint8_t *verts, uint8_t *side, const uint8_t *fe) {
    unsigned out = 15;
    for (unsigned k = 0; k < fe[0] && out; k++) out &= recSide(verts, side, fe[4 + k]);
    return out != 0;
}
__attribute__((noinline, optimize("O2"))) static int emitFacesFallback(const uint8_t *verts, const uint8_t *faces, unsigned nv, unsigned nf,
                             uint32_t pageHi, uint32_t clutHi, unsigned cullMode,
                             bool isTrans, bool untextured, uint32_t flatBgr, uint32_t tintRgb,
                             int zScaleBits, bool isSky, PreTransformed pre) {
    if (nv > 64) nv = 64;
    if (pre == kPreNone)
        srLimbTransform(s_rec, verts, nv);
    int drawn = 0;
    const int zToBaseShift = kBossZScaleBits - zScaleBits, minSz = isSky ? 2 : 12;
    const uint32_t rgb = (untextured ? flatBgr : tintRgb) & 0x00FFFFFFu;
    const uint32_t cmdTri = (untextured ? 0x20000000u : 0x24000000u) | (isTrans ? 0x02000000u : 0u) | rgb, cmdQud = cmdTri | 0x08000000u;
    uint8_t side[64];
    bool sided = false;

    for (const uint8_t *fe = faces, *const end = faces + nf * 8; fe != end; fe += 8) {
        const int seen = faceSeen(fe, cullMode, minSz);
        if (seen == kFaceNo) continue;
        const unsigned n = fe[0];
        if (seen == kFaceSplit) {
            if (pre == kPreMixed) continue;
            if (!sided) { memset(side, kNoSide, sizeof(side)); sided = true; }
            if (outOneSide(verts, side, fe)) continue;
            splitAs(isSky, zToBaseShift, cullMode);
            drawn += skySplitFace(verts, fe, cmdTri, untextured, pageHi, clutHi);
            continue;
        }
        const int otz = faceOtz(fe, isSky, zToBaseShift);
        if (untextured) {
            uint32_t *p = limbPrim(n == 4 ? 5 : 4, otz);
            if (!p) break;
            p[0] = n == 4 ? cmdQud : cmdTri;
            for (unsigned k = 0; k < n; k++) p[1 + k] = (uint32_t)s_rec[fe[4 + k]].sxy;
        } else if (s_paint) {
            uint32_t *p = limbPrim(n == 4 ? 12 : 9, otz);
            if (!p) break;
            const uint32_t cmd = ((n == 4 ? cmdQud : cmdTri) & 0xff000000u) | 0x10000000u;
            for (unsigned k = 0; k < n; k++) {
                const uint8_t *v = verts + fe[4 + k] * kVtxBytes;
                p[k * 3 + 0] = vertTint(v) | (k == 0 ? cmd : 0u);
                p[k * 3 + 1] = (uint32_t)s_rec[fe[4 + k]].sxy;
                p[k * 3 + 2] = le16(v + 8) | (k == 0 ? clutHi : k == 1 ? pageHi : 0u);
            }
        } else {
            uint32_t uv[4];
            for (unsigned k = 0; k < n; k++) uv[k] = le16(verts + fe[4 + k] * kVtxBytes + 8);
            if (!faceFT(fe, otz, cmdTri, pageHi, clutHi, uv)) break;
        }
        drawn += n == 4 ? 2 : 1;
    }
    return drawn;
}

}  // namespace

namespace sr {

void *bossPs1ArenaAlloc(uint32_t bytes) {
    uint8_t *p = g_arena[kArOverlay].alloc(bytes, 4);
    if (!p) p = g_arena[kArPack].alloc(bytes, 4);
    if (!p) p = g_arena[kArPool].alloc(bytes, 4);
    if (p) memset(p, 0, bytes);
#if SR_DEBUG_OVERLAY || SR_TEST
    else ramsyscall_printf("SRUSH boss: no room for %u B\n", (unsigned)bytes);
#endif
    return p;
}

void bossPakReset() {
    s_nsec = 0;
    s_nmdls = 0;
    s_npage = 0;
    s_nclut = 0;
    s_ntails = 0;
    s_pakLba = 0;
    s_pakReady = false;
    s_w = nullptr;
}

/* the pack goes, the work block stays: it comes from a bump arena that only the scene's end resets, so dropping it
 * (bossPakReset) on every pack change would take a new one each time (a cutscene's second 3D scene found no room) */
void bossPakResetKeepWork() {
    BossPs1Work *keep = s_w;
    bossPakReset();
    s_w = keep;
}

bool bossPakAllocWork() {
    if (!s_w) s_w = static_cast<BossPs1Work *>(bossPs1ArenaAlloc((uint32_t)sizeof(BossPs1Work)));
    return s_w != nullptr;
}

static constexpr uint16_t kBossPageX[kMaxBossPages] = {
    448, 768, 832, 448, 512, 576, 640, 704, 768, 832, 896, 960
};
static constexpr uint16_t kBossPageY[kMaxBossPages] = {
      0,   0,   0, 256, 256, 256, 256, 256, 256, 256, 256, 256
};
/* the pages this boss does not use, but the last one: the title card's and the results' art (ps1_spr.cpp) */
unsigned bossPakFreePages(uint16_t *x, uint16_t *y, unsigned max) {
    unsigned n = 0;
    for (unsigned p = s_npage; p < kMaxBossPages - 1u && n < max; p++, n++) { x[n] = kBossPageX[p]; y[n] = kBossPageY[p]; }
    return n;
}

bool bossPakLoadFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resBuf, uint32_t resCap,
                       uint8_t *scratch32k, uint32_t *outResEnd) {
    BossPs1Work *keepW = s_w;
    bossPakReset();
    s_w = keepW;
    if (!g_ps1GPU || !resBuf || !scratch32k || pakSize < 2048) return false;
    if (!s_w && !bossPakAllocWork()) return false;
    memset(s_w, 0, sizeof(BossPs1Work));
    looksDrop();
    for (unsigned mi = 0; mi < kMaxBossModels; mi++) {
        s_w->modelTint[mi] = 0x00808080u;
        s_w->modelAlpha[mi] = 0xffu;
        for (unsigned k = 0; k < kMaxMatOvr; k++)
            s_w->matClutOvr[mi][k] = 0xFFFFu;
    }
    if (!sr_cdReadBlocking(pakLba, 1, scratch32k)) return false;
    if (scratch32k[0] != 'R' || scratch32k[1] != 'P' || scratch32k[2] != 'A' || scratch32k[3] != 'K')
        return false;

    const uint16_t nsec = le16(scratch32k + 6);
    uint32_t resEnd = 0;
    uint32_t mtpgOff = 0, mtpgSz = 0, mtplOff = 0, mtplSz = 0;
    for (uint16_t i = 0; i < nsec && 32u + (i + 1u) * 16u <= 2048u; i++) {
        const uint8_t *e = scratch32k + 32u + i * 16u;
        const uint32_t off = le32(e + 4), sz = le32(e + 8);
        if (memcmp(e, "MTPG", 4) == 0) { mtpgOff = off; mtpgSz = sz; }
        else if (memcmp(e, "MTPL", 4) == 0) { mtplOff = off; mtplSz = sz; }
        else if (memcmp(e, "ZEXD", 4) == 0 || memcmp(e, "ZEXT", 4) == 0 || memcmp(e, "VSSH", 4) == 0) {
            if (s_ntails < 6) {
                memcpy(s_tails[s_ntails].tag, e, 4);
                s_tails[s_ntails].off = off;
                s_tails[s_ntails].sz = sz;
                s_ntails++;
            }
        } else {
            if (off + sz > resEnd) resEnd = off + sz;
        }
    }
    const uint32_t resAligned = (resEnd + 2047u) & ~2047u;
    if (resAligned == 0 || resAligned > resCap) return false;
    if (!sr_cdReadBlocking(pakLba, resAligned >> 11, resBuf)) return false;
    if (outResEnd) *outResEnd = resAligned;

    s_pakLba = pakLba;
    s_nsec = 0;
    for (uint16_t i = 0; i < nsec && s_nsec < 24; i++) {
        const uint8_t *e = resBuf + 32u + i * 16u;
        const uint32_t off = le32(e + 4), sz = le32(e + 8);
        if (off + sz > resAligned) continue;
        memcpy(s_sec[s_nsec].tag, e, 4);
        s_sec[s_nsec].data = resBuf + off;
        s_sec[s_nsec].size = sz;
        s_nsec++;
    }

    /* Parse MDLH headers */
    const Section *mdlh = findSec("MDLH");
    if (!mdlh || mdlh->size < 64) return false;
    s_nmdls = mdlh->size / 64u;
    if (s_nmdls > kMaxBossModels) s_nmdls = kMaxBossModels;
    for (unsigned i = 0; i < s_nmdls; i++) {
        const uint8_t *d = mdlh->data + i * 64u;
        MdlHeader &m = s_mdls[i];
        m.shift = d[20];
        m.nj = le16(d + 22); m.np = le16(d + 24); m.nm = le16(d + 26);
        m.nt = le16(d + 28); m.nl = le16(d + 30); m.nv = le16(d + 32); m.nf = le16(d + 34);
        m.fj = le32(d + 36); m.fp = le32(d + 40); m.fm = le32(d + 44); m.ft = le32(d + 48);
        m.fl = le32(d + 52); m.fv = le32(d + 56); m.ff = le32(d + 60);
        memset(&s_fakeHdr[i], 0, sizeof(dcm_header_t));
        s_fakeHdr[i].num_joints = m.nj;
        s_fakeHdr[i].num_palette = m.np;
        s_fakeHdr[i].num_materials = m.nm;
        s_fakeHdr[i].num_vertices = m.nv;
    }

    /* Stream MTPG pages into 12 conflict-free boss VRAM pages (disjoint from FB0/FB1, BSPR pages 0..7,
     * and SON/BLZ pages at (896..1023, 0)):
     *   row y=0:   (448,0), (768,0), (832,0)
     *   row y=256: (448,256), (512,256), (576,256), (640,256), (704,256), (768,256), (832,256), (896,256), (960,256) */
    const unsigned np = mtpgSz / kPageBytes;
    s_npage = np > kMaxBossPages ? kMaxBossPages : np;
    for (unsigned p = 0; p < s_npage; p++) {
        s_pageX[p] = kBossPageX[p];
        s_pageY[p] = kBossPageY[p];
    }
    if (!cdPagesToVram(pakLba + (mtpgOff >> 11), s_npage, scratch32k, s_pageX, s_pageY)) return false;

    /* Stream MTPL CLUTs into rows 506..511 (118 slots) + row 498 (20 slots) = 138 CLUTs. */
    const unsigned nc = mtplSz / kClutBytes;
    s_nclut = nc > kMaxBossCluts ? kMaxBossCluts : nc;
    if (mtplSz > 0) {
        const uint32_t sectors = (mtplSz + 2047u) >> 11;
        if (!sr_cdReadBlocking(pakLba + (mtplOff >> 11), sectors, scratch32k)) return false;
        for (unsigned c = 0; c < s_nclut; c++) {
            uint16_t cx, cy;
            if (c < 118u) {
                cx = (uint16_t)((c % 20u) * 16u);
                cy = (uint16_t)(506u + (c / 20u));
            } else {
                cx = (uint16_t)(((c - 118u) % 20u) * 16u);
                cy = 498u;
            }
            s_clutX[c] = cx;
            s_clutY[c] = cy;
            psyqo::Rect r;
            r.pos.x = (int16_t)cx; r.pos.y = (int16_t)cy;
            r.size.w = 16; r.size.h = 1;
            sr::gpuUploadVram(reinterpret_cast<const uint16_t *>(scratch32k + c * kClutBytes), r);
        }
    }

    /* Upload universal Hurt-Blink Flash CLUTs into row 511 slots 18 (x=288) & 19 (x=304). */
    uint16_t flashWhite[16], flashRed[16];
    flashWhite[0] = 0x0000; flashRed[0] = 0x0000;
    for (int i = 1; i < 16; i++) {
        flashWhite[i] = 0x7FFF; /* pure white hurt-blink flash */
        flashRed[i]   = 0x29FF; /* bright red-white pinch/hit flash */
    }
    psyqo::Rect rw; rw.pos.x = 288; rw.pos.y = 511; rw.size.w = 16; rw.size.h = 1;
    sr::gpuUploadVram(flashWhite, rw);
    psyqo::Rect rr; rr.pos.x = 304; rr.pos.y = 511; rr.size.w = 16; rr.size.h = 1;
    sr::gpuUploadVram(flashRed, rr);
    s_whiteClutHi = ((511u << 6) | (288u >> 4)) << 16;
    s_redClutHi   = ((511u << 6) | (304u >> 4)) << 16;

    /* Wire resident BDAT (bossdata.bin) & B7BC (boss7bac.bin) directly into boss_core / boss7! */
    const Section *bdat = findSec("BDAT");
    if (bdat && bdat->size >= 16 && memcmp(bdat->data, "BOSD", 4) == 0)
        boss_ps1_set_data(bdat->data, bdat->size);
    const Section *b7bc = findSec("B7BC");
    if (b7bc && b7bc->size >= 16)
        boss_ps1_set_b7bac(b7bc->data, b7bc->size);

    s_pakReady = true;
    return true;
}

/* Update integer Q12 LookAt camera from explicit eye/at/up/fovy (+ optional off-axis frustum). */
static void updateCamParams(const int32_t eye[3], const int32_t at[3], const int32_t up[3],
                            int32_t fovy, int offaxis, const int32_t fr[4], int32_t nearFx) {
    if (s_w) s_w->viewReady = false;
    int32_t z[3] = { eye[0] - at[0], eye[1] - at[1], eye[2] - at[2] };
    normVecQ12(z);
    int32_t x[3] = {
        (int32_t)(((int64_t)up[1] * z[2] - (int64_t)up[2] * z[1]) >> 12),
        (int32_t)(((int64_t)up[2] * z[0] - (int64_t)up[0] * z[2]) >> 12),
        (int32_t)(((int64_t)up[0] * z[1] - (int64_t)up[1] * z[0]) >> 12),
    };
    normVecQ12(x);
    int32_t y[3] = {
        (int32_t)(((int64_t)z[1] * x[2] - (int64_t)z[2] * x[1]) >> 12),
        (int32_t)(((int64_t)z[2] * x[0] - (int64_t)z[0] * x[2]) >> 12),
        (int32_t)(((int64_t)z[0] * x[1] - (int64_t)z[1] * x[0]) >> 12),
    };
    /* Store as column basis (row i of world->view = (x[i], y[i], z[i])) */
    s_camRot[0] = x[0]; s_camRot[1] = y[0]; s_camRot[2] = z[0];
    s_camRot[3] = x[1]; s_camRot[4] = y[1]; s_camRot[5] = z[1];
    s_camRot[6] = x[2]; s_camRot[7] = y[2]; s_camRot[8] = z[2];
    s_camEye[0] = eye[0]; s_camEye[1] = eye[1]; s_camEye[2] = eye[2];

    if (offaxis && fr && nearFx > 0) {
        const int32_t t = fr[0], b = fr[1], l = fr[2], r = fr[3];
        const int32_t tb = t - b, rl = r - l;
        if (tb > 16 && rl > 16) {
            int h = (int)((240LL * nearFx) / tb);
            if (h < 64) h = 64;
            if (h > 1000) h = 1000;
            s_camH = h;
            s_camOfx = 160 - (int)((160LL * (r + l)) / rl);
            s_camOfy = 120 + (int)((120LL * (t + b)) / tb);
            return;
        }
    }
    const int32_t sn = dcp_sin((u16)fovy);
    const int32_t cs = dcp_cos((u16)fovy);
    int h = (sn > 16) ? (int)((120LL * cs) / sn) : 208;
    if (h < 64) h = 64;
    if (h > 1000) h = 1000;
    s_camH = h;
    s_camOfx = 160;
    s_camOfy = 120;
}

void bossCamUpdate() {
    fx32 eye[3], at[3], up[3], fovy = 0x1555, aspect = 0x1555;
    boss_camera_ps1_get(eye, at, up, &fovy, &aspect);
    updateCamParams(eye, at, up, fovy, 0, nullptr, 0x1000);
}

void bossPs1DrawScreenFx() {
    s32 mode, evy;
    boss_ps1_blend(&mode, &evy); /* the final boss's white-out of the 3D layer (BLDY): under the HUD */
    if (mode == 2 && evy > 0) ps1SprMasterBright(100, (int16_t)evy);
    const int id = (int)boss_exc_background() - 6;
    const Section *ln = (id & ~1) ? nullptr : findSec("DFLN");
    if (ln) {
        /* 256 x 96 texels: the upper half of picture 6; mirrored for picture 7, turned by 180 degrees for the lower
         * halves (pack_boss.py _defeat_lines). The DS's 256 x 192 cover the whole screen. */
        const uint16_t *d = reinterpret_cast<const uint16_t *>(ln->data);
        const uint32_t attr[4] = {clutAttr(d[2]) << 16, texpageAttr(d[0]) << 16, 0, 0};
        for (unsigned half = 0; half < 2; half++) {
            uint32_t *p = chainPrim(9, 100);
            if (!p) break;
            *p++ = 0x2D000000u; /* textured, opaque, unmodulated */
            for (unsigned k = 0; k < 4; k++) {
                const unsigned right = k & 1, low = k >> 1;
                *p++ = (half + low) * (120u << 16) + right * 320u;
                *p++ = attr[k] + ((right ^ half ^ (unsigned)id) * 255u) + d[1] + (low ^ half) * (95u << 8);
            }
        }
    }
    ps1SprMasterBright(1, (int16_t)boss_brightness());
}

const uint16_t *bossLights() { return s_w && s_w->lightOn ? s_w->light : nullptr; }

void bossCamGet(int32_t viewRot[9], int32_t eyeFx[3], int *outH, int *outOfx, int *outOfy) {
    if (viewRot) memcpy(viewRot, s_camRot, sizeof(s_camRot));
    if (eyeFx)   memcpy(eyeFx, s_camEye, sizeof(s_camEye));
    if (outH)    *outH = s_camH;
    if (outOfx)  *outOfx = s_camOfx;
    if (outOfy)  *outOfy = s_camOfy;
}

int bossDepthToOt(int32_t viewZDs, bool isSky) {
    if (isSky) return 940;
    int ot = 160 + ((viewZDs * (1 << kBossZScaleBits)) >> 6);
    if (ot < 120) ot = 120;
    if (ot > 880) ot = 880;
    return ot;
}

bool bossCamProject(int32_t wx, int32_t wy, int32_t wz, int *outSx, int *outSy, int *outOtz, int32_t *outScaleQ12) {
    const int64_t dx = (int64_t)wx - s_camEye[0];
    const int64_t dy = (int64_t)wy - s_camEye[1];
    const int64_t dz = (int64_t)wz - s_camEye[2];
    const int32_t ex = (int32_t)((dx * s_camRot[0] + dy * s_camRot[3] + dz * s_camRot[6]) >> 12);
    const int32_t ey = (int32_t)((dx * s_camRot[1] + dy * s_camRot[4] + dz * s_camRot[7]) >> 12);
    const int32_t ez = (int32_t)((dx * s_camRot[2] + dy * s_camRot[5] + dz * s_camRot[8]) >> 12);
    const int32_t gz = -ez; /* positive in front of camera (Q12 DS px) */
    if (gz <= 0x2000) return false;
    /* camH is at most 1000: up to 2^21 the product has 31 bits, and one instruction divides */
    auto toScreen = [gz](int32_t v) -> int {
        return (uint32_t)v + 0x200000u < 0x400000u ? v * s_camH / gz : (int)(((int64_t)v * s_camH) / gz);
    };
    const int sx = s_camOfx + toScreen(ex);
    const int sy = s_camOfy - toScreen(ey);
    if (outSx) *outSx = sx;
    if (outSy) *outSy = sy;
    if (outOtz) *outOtz = bossDepthToOt(gz >> 12, false);
    if (outScaleQ12) *outScaleQ12 = s_camH < 256 ? (int32_t)(((uint32_t)s_camH << 24) / (uint32_t)gz) : (int32_t)(((int64_t)s_camH << 24) / gz);
    return true;
}

bool bossCamProject24_8(int32_t x24_8, int32_t y24_8, int32_t z24_8, int *outSx, int *outSy, int *outOtz, int32_t *outScaleQ12) {
    int32_t wx = x24_8 << 4, wy = -(y24_8 << 4), wz = z24_8 << 4;
    if (g_boss_game.arena_len > 0 && g_boss_game.arena_circ > 0) {
        s32 cx = 0, cz = 0;
        u16 ang = 0;
        boss_BossArena_ArcToCirclePos(g_boss_game.arena_len, g_boss_game.arena_circ, x24_8, &cx, &cz, &ang);
        wx = cx << 4;
        wz = cz << 4;
    }
    return bossCamProject(wx, wy, wz, outSx, outSy, outOtz, outScaleQ12);
}

int bossPs1DrawAll() {
    bossCamUpdate();
    return boss_draw(0);
}

/* Exposed for bossex_ps1.cpp (in .bossexovl) so Extra Boss shares our exact GTE engine & BEX.PAK lookup. */
const uint8_t *bossPakFindResidentSec(const char *tag, uint32_t *outSz) {
    const Section *s = findSec(tag);
    if (!s) return nullptr;
    if (outSz) *outSz = s->size;
    return s->data;
}
bool bossPakTailAt(const char *tag, uint32_t *lba, uint32_t *sz) {
    for (unsigned i = 0; i < s_ntails; i++) {
        if (memcmp(s_tails[i].tag, tag, 4) != 0) continue;
        *lba = s_pakLba + (s_tails[i].off >> 11);
        *sz = s_tails[i].sz;
        return true;
    }
    return false;
}
bool bossPakReadTailSec(const char *tag, uint8_t *dst, uint32_t cap, uint32_t *outSz) {
    uint32_t lba, sz;
    if (!bossPakTailAt(tag, &lba, &sz)) return false;
    const uint32_t aligned = (sz + 2047u) & ~2047u;
    if (aligned > cap || !sr_cdReadBlocking(lba, aligned >> 11, dst)) return false;
    if (outSz) *outSz = sz;
    return true;
}
void bossCamSetExplicit(const int32_t eye[3], const int32_t at[3], const int32_t up[3],
                        int32_t fovy, int offaxis, const int32_t fr[4], int32_t nearFx) {
    updateCamParams(eye, at, up, fovy, offaxis, fr, nearFx);
}

}  // namespace sr

/* ========================================================================
 * extern "C" 1:1 boss_model.c PS1 hardware implementation (zero soft-float)
 * ======================================================================== */
extern "C" {

int g_boss_upload_textures = 1;
int g_boss_force_sky = 0;   /* P15 cutscenes: the next draws are a scene's sky dome (PlayerDemo flag 2) */
u8 *g_boss_debug_fb = nullptr;
u32 g_boss_debug_color = 0;
dcm_mtx_t g_boss_mtx_slot[32];
const dcm_lights_t *g_boss_lights = nullptr;
u32 g_boss_matanim_draws = 0;

void *boss_ps1_alloc(u32 size) { return sr::bossPs1ArenaAlloc(size); }
void boss_model_set_dir(const char *d) { (void)d; }

fx32 boss_FX_Div(fx32 n, fx32 d) {
    if (d == 0) return n >= 0 ? 0x7fffffff : (fx32)0x80000000;
    return (fx32)(((s64)n << 12) / d);
}
void boss_MTX_Identity33(MtxFx33 *m) {
    memset(m, 0, sizeof(*m));
    m->m[0] = m->m[4] = m->m[8] = 0x1000;
}
void boss_MTX_RotX33(MtxFx33 *m, fx32 s, fx32 c) {
    boss_MTX_Identity33(m);
    m->m[4] = c; m->m[5] = s; m->m[7] = -s; m->m[8] = c;
}
void boss_MTX_RotY33(MtxFx33 *m, fx32 s, fx32 c) {
    boss_MTX_Identity33(m);
    m->m[0] = c; m->m[2] = -s; m->m[6] = s; m->m[8] = c;
}
void boss_MTX_RotZ33(MtxFx33 *m, fx32 s, fx32 c) {
    boss_MTX_Identity33(m);
    m->m[0] = c; m->m[1] = s; m->m[3] = -s; m->m[4] = c;
}
void boss_MTX_Concat33(const MtxFx33 *a, const MtxFx33 *b, MtxFx33 *ab) {
    MtxFx33 t;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            t.m[r * 3 + c] = FX_Mul(a->m[r * 3 + 0], b->m[0 * 3 + c]) +
                             FX_Mul(a->m[r * 3 + 1], b->m[1 * 3 + c]) +
                             FX_Mul(a->m[r * 3 + 2], b->m[2 * 3 + c]);
    *ab = t;
}

int boss_res_load_model(BossModelRes *r, const char *file) {
    memset(r, 0, sizeof(*r));
    if (!s_pakReady || !file) return -1;
    const Section *nm = findSec("MDNM");
    if (!nm) return -1;
    for (unsigned i = 0; i < s_nmdls && (i + 1u) * 64u <= nm->size; i++) {
        const char *entry = reinterpret_cast<const char *>(nm->data + i * 64u);
        if (strcmp(entry, file) == 0) {
            r->bytes = reinterpret_cast<void *>((uintptr_t)(i + 1u));
            r->mdl.hdr = &s_fakeHdr[i];
            r->loaded = 1;
            return 0;
        }
    }
    return -1;
}

static int boss_ps1_pack_has_anim(const char *file) {
    for (const char *tag : {"ANMT", "VIST"}) {
        const Section *t = findSec(tag);
        if (!t) continue;
        for (unsigned i = 0; (i + 1u) * 72u <= t->size; i++)
            if (strcmp(reinterpret_cast<const char *>(t->data + i * 72u), file) == 0) return 1;
    }
    return 0;
}

/* MANM (pack_boss.py _build_manm): the set of that name. nframes points into the section, which is how a slot's
 * animation is found again at the draw. */
int boss_ps1_matset(const char *name, const u16 **nframes, u32 *count) {
    const Section *s = findSec("MANM");
    if (!s) return 0;
    uint32_t h = 2166136261u;
    for (const char *c = name; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    const uint32_t n = le32(s->data);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = s->data + 8 + i * 8;
        if (le32(e) != h) continue;
        const uint8_t *set = s->data + le32(e + 4);
        *nframes = reinterpret_cast<const u16 *>(set + 4);
        *count = le16(set);
        return 1;
    }
    return 0;
}

int boss_res_load_anim(BossAnimRes *r, const char *file) {
    memset(r, 0, sizeof(*r));
    if (!s_pakReady || !file) return -1;
    /* Boss 7 shares resident M06.PAK / BLZ.PAK son.dca (all 81 anims, stride=2) & son.dcv directly! A pack that
     * carries its own copy (P15 cutscene scenes, which run with no stage resident) uses that one. */
    if (boss_ps1_pack_has_anim(file)) {
    } else if (strcmp(file, "narc__player_lz7__son.dca") == 0) {
        const uint8_t *p = nullptr; uint32_t sz = 0;
        sr::pm1GetPlayerDani(&p, &sz);
        if (p && sz >= 8) {
            r->bytes = const_cast<uint8_t *>(p);
            r->loaded = 1;
            r->count = 1;
            return 0;
        }
    }
    if (!boss_ps1_pack_has_anim(file) && strcmp(file, "narc__player_lz7__son.dcv") == 0) {
        const uint8_t *p = nullptr; uint32_t sz = 0;
        sr::pm1GetPlayerDvis(&p, &sz);
        if (p && sz >= 20) {
            r->bytes = const_cast<uint8_t *>(p);
            r->loaded = 1;
            r->count = 2;
            return 0;
        }
    }
    /* Check packed DANI table (ANMT/ANMB) */
    const Section *at = findSec("ANMT"), *ab = findSec("ANMB");
    if (at && ab) {
        const unsigned n = at->size / 72u;
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *e = at->data + i * 72u;
            if (strcmp(reinterpret_cast<const char *>(e), file) == 0) {
                const uint32_t off = le32(e + 64), sz = le32(e + 68);
                if (off + sz <= ab->size) {
                    r->bytes = const_cast<uint8_t *>(ab->data + off);
                    r->loaded = 1;
                    r->count = 1; /* marker: 1 = DANI */
                    return 0;
                }
            }
        }
    }
    /* Check visibility table (VIST/VISB) */
    const Section *vt = findSec("VIST"), *vb = findSec("VISB");
    if (vt && vb) {
        const unsigned n = vt->size / 72u;
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *e = vt->data + i * 72u;
            if (strcmp(reinterpret_cast<const char *>(e), file) == 0) {
                const uint32_t off = le32(e + 64), sz = le32(e + 68);
                if (off + sz <= vb->size) {
                    r->bytes = const_cast<uint8_t *>(vb->data + off);
                    r->loaded = 1;
                    r->count = 2; /* marker: 2 = DCV */
                    return 0;
                }
            }
        }
    }
    /* a material animation (.dcc / .dcp / .dct, or an effect's name for it): its frame counts, matStates finds the rest */
    if (boss_ps1_matset(file, &r->nframes, &r->count)) {
        r->loaded = 1;
        return 0;
    }
    const size_t flen = strlen(file);
    if (flen >= 4 && file[flen - 4] == '.' && file[flen - 3] == 'd' && file[flen - 2] == 'c' &&
        (file[flen - 1] == 'c' || file[flen - 1] == 'p' || file[flen - 1] == 't')) {
        return 0;
    }
    return -1;
}

void boss_res_free_model(BossModelRes *r) { memset(r, 0, sizeof(*r)); }
void boss_res_free_anim(BossAnimRes *r)  { memset(r, 0, sizeof(*r)); }

void boss_Model_Init(BossModel *s, u32 a) {
    memset(s, 0, sizeof(*s));
    s->type = 0;
    s->flag = a;
    s->cb[0] = MOP_FLUSHP;
    s->scale[0] = s->scale[1] = s->scale[2] = 0x1000;
    boss_MTX_Identity33(&s->rot);
    for (u32 i = 0; i < 5; i++) {
        s->speeds[i] = 0x1000;
        s->blendSpeeds[i] = 0x1000;
    }
    s->speed = 0x1000;
    s->blendSpeed = 0x1000;
}

void boss_Model_SetResource(BossModel *s, const BossModelRes *res) {
    const BossModelRes *prev = s->res;
    const u32 prevNp = (prev && prev->loaded && prev->mdl.hdr && prev->mdl.hdr->num_palette)
                           ? prev->mdl.hdr->num_palette : 0u;
    s->res = res;
    if (res != NULL && res->loaded && res->mdl.hdr != NULL) {
        const u32 np = res->mdl.hdr->num_palette ? res->mdl.hdr->num_palette : 1u;
        if (s->palette && prevNp > 0 && prevNp < np) {
            /* Switching to a model with MORE palette slots (e.g. Boss 7 blz_spin -> blz): recycle old buffer! */
            if (s_w && s_w->palFreeN < 48u) {
                s_w->palFree[s_w->palFreeN].ptr = s->palette;
                s_w->palFree[s_w->palFreeN].cap = (uint16_t)prevNp;
                s_w->palFreeN++;
            }
            s->palette = NULL;
        }
        if (!s->palette) {
            if (s_w) {
                for (uint32_t i = 0; i < s_w->palFreeN; i++) {
                    if (s_w->palFree[i].cap >= np) {
                        s->palette = s_w->palFree[i].ptr;
                        s_w->palFree[i] = s_w->palFree[--s_w->palFreeN];
                        memset(s->palette, 0, np * sizeof(dcm_mtx_t));
                        return;
                    }
                }
            }
            s->palette = static_cast<dcm_mtx_t *>(sr::bossPs1ArenaAlloc(np * (u32)sizeof(dcm_mtx_t)));
        }
    }
}

void boss_model_release(BossModel *m) {
    if (m->palette && m->res && m->res->loaded && m->res->mdl.hdr && s_w && s_w->palFreeN < 48u) {
        const u32 np = m->res->mdl.hdr->num_palette ? m->res->mdl.hdr->num_palette : 1u;
        s_w->palFree[s_w->palFreeN].ptr = m->palette;
        s_w->palFree[s_w->palFreeN].cap = (uint16_t)np;
        s_w->palFreeN++;
    }
    m->palette = NULL;
    m->res = NULL;
    m->posed = 0;
}

static u16 ps1AnimFrames(const BossAnimRes *res, u32 idx, int *ok) {
    *ok = 0;
    if (!res) return 0;
    if (res->loaded && res->bytes) {
        const uint8_t *b = static_cast<const uint8_t *>(res->bytes);
        if (res->count == 1) {
            /* Packed DANI (pack_dani): u16 numAnims, u16 flags, u32 animOff[numAnims];
             * each animation entry begins with u16 nf, u16 nj, u16 stride, u16 ns. */
            const uint16_t na = le16(b + 0);
            if (idx >= na) return 0;
            const uint32_t off = le32(b + 4u + idx * 4u);
            if (off == 0) return 0;
            *ok = 1;
            return le16(b + off);
        }
        if (res->count == 2 && b[0] == 'D' && b[1] == 'C' && b[2] == 'A' && b[3] == '1') {
            const uint16_t na = le16(b + 12);
            const uint32_t ofsa = le32(b + 16);
            if (idx >= na) return 0;
            *ok = 1;
            return le16(b + ofsa + idx * 32u + 16u);
        }
    }
    if (res->nframes != NULL && idx < res->count) {
        *ok = 1;
        return res->nframes[idx];
    }
    return 0;
}

void boss_Model_SetAnimation(BossModel *o, u32 slot, const BossAnimRes *res, u32 idx) {
    if (slot >= 5) return;
    if (o->anm2[slot] != NULL) o->anm2[slot] = NULL;
    switch (slot) {
    case 0: case 1: case 4:
        if (o->flags[slot] & 0x40) {
            o->flags[slot] &= ~0x80;
            o->anm2[slot] = o->anm[slot];
            o->anm[slot] = NULL;
            break;
        }
        /* fallthrough */
    case 2: case 3:
        o->anm[slot] = NULL;
        break;
    }
    int ok = 0;
    const u16 nf = ps1AnimFrames(res, idx, &ok);
    if (!ok) {
        o->flags[slot] &= ~3;
        return;
    }
    BossAnmObj *a = (o->anm2[slot] == &o->anm_obj[slot][0]) ? &o->anm_obj[slot][1] : &o->anm_obj[slot][0];
    a->frame = 0;
    a->ratio = 0x1000;
    a->res = res;
    a->idx = (int)idx;
    a->numFrames = nf;
    o->anm[slot] = a;
    if (o->anm2[slot] != NULL) {
        o->anm[slot]->ratio = 0;
        o->anm2[slot]->ratio = 0x1000;
    }
    o->flags[slot] &= ~3;
}

void boss_Model_Animate(BossModel *s) {
    if (s->type != 0) return;
    for (u32 i = 0; i < 5; i++) {
        fx32 d = 0;
        s->flags[i] &= ~2;
        if ((s->flags[i] & 0x40) && s->anm2[i] != NULL) {
            if (!(s->flags[i] & 0x80)) {
                const fx32 bd = FX_Mul(s->blendSpeed, s->blendSpeeds[i]);
                s->anm[i]->ratio += bd;
                s->anm2[i]->ratio -= bd;
            }
            if (s->anm2[i]->ratio <= 0) {
                s->anm[i]->ratio = 0x1000;
                s->flags[i] &= ~0x40;
                s->flags[i] |= 0x80;
                s->anm2[i] = NULL;
            }
        }
        if (s->anm[i] != NULL) {
            const fx32 end = (fx32)s->anm[i]->numFrames << 12;
            if (!(s->flag & 2) && !(s->flags[i] & 1)) {
                d = FX_Mul(s->speed, s->speeds[i]);
                s->anm[i]->frame += d;
            }
            if (d > 0) {
                if (s->anm[i]->frame >= end) {
                    s->flags[i] |= 2;
                    if (s->flags[i] & 4) s->anm[i]->frame -= end;
                    else s->anm[i]->frame = end - 1;
                }
            } else if (d < 0) {
                if (s->anm[i]->frame < 0) {
                    s->flags[i] |= 2;
                    if (s->flags[i] & 4) s->anm[i]->frame += end;
                    else s->anm[i]->frame = 0;
                }
            }
        }
    }
}

void boss_model_set_joint_rot(BossModel *m, int slot, int joint, const MtxFx33 *r) {
    if (slot < 0 || slot >= 2) return;
    m->jr_joint[slot] = r != NULL ? joint : -1;
    if (r != NULL) m->jr_rot[slot] = *r;
    if (slot + 1 > m->jr_n) m->jr_n = slot + 1;
}

/* NNS_G3dGlbLightColor of the bosses that set their own (2, 3, 7): their lit materials and the player are drawn in the
 * mean colour under them. NULL: no lights, as at the start of a fight */
void boss_ps1_set_lights(const u16 *col) {
    if (!s_w) return;
    if (s_w->lightOn != (col != NULL) || (col && memcmp(s_w->light, col, sizeof(s_w->light)))) looksDrop();
    s_w->lightOn = col != NULL;
    if (col) memcpy(s_w->light, col, sizeof(s_w->light));
}

/* DS material color tint (Egg Turtle underwater blue <-> dry neutral) + hurt-blink emissive flash! */
void boss_model_set_colors(const BossModelRes *res, u16 diff, u16 amb, u16 emi) {
    if (!s_w || !res || !res->loaded || !res->bytes) return;
    const unsigned mi = (unsigned)((uintptr_t)res->bytes - 1u);
    if (mi >= kMaxBossModels) return;
    const int sr = (int)(diff & 31u) + (int)(amb & 31u);
    const int sg = (int)((diff >> 5) & 31u) + (int)((amb >> 5) & 31u);
    const int sb = (int)((diff >> 10) & 31u) + (int)((amb >> 10) & 31u);
    const int sm = (sr > sg ? (sr > sb ? sr : sb) : (sg > sb ? sg : sb));
    if (sm > 0) {
        /* Neutral lighting (R==G==B) -> exact 0x808080; chromatic lighting (e.g. Egg Turtle underwater blue)
         * preserves the DS channel ratio with dominant channel boosted to 0x94 for crisp visibility! */
        const int scale = (sr == sg && sg == sb) ? 128 : 148;
        int mr = (sr * scale) / sm; if (mr > 255) mr = 255;
        int mg = (sg * scale) / sm; if (mg > 255) mg = 255;
        int mb = (sb * scale) / sm; if (mb > 255) mb = 255;
        s_w->modelTint[mi] = ((uint32_t)mb << 16) | ((uint32_t)mg << 8) | (uint32_t)mr;
    } else {
        s_w->modelTint[mi] = 0x00808080u;
    }
    s_w->modelCol[mi] = diff | (u32)amb << 16;
    const int er = (int)(emi & 31u), eg = (int)((emi >> 5) & 31u), eb = (int)((emi >> 10) & 31u);
    if (er + eg + eb >= 24) {
        s_hurtBlink[mi] = (er > eg + 8 && er > eb + 8) ? 2 : 1;
    } else {
        s_hurtBlink[mi] = 0;
    }
}

/* Native PS1 per-material CLUT swap driven directly by Boss_LoadModelPalettes / ExtraBoss_LoadModelPalettes.
 * res == NULL applies to all models matching palName (used by BossF and Extra Boss). */
void boss_ps1_set_palette(const BossModelRes *res, const char *palName, u16 fileIdx) {
    if (!s_pakReady || !palName) return;
    const Section *mpls = findSec("MPLS");
    if (!mpls) return;
    int targetMi = -1; /* (a wrong one matches no entry) */
    if (res) {
        if (!res->loaded || !res->bytes) return;
        targetMi = (int)((uintptr_t)res->bytes - 1u);
    }
    uint32_t h = 2166136261u;
    for (const char *s = palName; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;

    struct Swap { uint32_t pal; uint16_t model; uint8_t mat, zero; uint16_t file, clut; };
    const Swap *const all = reinterpret_cast<const Swap *>(mpls->data);
    /* first the default CLUT for every material of this palette (handles the normal *_1p.nbfp calls), then the CLUT of
     * the entries of this file (the same ones again, as at every step of some fights: the looks stay) */
    auto mix = [](const Swap *e, uint32_t clut) { return ((uint32_t)e->model << 24 ^ (uint32_t)e->mat << 16 ^ clut) * 0x9e3779b1u; };
    uint32_t was = 0, is = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (const Swap *e = all; e < all + mpls->size / 12u; e++) {
            if (e->pal != h || (targetMi >= 0 && (int)e->model != targetMi)) continue;
            if (e->model >= kMaxBossModels || e->mat >= kMaxMatOvr) continue;
            uint16_t &at = s_w->matClutOvr[e->model][e->mat];
            if (pass == 0) {
                if (at != 0xFFFFu) was += mix(e, at);
                at = 0xFFFFu;
            } else if (e->file == fileIdx) {
                if (at != 0xFFFFu) is -= mix(e, at);
                is += mix(e, e->clut);
                at = e->clut;
            }
        }
    }
    if (was != is) looksDrop();
}

void boss_ps1_visibility(const BossAnmObj *a, const dcm_model_t *mdl, u8 *vis) {
    const unsigned nj = (mdl && mdl->hdr && mdl->hdr->num_joints <= 64) ? mdl->hdr->num_joints : 64u;
    memset(vis, 1, nj);
    if (!a || !a->res || !a->res->loaded || !a->res->bytes || a->res->count != 2) return;
    const uint8_t *b = static_cast<const uint8_t *>(a->res->bytes);
    if (b[0] != 'D' || b[1] != 'C' || b[2] != 'A' || b[3] != '1') return;
    const uint16_t na = le16(b + 12);
    const uint32_t ofsa = le32(b + 16);
    if (a->idx < 0 || (unsigned)a->idx >= na) return;
    const uint8_t *ah = b + ofsa + (unsigned)a->idx * 32u;
    const uint16_t nf = le16(ah + 16);
    const uint16_t nn = le16(ah + 18);
    const uint32_t ofsData = le32(ah + 24);
    if (nf == 0 || nn == 0) return;
    int f = (int)(a->frame >> 12);
    if (f < 0) f = 0;
    if (f >= (int)nf) f = (int)nf - 1;
    const unsigned cnt = nn < nj ? nn : nj;
    for (unsigned n = 0; n < cnt; n++) {
        const uint32_t bit = (uint32_t)f * nn + n;
        vis[n] = (b[ofsData + (bit >> 3)] >> (bit & 7)) & 1u;
    }
}

/* s_locA = the model's joints at its animation's frame */
__attribute__((noinline)) static void poseLocals(const BossModel *m, unsigned mi, unsigned nj, bool hasAnim) {
    loadBindLocals(mi, s_locA);
    if (hasAnim) {
        sampleDani(static_cast<const uint8_t *>(m->anm[0]->res->bytes), m->anm[0]->idx,
                   (int)(m->anm[0]->frame >> 12), mi, s_locA);
        if (m->anm2[0] && m->anm2[0]->res && m->anm2[0]->res->loaded && m->anm2[0]->res->count == 1) {
            loadBindLocals(mi, s_locB);
            sampleDani(static_cast<const uint8_t *>(m->anm2[0]->res->bytes), m->anm2[0]->idx,
                       (int)(m->anm2[0]->frame >> 12), mi, s_locB);
            blendLocalsQ12(s_locA, s_locB, nj, m->anm[0]->ratio, m->anm2[0]->ratio);
        }
    }

    for (int i = 0; i < m->jr_n && i < 2; i++) {
        const int j = m->jr_joint[i];
        if (j < 0 || (unsigned)j >= nj) continue;
        int32_t o[9];
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++)
                o[a * 3 + b] = (int32_t)(((int64_t)m->jr_rot[i].m[a * 3 + 0] * s_locA[j].r[0 * 3 + b] +
                                          (int64_t)m->jr_rot[i].m[a * 3 + 1] * s_locA[j].r[1 * 3 + b] +
                                          (int64_t)m->jr_rot[i].m[a * 3 + 2] * s_locA[j].r[2 * 3 + b]) >> 12);
        memcpy(s_locA[j].r, o, sizeof(o));
    }
}
extern volatile uint8_t g_srPoseLater; /* the first of the two steps of a picture (ps1/demo.cpp) */

void boss_model_pose(BossModel *m, const dcm_mtx_t *restored) {
    if (!m || !m->res || !m->res->loaded || !m->res->bytes) return;
    const unsigned mi = (unsigned)((uintptr_t)m->res->bytes - 1u);
    if (mi >= s_nmdls) return;

    int restore = 0, camrot = 0, rotate = 0;
    for (int i = 0; i < 8 && m->cb[i] != 0; i++) {
        if (m->cb[i] == MOP_RESTORE) restore = 1;
        if (m->cb[i] == MOP_ROTATE && restore) rotate = 1;
        if (m->cb[i] == MOP_SETCAMERAROT || m->cb[i] == MOP_SETCAMERAROT + 1) camrot = 1;
    }

    int32_t mdl12[12];
    if (restore) {
        readDcmMtxFx(restored ? restored : &g_boss_mtx_slot[m->unk8 & 31], mdl12);
        if (rotate) {
            int32_t R12[12];
            for (int k = 0; k < 9; k++) R12[k] = m->rot.m[k];
            R12[9] = R12[10] = R12[11] = 0;
            mtx43MulQ12(mdl12, R12, mdl12);
        }
    } else {
        int32_t rot[9];
        if (camrot) {
            /* Camera view rotation transposed (s_camRot columns -> rows) */
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++)
                    rot[r * 3 + c] = s_camRot[c * 3 + r];
        } else {
            for (int k = 0; k < 9; k++) rot[k] = m->rot.m[k];
        }
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                mdl12[r * 3 + c] = (int32_t)(((int64_t)rot[r * 3 + c] * m->scale[r]) >> 12);
        mdl12[9] = m->trans[0];
        mdl12[10] = m->trans[1];
        mdl12[11] = m->trans[2];
    }
    writeDcmMtxFx(&m->mdl_mtx, mdl12);

    const unsigned nj = s_mdls[mi].nj > 64 ? 64 : s_mdls[mi].nj;
    const bool hasAnim = (m->anm[0] && m->anm[0]->res && m->anm[0]->res->loaded && m->anm[0]->res->count == 1);
    if (m->posed && !hasAnim && m->jr_n == 0) {
        return;
    }
    if (g_srPoseLater) { /* no picture shows this step: the pose is made when something asks for it */
        if (s_w->laterOf != g_srPoseLater) {
            s_w->laterOf = g_srPoseLater;
            s_w->laterN = 0;
        }
        if (s_w->laterN < 24u) {
            BossPs1Work::Later &l = s_w->later[s_w->laterN++];
            l.m = m;
            l.hasA = m->anm[0] != nullptr;
            l.hasB = m->anm2[0] != nullptr;
            if (l.hasA) l.a = *m->anm[0];
            if (l.hasB) l.b = *m->anm2[0];
            m->posed = 2;
            if (s_w->worldOwner == m) s_w->worldOwner = nullptr;
            return;
        }
    }
    poseLocals(m, mi, nj, hasAnim);
    poseHierarchy(mi, s_locA, m->palette);
    s_w->worldOwner = m;
    m->posed = 1;
}

/* The pose that boss_model_pose put off, for whoever reads m->palette. */
extern "C" void boss_ps1_pose_now(const BossModel *m) {
    if (m->posed != 2) return;
    const unsigned mi = (unsigned)((uintptr_t)m->res->bytes - 1u), nj = s_mdls[mi].nj > 64 ? 64 : s_mdls[mi].nj;
    BossModel was = *m; /* the second step did not pose it: its animation has gone on, the pose has not */
    for (unsigned i = 0; i < s_w->laterN; i++) {
        BossPs1Work::Later &l = s_w->later[i];
        if (l.m != m) continue;
        was.anm[0] = l.hasA ? &l.a : nullptr;
        was.anm2[0] = l.hasB ? &l.b : nullptr;
    }
    poseLocals(&was, mi, nj, was.anm[0] && was.anm[0]->res && was.anm[0]->res->loaded && was.anm[0]->res->count == 1);
    poseHierarchy(mi, s_locA, m->palette);
    s_w->worldOwner = m;
    const_cast<BossModel *>(m)->posed = 1;
}

void boss_model_joint_world(const BossModel *m, int joint, dcm_mtx_t *out) {
    if (!m || !m->res || !m->res->loaded || !m->res->bytes ||
        joint < 0 || joint >= (int)m->res->mdl.hdr->num_joints) {
        if (m && out) *out = m->mdl_mtx;
        return;
    }
    const unsigned mi = (unsigned)((uintptr_t)m->res->bytes - 1u);
    if (s_w && mi < s_nmdls && s_w->worldOwner != m) {
        /* Re-evaluate s_world[] for `m` when another model overwrote the shared s_world[] scratch!
         * Critical for Egg Libra (bs4_rod) where boss_model_pose returned early on static posed models. */
        const unsigned nj = s_mdls[mi].nj > 64 ? 64 : s_mdls[mi].nj;
        const bool hasAnim = (m->anm[0] && m->anm[0]->res && m->anm[0]->res->loaded && m->anm[0]->res->count == 1);
        poseLocals(m, mi, nj, hasAnim);
        poseHierarchy(mi, s_locA, nullptr);
        s_w->worldOwner = m;
    }
    int32_t mdl12[12], res12[12];
    readDcmMtxFx(&m->mdl_mtx, mdl12);
    mtx43MulQ12(res12, s_world[joint], mdl12);
    writeDcmMtxFx(out, res12);
}

const dcm_matstate_t *boss_model_matstates(const BossModel *m) { (void)m; return NULL; } /* matStates below */

void boss_ps1_set_alpha(const BossModelRes *res, u32 alpha) {
    if (s_w && res && res->loaded && res->bytes)
        s_w->modelAlpha[(unsigned)((uintptr_t)res->bytes - 1u)] = (uint8_t)(alpha & 31u);
}

/* a channel's value: the last key at or before the frame */
static int matKey(const uint8_t *pool, unsigned ref, unsigned frame) {
    const uint16_t *c = reinterpret_cast<const uint16_t *>(pool) + ref;
    const unsigned n = c[0];
    unsigned lo = 0, hi = n;
    while (hi - lo > 1) {
        const unsigned mid = (lo + hi) >> 1;
        if (c[1 + mid] <= frame) lo = mid;
        else hi = mid;
    }
    return (int16_t)c[1 + n + lo];
}

/* the model's material animations at their frames (Model slots 1..3, the one that fades out first): s_w->mat. False:
 * none runs. The Dreamcast port's boss_model_matstates + dcm_matanim_apply, evaluated by the packer. */
__attribute__((noinline, optimize("Os"))) static bool matStates(const BossModel *m, unsigned mi) {
    const Section *s = packSecs().manm;
    if (!s) return false;
    bool any = false;
    for (unsigned slot = 1; slot <= 3; slot++)
        for (unsigned k = 0; k < 2; k++) {
            const BossAnmObj *o = k == 0 ? m->anm2[slot] : m->anm[slot];
            if (!o || !o->res || !o->res->nframes || o->idx < 0) continue;
            const uint8_t *nf = reinterpret_cast<const uint8_t *>(o->res->nframes), *set = nf - 4;
            if (nf < s->data + 12 || nf >= s->data + s->size) continue;
            const unsigned na = le16(set);
            if ((unsigned)o->idx >= na) continue;
            const uint8_t *b = s->data + le32(nf + ((na * 2u + 3u) & ~3u) + (unsigned)o->idx * 4u),
                          *pool = s->data + le32(s->data + 4);
            const unsigned frame = o->frame > 0 ? (unsigned)(o->frame >> 12) : 0u;
            if (!any) memset(s_w->mat, 0, sizeof(s_w->mat));
            for (unsigned i = le16(b), at = 4; i; i--, at += 12) {
                const uint8_t *e = b + at;
                if (e[0] != mi || e[1] >= kMaxMats) continue;
                any = true;
                MatState &st = s_w->mat[e[1]];
                st.what |= e[2];
                if (e[2] == 1) {
                    st.alpha = (uint8_t)matKey(pool, le16(e + 4), frame);
                    st.dif = (uint16_t)matKey(pool, le16(e + 6), frame);
                    st.amb = (uint16_t)matKey(pool, le16(e + 8), frame);
                } else if (e[2] == 2) {
                    st.tex = (uint8_t)matKey(pool, le16(e + 4), frame);
                } else {
                    st.a = (int16_t)matKey(pool, le16(e + 4), frame);
                    st.d = (int16_t)matKey(pool, le16(e + 6), frame);
                    st.e = (int16_t)matKey(pool, le16(e + 8), frame);
                    st.f = (int16_t)matKey(pool, le16(e + 10), frame);
                }
            }
        }
    return any;
}

/* A limb whose uv moves: its vertices hold plain texels (quarters, 16 bits each); the scale and the shift now. A face that
 * then crosses the edge of a repeated texture is cut there: the GPU repeats nothing by itself. */
struct UvPoint { int16_t x, y, z; uint16_t pal; int32_t u, v; };
struct UvAxis { int size, at; bool rep, flip; int held, sh; };   /* held: the texels stored, one repeat or two; size = 1 << sh, or sh < 0 */

__attribute__((noinline, optimize("Os"))) static unsigned uvClip(const UvPoint *in, unsigned n, UvPoint *out, bool axisV, int edge, bool below) {
    unsigned m = 0;
    for (unsigned i = 0; i < n; i++) {
        const UvPoint &p = in[i], &q = in[i + 1 == n ? 0 : i + 1];
        const int a = axisV ? p.v : p.u, b = axisV ? q.v : q.u;
        const bool pin = below ? a <= edge : a >= edge, qin = below ? b <= edge : b >= edge;
        if (pin) out[m++] = p;
        if (pin != qin) {
            const int t = ((edge - a) << 12) / (b - a);
            UvPoint &r = out[m++];
            r.x = (int16_t)(p.x + (((q.x - p.x) * t) >> 12));
            r.y = (int16_t)(p.y + (((q.y - p.y) * t) >> 12));
            r.z = (int16_t)(p.z + (((q.z - p.z) * t) >> 12));
            r.pal = p.pal;
            r.u = axisV ? p.u + (((q.u - p.u) * t) >> 12) : edge;
            r.v = axisV ? edge : p.v + (((q.v - p.v) * t) >> 12);
        }
    }
    return m;
}
static int uvLocal(int c, const UvAxis &a, int tile) {
    int t = c - (a.rep ? tile * a.size : 0);
    t = t < 0 ? 0 : t >= a.held ? a.held - 1 : t;
    return a.at + (a.rep && a.flip && (tile & 1) ? a.size - 1 - t : t);
}
static inline int tileOf(int a, const UvAxis &x) {
    if (!x.rep) return 0;
    if (x.sh >= 0) return a >> x.sh;
    return a >= 0 ? a / x.size : -((x.size - 1 - a) / x.size);
}
static int log2Of(unsigned v) {
    int n = 0;
    while (v > 1 && !(v & 1)) { v >>= 1; n++; }
    return v == 1 ? n : -1;
}

/* a kLimbTexels limb's points with the texels they show now, for the drawing code that does not add `uv` itself */
__attribute__((noinline, optimize("Os"))) static const uint8_t *movedTexels(const uint8_t *verts, unsigned nv, uint32_t uv) {
    uint32_t *o = reinterpret_cast<uint32_t *>(s_w->uvVerts);
    const uint32_t *in = reinterpret_cast<const uint32_t *>(verts);
    for (unsigned i = nv > 64 ? 64 : nv; i; i--, in += 3, o += 3) {
        o[0] = in[0]; o[1] = in[1]; o[2] = in[2] + uv;
    }
    return s_w->uvVerts;
}

struct FaceLook { uint32_t pageHi, clutHi, tint; unsigned cull; bool trans; int zScale; bool sky; };
__attribute__((noinline, optimize("Os"))) static int emitMoving(const uint8_t *verts, const uint8_t *faces, unsigned nv, unsigned nf, const uint8_t *me, const uint8_t *te,
                      const MatState *st, unsigned mflags, const FaceLook &k) {
    const UvAxis us = {le16(te + 8), le16(te + 4), (mflags & 1u) != 0, (mflags & 4u) != 0, le16(te + 8) << (te[1] >> 2 & 1), log2Of(le16(te + 8))},
                 vs = {le16(te + 10), le16(te + 6), (mflags & 2u) != 0, (mflags & 8u) != 0, le16(te + 10) << (te[1] >> 3 & 1), log2Of(le16(te + 10))};
    int a = (int32_t)le32(me + 8), d = (int32_t)le32(me + 12), e = ((int32_t)le32(me + 16) * us.size) >> 12,
        f = ((int32_t)le32(me + 20) * vs.size) >> 12;
    if (st) { a = st->a; d = st->d; e = st->e; f = st->f; }
    int drawn = 0;
    if (nv > 64) nv = 64;
    srLimbTransform(s_rec, verts, nv);
    for (unsigned i = 0; i < nv; i++) {
        const uint8_t *v = verts + i * kVtxBytes;
        s_w->uvAt[i][0] = (((int16_t)le16(v + 8) * a) >> 14) + e;
        s_w->uvAt[i][1] = (((int16_t)le16(v + 10) * d) >> 14) + f;
    }
    /* each point's repeat of the texture and its texel there: most faces have all their points in one */
    uint32_t tile[64];
    uint16_t texel[64];
    for (unsigned i = 0; i < nv; i++) {
        const int32_t *at = s_w->uvAt[i];
        const int s = tileOf(at[0] + 1, us), t = tileOf(at[1] + 1, vs);
        tile[i] = (uint32_t)s << 16 ^ ((uint32_t)t & 0xffffu);
        texel[i] = (uint16_t)(uvLocal(at[0], us, s) | uvLocal(at[1], vs, t) << 8);
    }
    /* first the faces inside one repeat of the texture: the limb is transformed once, a face has its own corners' uv */
    static bool over[256];
    bool cut = false, sided = false;
    uint8_t side[64];
    const int zToBaseShift = kBossZScaleBits - k.zScale;
    const uint32_t cmdTri = 0x24000000u | (k.trans ? 0x02000000u : 0u) | (k.tint & 0x00ffffffu);
    if (nf > 256) nf = 256;
    for (unsigned i = 0; i < nf; i++) {
        const uint8_t *fe = faces + i * 8;
        over[i] = false;
        const int seen = faceSeen(fe, k.cull, k.sky ? 2 : 12);
        if (seen == kFaceNo) continue;
        if (seen == kFaceSplit) {
            if (!sided) { memset(side, kNoSide, sizeof(side)); sided = true; }
            if (outOneSide(verts, side, fe)) continue;
        }
        const unsigned n = fe[0], i3 = fe[n == 4 ? 7 : 6];
        const uint32_t in = tile[fe[4]];
        if (seen == kFaceYes && tile[fe[5]] == in && tile[fe[6]] == in && tile[i3] == in) {
            const uint32_t uv[4] = {texel[fe[4]], texel[fe[5]], texel[fe[6]], texel[i3]};
            if (faceFT(fe, faceOtz(fe, k.sky, zToBaseShift), cmdTri, k.pageHi, k.clutHi, uv)) drawn += n == 4 ? 2 : 1;
            continue;
        }
        int u0 = 0x7fffffff, u1 = -0x7fffffff, v0 = u0, v1 = u1;
        for (unsigned c = 0; c < n; c++) {
            const int u = s_w->uvAt[fe[4 + c]][0], v = s_w->uvAt[fe[4 + c]][1];
            if (u < u0) u0 = u;
            if (u > u1) u1 = u;
            if (v < v0) v0 = v;
            if (v > v1) v1 = v;
        }
        const int s = tileOf(u0 + 1, us), t = tileOf(v0 + 1, vs);
        over[i] = (us.rep && u1 - 2 >= s * us.size + us.held) || (vs.rep && v1 - 2 >= t * vs.size + vs.held);
        if (over[i]) { cut = true; continue; }
        uint32_t uv[4];
        for (unsigned c = 0; c < n; c++) {
            const int32_t *at = s_w->uvAt[fe[4 + c]];
            uv[c] = (uint32_t)uvLocal(at[0], us, s) | (uint32_t)uvLocal(at[1], vs, t) << 8;
        }
        if (seen == kFaceSplit) {
            for (unsigned c = 0; c < n; c++) {
                uint8_t *o = s_w->uvVerts + fe[4 + c] * kVtxBytes;
                memcpy(o, verts + fe[4 + c] * kVtxBytes, 8);
                o[8] = (uint8_t)uv[c];
                o[9] = (uint8_t)(uv[c] >> 8);
            }
            splitAs(k.sky, zToBaseShift, k.cull);
            drawn += skySplitFace(s_w->uvVerts, fe, cmdTri, false, k.pageHi, k.clutHi);
        } else if (faceFT(fe, faceOtz(fe, k.sky, zToBaseShift), cmdTri, k.pageHi, k.clutHi, uv)) {
            drawn += n == 4 ? 2 : 1;
        }
    }
    if (!cut) return drawn;
    for (unsigned i = 0; i < nf; i++) {
        if (!over[i]) continue;
        const uint8_t *fe = faces + i * 8;
        const unsigned n = fe[0];
        UvPoint p[4], cu[8], cv[10];
        int u0 = 0x7fffffff, u1 = -0x7fffffff, v0 = u0, v1 = u1;
        for (unsigned c = 0; c < n; c++) {
            const uint8_t *v = verts + fe[4 + (n == 4 && c >= 2 ? 5 - c : c)] * kVtxBytes; /* a quad as a ring */
            p[c].x = (int16_t)le16(v); p[c].y = (int16_t)le16(v + 2); p[c].z = (int16_t)le16(v + 4);
            p[c].pal = le16(v + 6);
            const int32_t *at = s_w->uvAt[fe[4 + (n == 4 && c >= 2 ? 5 - c : c)]];
            p[c].u = at[0];
            p[c].v = at[1];
            if (p[c].u < u0) u0 = p[c].u;
            if (p[c].u > u1) u1 = p[c].u;
            if (p[c].v < v0) v0 = p[c].v;
            if (p[c].v > v1) v1 = p[c].v;
        }
        /* the tiles it covers (one texel over an edge is rounding) */
        const int s0 = tileOf(u0 + 1, us), s1 = tileOf(u1 - 2, us),
                  t0 = tileOf(v0 + 1, vs), t1 = tileOf(v1 - 2, vs);
        for (int s = s0; s <= (s1 > s0 ? s1 : s0); s++) {
            const UvPoint *ru = p;
            unsigned nu = n;
            UvPoint half[8];
            if (s1 > s0) {
                nu = uvClip(p, n, half, false, s * us.size, false);
                nu = uvClip(half, nu, cu, false, (s + 1) * us.size, true);
                ru = cu;
            }
            for (int t = t0; t <= (t1 > t0 ? t1 : t0) && nu >= 3; t++) {
                const UvPoint *rv = ru;
                unsigned nv = nu;
                UvPoint part[10];
                if (t1 > t0) {
                    nv = uvClip(ru, nu, part, true, t * vs.size, false);
                    nv = uvClip(part, nv, cv, true, (t + 1) * vs.size, true);
                    rv = cv;
                }
                /* the piece as quads and a triangle around its first corner */
                for (unsigned c = 1; c + 1 < nv;) {
                    const bool quad = c + 2 < nv;
                    const unsigned ix[4] = {0, c, quad ? c + 2 : c + 1, c + 1};
                    uint8_t *o = s_w->uvVerts;
                    for (unsigned q = 0; q < (quad ? 4u : 3u); q++, o += kVtxBytes) {
                        const UvPoint &r = rv[ix[q]];
                        memcpy(o, &r, 8);
                        o[8] = (uint8_t)uvLocal(r.u, us, s);
                        o[9] = (uint8_t)uvLocal(r.v, vs, t);
                    }
                    const uint8_t face[8] = {(uint8_t)(quad ? 4 : 3), 0, 0, 0, 0, 1, 2, 3};
                    drawn += emitFacesFallback(s_w->uvVerts, face, quad ? 4 : 3, 1, k.pageHi, k.clutHi, k.cull, k.trans, false,
                                               0, k.tint, k.zScale, k.sky, kPreNone);
                    c += quad ? 2 : 1;
                }
            }
        }
    }
    return drawn;
}

extern "C" int g_boss_draw_alpha;
int g_boss_draw_alpha = 255;

int boss_camera_ps1_project(const BossVec *v, s32 *sx, s32 *sy) {
    int px = 0, py = 0;
    if (!v || !sr::bossCamProject(v->x, v->y, v->z, &px, &py, nullptr, nullptr))
        return -1;
    /* Convert 320x240 PS1 screen back to DS 256x192 coords for BossFPartDC laser check */
    const s32 dsx = (s32)((px * 256) / 320);
    const s32 dsy = (s32)((py * 192) / 240);
    if (sx) *sx = dsx;
    if (sy) *sy = dsy;
    if (dsx < 0 || dsx > 256 || dsy < 0 || dsy > 192) return -1;
    return 0;
}

/* the world -> view matrix (row vectors) and how far a ball's middle may be outside each side plane, in radii */
__attribute__((noinline)) static void viewMake() {
    int32_t *const v = s_w->view;
    memcpy(v, s_camRot, sizeof(s_camRot));
    for (int c = 0; c < 3; c++)
        v[9 + c] = -(int32_t)(((int64_t)s_camEye[0] * s_camRot[c] + (int64_t)s_camEye[1] * s_camRot[3 + c] + (int64_t)s_camEye[2] * s_camRot[6 + c]) >> 12);
    const int32_t side[4] = {s_camOfx, 320 - s_camOfx, s_camOfy, 240 - s_camOfy};
    for (int k = 0; k < 4; k++) s_w->plane[k] = (int32_t)isqrt32((uint32_t)(s_camH * s_camH + side[k] * side[k])) + 1;
    s_w->viewReady = true;
}

__attribute__((optimize("Os")))
int boss_ps1_model_draw_ex(const BossModel *m, const dcm_mtx_t *pal, const dcm_mtx_t *mtx, const u8 *vis, int list) {
    if (list != 0) return 0; /* PS1 OT draws OP+PT+TR in one pass! */
    if (!s_pakReady || !m || !m->res || !m->res->loaded || !m->res->bytes || (m->flag & 1)) return 0;
    const unsigned mi = (unsigned)((uintptr_t)m->res->bytes - 1u);
    if (mi >= s_nmdls) return 0;
    const MdlHeader &mh = s_mdls[mi];
    if (mh.nl == 0 || mh.nv == 0 || mh.nf == 0) return 0;
    boss_ps1_pose_now(m);

    const auto &sec = packSecs();
    const Section *matS = sec.mat, *texS = sec.tex, *limS = sec.lim, *vtxS = sec.vtx, *facS = sec.fac;
    if (!matS || !texS || !limS || !vtxS || !facS) return 0;

    const int32_t sideX = 320 - s_camOfx, sideY = 240 - s_camOfy;
    if (!s_w->viewReady) viewMake();
    const int32_t *const V12 = s_w->view;

    /* ModelView = mtx * V12 */
    int32_t mdl12[12], mv12[12];
    readDcmMtxFx(mtx ? mtx : &m->mdl_mtx, mdl12);
    mtx43MulQ12(mv12, mdl12, V12);

    const bool isSky = g_boss_force_sky || (m == &data_ov000_0236a444.unkE0) ||
                       (mh.shift == 14 && (m->scale[0] >= 0x40000 || m->scale[1] >= 0x40000));
    const unsigned np = mh.np > 64 ? 64 : (mh.np ? mh.np : 1u);

    /* Compute per-palette final view matrices and pick highest safe zScale so high-shift models
     * (shift=9..14: bosses, Blaze, Super Sonic, effects) keep full 10-12 bit GTE rotation precision! */
    int32_t (*s_palMv)[12] = s_w->palMv;
    int initZScale = isSky ? 1 : ((mh.shift > 5) ? (int)(mh.shift - 2) : kBossZScaleBits);
    if (!isSky && initZScale > 8) initZScale = 8;
    int zScale = initZScale;
    bool anyNear = false;
    uint8_t reach[64]; /* a palette's largest scale, 1/16 steps: 0 = not asked yet */
    memset(reach, 0, sizeof(reach));
    if (pal) sr::mtx43MulAll(s_palMv, pal, np, mv12);
    for (unsigned p = 0; p < np; p++) {
        if (!pal) memcpy(s_palMv[p], mv12, sizeof(mv12));
        while (zScale > -16 && !tryPackGte(s_gtePal[p], s_palMv[p], mh.shift, zScale))
            zScale--;
    }
    /* Only re-pack earlier palette matrices if zScale actually had to decrease! */
    if (zScale != initZScale) {
        for (unsigned p = 0; p < np; p++)
            tryPackGte(s_gtePal[p], s_palMv[p], mh.shift, zScale);
    }
    for (unsigned p = 0; p < np && !anyNear; p++) anyNear = limbIsNear(s_gtePal[p]);

    /* Configure GTE screen projection */
    write<Register::OFX>((uint32_t)(s_camOfx << 16));
    write<Register::OFY>((uint32_t)(s_camOfy << 16));
    write<Register::H>((uint32_t)s_camH);
    write<Register::ZSF3>(1);
    write<Register::ZSF4>(1);

    const uint8_t blink = s_hurtBlink[mi];
    const uint32_t tintRgb = s_w->modelTint[mi];
    const bool fastAsm = (!isSky && zScale >= kBossZScaleBits);

    ChainFast cf;
    chainFastBegin(cf);
    SrLimbDrawArgs da;
    da.arena = cf.arena;
    da.ot    = cf.ot;
    da.used  = cf.used;
    da.cap   = cf.cap;
    da.prims = 0;
    da.words = 0;
    da.zShift = (uint32_t)(8 + (zScale - kBossZScaleBits) - g_boss_depth_fine);
    da.tintRgb = tintRgb;

    /* the four side planes for a ball: its middle further out than the radius times these */
    const Section *balls = sec.ball;
    const int32_t planeL = s_w->plane[0], planeR = s_w->plane[1], planeU = s_w->plane[2], planeD = s_w->plane[3];

    uint32_t lastPi = 0xFFFFFFFFu, litFor = 0, litTint = 0;
    int totalDrawn = 0;
    const bool anyMat = matStates(m, mi);
    /* the material of the limb before */
    unsigned lastMat = ~0u, cullMode = 0;
    const uint8_t *me = nullptr;
    const MatState *st = nullptr;
    uint16_t texIdx = 0, mflags = 0;
    uint32_t blend = 0, pageHi = 0, clutHi = 0, effTint = 0, flatBgr = 0;
    bool shown = false, isTrans = false, untex = false;

    /* the ordinary limbs go through srLimbRun, up to the next one that needs something else */
    SrLimbRun run;
    const uint8_t *const limb0 = limS->data + mh.fl * 16u;
    SrLimbLook *const looks = s_w->look + mh.fm;
    const bool runs = fastAsm && balls && mh.fm + mh.nm <= kMaxLooks && !((uintptr_t)(balls->data) & 3u) && !((uintptr_t)(limS->data) & 3u);
    if (runs) {
        /* the looks of the picture before are good while nothing they were made from has changed */
        const uint32_t key[3] = {tintRgb | (uint32_t)blink << 24, s_w->modelCol[mi],
                                 (uint32_t)s_w->modelAlpha[mi] | (uint32_t)(g_boss_draw_alpha & 0xffff) << 8};
        uint32_t *const kept = s_w->lookKey[mi];
        if (kept[0] != key[0] || kept[1] != key[1] || kept[2] != key[2]) {
            for (unsigned k = 0; k < mh.nm; k++) looks[k].kind = 0;
            kept[0] = key[0]; kept[1] = key[1]; kept[2] = key[2];
        }
        if (anyMat) /* a material that is animated now has the look of this picture only */
            for (unsigned k = 0; k < mh.nm && k < kMaxMats; k++)
                if (s_w->mat[k].what) looks[k].kind = 0;
        for (unsigned k = 0; k < mh.nm; k++) /* and so has a texture that moves */
            if (looks[k].kind >= 3) looks[k].kind = 0;
        run.end = limb0 + mh.nl * 16u;
        run.gtePal = &s_gtePal[0][0];
        run.reach = reach;
        run.vis = vis;
        run.looks = looks;
        run.nm = mh.nm;
        run.da = &da;
        run.verts = vtxS->data + mh.fv * kVtxBytes;
        run.faces = facS->data + mh.ff * 8u;
        run.np = np;
        run.camH = s_camH;
        run.ofx = s_camOfx; run.sideX = sideX; run.ofy = s_camOfy; run.sideY = sideY;
        run.planeL = planeL; run.planeR = planeR; run.planeU = planeU; run.planeD = planeD;
        run.matReach = matReach;
        run.drawWin = srLimbDrawWin;
    }
    /* what srLimbDraw left out of the limb just drawn: a point behind the camera or far out */
    auto splitNear = [&](uint32_t before = 0) __attribute__((noinline)) {
        s_paint = false; /* (left by the last limb that was not srLimbRun's) */
        s_before = before;
        cf.used = da.used; cf.prims = da.prims; cf.words = da.words;
        chainFastEnd(cf);
        totalDrawn += (int)da.prims + nearFaces(da, zScale);
        da.prims = 0; da.words = 0;
        chainFastBegin(cf);
        da.used = cf.used;
    };

    SrLimbMove moves[8], move = {}; /* a model has at most 6 materials that move (boss 3's arena) */
    unsigned nMoves = 0;
    run.moves = moves;
    for (unsigned li = 0; li < mh.nl; li++) {
        if (runs) {
            run.le = limb0 + li * 16u;
            run.ball = balls->data + (mh.fl + li) * 8u;
            run.lastPi = lastPi;
            do {
                run.split = 0;
                srLimbRun(&run);
                if (run.split) {
                    const SrLimbLook &was = looks[run.le[-16 + 10]];
                    if (was.kind >= 3) da.verts = movedTexels(da.verts, da.nv, da.uv);
                    splitNear(was.kind >= 3 ? moves[was.kind - 3].window : 0);
                }
            } while (run.split);
            lastPi = run.lastPi;
            li = (unsigned)(run.le - limb0) / 16u;
            if (li >= mh.nl) break;
        }
        const uint8_t *le = limb0 + li * 16u;
        const unsigned pi     = le16(le + 0);
        const unsigned fv     = le16(le + 2);
        const unsigned countV = le16(le + 4);
        const unsigned ff     = le16(le + 6);
        const unsigned nf     = le16(le + 8);
        const unsigned matIdx = le[10];
        const unsigned visN   = le[11];
        const uint8_t  visDef = le[12];
        const uint8_t  lflags = le[13];
        if (countV == 0 || nf == 0) continue;

        if (vis) {
            if (visN != 0xFFu && visN < 64u && !vis[visN]) continue;
        } else if (visN != 0xFFu && !visDef) {
            continue;
        }

        const int16_t *const ball = balls ? reinterpret_cast<const int16_t *>(balls->data) + (mh.fl + li) * 4u : nullptr;
        bool near = pi < np && anyNear;
        if (ball && (uint16_t)ball[3] != 0xffffu && pi < np && !(lflags & 1u)) {
            if (pi != lastPi) {
                gteLoadFast(s_gtePal[pi]);
                lastPi = pi;
            }
            if (!reach[pi]) reach[pi] = matReach(s_gtePal[pi]);
            write<Register::VXY0, Unsafe>((uint32_t)(uint16_t)ball[0] | (uint32_t)(uint16_t)ball[1] << 16);
            write<Register::VZ0, Safe>((uint32_t)(uint16_t)ball[2]);
            Kernels::rtv0tr();
            const int32_t x = (int32_t)readRaw<Register::MAC1>(), y = (int32_t)readRaw<Register::MAC2>(), z = (int32_t)readRaw<Register::MAC3>(),
                          r = (int32_t)(((uint32_t)(uint16_t)ball[3] * reach[pi]) >> 4) + 4;
            if (z + r < 0 || x * s_camH + z * s_camOfx < -r * planeL || x * s_camH - z * sideX > r * planeR ||
                y * s_camH + z * s_camOfy < -r * planeU || y * s_camH - z * sideY > r * planeD) continue;
            /* no point behind the camera, no face larger than half of what the GPU can draw */
            near = z - r < 16 || (z - r) * 128 < r * s_camH;
        }

        if (matIdx != lastMat) { /* most limbs share the material of the one before */
        lastMat = matIdx;
        me = matS->data + (mh.fm + (matIdx < mh.nm ? matIdx : 0u)) * 28u;
        st = anyMat && matIdx < kMaxMats && s_w->mat[matIdx].what ? &s_w->mat[matIdx] : nullptr;
        texIdx = st && (st->what & 2u) ? st->tex : le16(me + 0);
        mflags = le16(me + 2);
        const uint32_t diffRgba = le32(me + 4), lit = le32(me + 24); /* alpha << 24 | light mask << 16 | ambient */
        /* the DS's polygon alpha: 0 is not drawn; the console has half, and a quarter added for the faint ones */
        unsigned alpha = st && (st->what & 1u) ? st->alpha : s_w->modelAlpha[mi] != 0xffu ? s_w->modelAlpha[mi] : lit >> 24 & 31u;
        if (g_boss_draw_alpha < 255) alpha = (alpha * (unsigned)g_boss_draw_alpha + 127u) / 255u;
        shown = alpha != 0;
        const bool keep = runs && !st && matIdx < mh.nm;
        if (!shown) {
            if (keep) looks[matIdx].kind = 2;
            continue;
        }
        isTrans = alpha < 24u || (mflags & kMfClearTex);
        blend = alpha < 8u ? 3u << 5 : 0u;
        untex = (texIdx == 0xFFFFu || texIdx >= mh.nt);

        pageHi = clutHi = 0;
        const uint16_t ovrClut = (matIdx < kMaxMatOvr) ? s_w->matClutOvr[mi][matIdx] : 0xFFFFu;
        if (!untex) {
            const uint8_t *te = texS->data + (mh.ft + texIdx) * 12u;
            const unsigned pg = te[0];
            const unsigned palIdx = le16(te + 2);
            pageHi = (texpageAttr(pg) | blend | (te[1] & 16u) << 3) << 16; /* 16: 8 bits a texel (REG-150) */
            if (ovrClut != 0xFFFFu) clutHi = clutAttr(ovrClut) << 16;
            else if (blink == 1)    clutHi = s_whiteClutHi;
            else if (blink == 2)    clutHi = s_redClutHi;
            else                    clutHi = clutAttr(palIdx) << 16;
        }
        /* Keep weak-point / damage CLUT overrides full brightness (neutral 0x808080) even underwater! */
        effTint = (ovrClut != 0xFFFFu) ? 0x00808080u : tintRgb;
        const uint32_t dif15 = st && (st->what & 1u) ? st->dif
                                                     : (diffRgba >> 19 & 31u) | (diffRgba >> 6 & 0x3e0u) | (diffRgba << 7 & 0x7c00u);
        if (ovrClut == 0xFFFFu && !(lit & 0x70000u)) {
            /* no light: the material's own colour (REG-149), under the scene's tint when there are no stage lights */
            const uint32_t own = tint15(dif15);
            if (s_w->lightOn || tintRgb == 0x00808080u) effTint = own;
            else {
                effTint = 0;
                for (unsigned k = 0; k < 24; k += 8) effTint |= ((own >> k & 255u) * (tintRgb >> k & 255u) >> 7 & 255u) << k;
            }
        } else if (s_w->lightOn && ovrClut == 0xFFFFu) {
            const uint32_t own = s_w->modelCol[mi],
                           col = st && (st->what & 1u) ? dif15 | (uint32_t)st->amb << 16 : own ? own : dif15 | lit << 16,
                           key = (col & 0x7fff7fffu) | (lit >> 16 & 1u) << 15 | (lit >> 17 & 1u) << 31;
            if (key != litFor) {
                uint16_t on[3];
                for (unsigned k = 0; k < 3; k++) on[k] = lit >> (16 + k) & 1u ? s_w->light[k] : 0;
                litTint = pm1LitTint(on, col & 0x7fffu, col >> 16 & 0x7fffu);
                litFor = key;
            }
            effTint = litTint;
        }
        const uint32_t flat8 = (dif15 & 31u) << 3 | (dif15 & 0x3e0u) << 6 | (dif15 & 0x7c00u) << 9;
        flatBgr = (blink == 1) ? 0xFFFFFFu : ((blink == 2) ? 0x6060FFu : flat8 | (flat8 >> 5 & 0x070707u));

        const bool cullBack  = (mflags & kMfCullBack) != 0;
        const bool cullFront = (mflags & kMfCullFront) != 0;
        cullMode = (cullBack && !cullFront) ? 1u : ((cullFront && !cullBack) ? 2u : 0u);
        if (isTrans) effTint |= 0x02000000u; /* the packets' see-through bit: srLimbDraw takes it with the colour */
        const SrLimbLook look = {(uint16_t)(pageHi >> 16), (uint8_t)cullMode, 1, clutHi, effTint};
        if (!untex && (mflags & kMfUvAnim)) {
            const uint8_t *te = texS->data + (mh.ft + texIdx) * 12u;
            const unsigned w = le16(te + 8), h = le16(te + 10);
            const bool now = st && (st->what & 4u);
            const int e = now ? st->e : ((int32_t)le32(me + 16) * (int)w) >> 12, f = now ? st->f : ((int32_t)le32(me + 20) * (int)h) >> 12;
            move.window = 0xe2000000u | (-w & 255u) >> 3 | (-h & 255u) >> 3 << 5 | (uint32_t)le16(te + 4) >> 3 << 10 | (uint32_t)le16(te + 6) >> 3 << 15;
            move.wrap = (uint16_t)((w - 1u) | (h - 1u) << 8);
            move.shift = (uint16_t)(((uint32_t)e & (w - 1u)) | ((uint32_t)f & (h - 1u)) << 8);
            if (runs && matIdx < mh.nm && nMoves < 8) { /* (this picture's only: made again in the next) */
                looks[matIdx] = look;
                looks[matIdx].kind = (uint8_t)(3u + nMoves);
                moves[nMoves++] = move;
            }
        } else if (keep && !untex)
            looks[matIdx] = look;
        } else if (!shown) continue;
        da.tintRgb = effTint;
        const uint8_t *baseV = vtxS->data + (mh.fv + fv) * kVtxBytes;
        const uint8_t *baseF = facS->data + (mh.ff + ff) * 8u;
        const bool mixedPal = (lflags & 1u) != 0;
        s_paint = (lflags & 2u) != 0 && blink == 0;
        s_before = untex && isTrans ? 0xE1000200u | blend : 0;
        bool moving = (mflags & kMfUvAnim) && !untex;
        if (moving && (lflags & kLimbTexels)) {
            da.uv = (le16(le + 14) + move.shift) & move.wrap;
            if (fastAsm) {
                if (pi != lastPi && pi < np) {
                    gteLoadFast(s_gtePal[pi]);
                    lastPi = pi;
                }
                da.verts = baseV; da.faces = baseF;
                da.nv = countV; da.nf = nf;
                da.pageHi = pageHi; da.clutHi = clutHi;
                da.cullMode = cullMode;
                da.near = near;
                da.window = move.window;
                srLimbDrawWin(&da);
                if (da.near && da.left) {
                    da.verts = movedTexels(baseV, countV, da.uv);
                    splitNear(move.window);
                }
                continue;
            }
            baseV = movedTexels(baseV, countV, da.uv);
            s_before = move.window;
            moving = false;
        }

        if (fastAsm && !untex && !moving && !s_paint) {
            da.verts = baseV; da.faces = baseF;
            da.nv = countV; da.nf = nf;
            da.pageHi = pageHi; da.clutHi = clutHi;
            da.cullMode = cullMode;
            if (!mixedPal) {
                if (pi != lastPi && pi < np) {
                    gteLoadFast(s_gtePal[pi]);
                    lastPi = pi;
                }
                da.near = near;
                srLimbDraw(&da);
                if (da.near && da.left) splitNear();
            } else {
                da.near = anyNear;
                srLimbDrawMixed(&da, &s_gtePal[0][0], &lastPi);
            }
        } else {
            /* Commit any pending assembly prims before C++ chainPrim calls */
            if (da.prims) {
                cf.used = da.used; cf.prims = da.prims; cf.words = da.words;
                chainFastEnd(cf);
                totalDrawn += (int)da.prims;
                da.prims = 0; da.words = 0;
            }
            if (!mixedPal && pi < np && pi != lastPi) {
                gteLoadFast(s_gtePal[pi]);
                lastPi = pi;
            }
            if (moving) {
                const FaceLook look = {pageHi, clutHi, effTint, cullMode, isTrans, zScale, isSky};
                totalDrawn += emitMoving(baseV, baseF, countV, nf, me, texS->data + (mh.ft + texIdx) * 12u,
                                         st && (st->what & 4u) ? st : nullptr, mflags, look);
            } else if (mixedPal) {
                /* Per-vertex palette transform for mixed translucent/sky limbs */
                const unsigned nvC = countV > 64 ? 64 : countV;
                for (unsigned vi = 0; vi < nvC; vi++) {
                    const uint8_t *vp = baseV + vi * kVtxBytes;
                    const unsigned vpi = le16(vp + 6);
                    if (vpi != lastPi && vpi < np) {
                        gteLoadFast(s_gtePal[vpi]);
                        lastPi = vpi;
                    }
                    srLimbTransform(&s_rec[vi], vp, 1);
                }
                totalDrawn += emitFacesFallback(baseV, baseF, countV, nf, pageHi, clutHi, cullMode,
                                                isTrans, untex, flatBgr, effTint, zScale, isSky, kPreMixed);
            } else {
                totalDrawn += emitFacesFallback(baseV, baseF, countV, nf, pageHi, clutHi, cullMode,
                                                isTrans, untex, flatBgr, effTint, zScale, isSky, kPreNone);
            }
            chainFastBegin(cf);
            da.used = cf.used;
        }
    }

    s_before = 0;
    s_paint = false;
    if (da.prims) {
        cf.used = da.used; cf.prims = da.prims; cf.words = da.words;
        chainFastEnd(cf);
        totalDrawn += (int)da.prims;
    }
    return totalDrawn;
}

int boss_model_draw(const BossModel *m, int list) {
    if (!m || !m->posed) return 0;
    return boss_ps1_model_draw_ex(m, m->palette, &m->mdl_mtx, nullptr, list);
}

}  // extern "C"

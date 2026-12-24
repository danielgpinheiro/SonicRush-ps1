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
constexpr uint16_t kMfCullBack = 0x100u, kMfCullFront = 0x200u, kMfTrans = 0x10u;
constexpr int kBossZScaleBits = 3; /* 8 GTE units per DS pixel -> SZ3=16..44800 maps 2..5600 DS px */

struct Section { char tag[4]; const uint8_t *data; uint32_t size; };
struct MdlHeader {
    uint8_t shift;
    uint16_t nj, np, nm, nt, nl, nv, nf;
    uint32_t fj, fp, fm, ft, fl, fv, ff;
};

struct LocalJnt { int32_t t[3]; int32_t r[9]; int32_t s[3]; };

struct PalFree { dcm_mtx_t *ptr; uint16_t cap; };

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
    PalFree palFree[48];
    uint32_t palFreeN;
    LocalJnt locA[64], locB[64];
    int32_t world[64][12];
    int32_t palMv[64][12];
    uint32_t gtePal[64][8];
    SrLimbRec rec[64];
};
static BossPs1Work *s_w = nullptr;

/* Tiny resident B<N>.PAK state (< 512 B .bss) */
static Section s_sec[24];
static unsigned s_nsec = 0;
static unsigned s_nmdls = 0;
static uint16_t s_pageX[kMaxBossPages], s_pageY[kMaxBossPages];
static uint16_t s_clutX[kMaxBossCluts], s_clutY[kMaxBossCluts];
static unsigned s_npage = 0, s_nclut = 0;
static uint32_t s_whiteClutHi = 0, s_redClutHi = 0;
static bool s_pakReady = false;

/* Extra Boss streamed tail files (ZEXD/VSSN/VSBZ) cached LBA/size if present */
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
static const Section *findSec(const char *t) {
    for (unsigned i = 0; i < s_nsec; i++)
        if (s_sec[i].tag[0] == t[0] && s_sec[i].tag[1] == t[1] && s_sec[i].tag[2] == t[2] && s_sec[i].tag[3] == t[3])
            return &s_sec[i];
    return nullptr;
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
    int32_t r[12];
    for (int i = 0; i < 3; i++) {
        const int64_t a0 = a[i * 3 + 0], a1 = a[i * 3 + 1], a2 = a[i * 3 + 2];
        r[i * 3 + 0] = (int32_t)((a0 * b[0] + a1 * b[3] + a2 * b[6]) >> 12);
        r[i * 3 + 1] = (int32_t)((a0 * b[1] + a1 * b[4] + a2 * b[7]) >> 12);
        r[i * 3 + 2] = (int32_t)((a0 * b[2] + a1 * b[5] + a2 * b[8]) >> 12);
    }
    const int64_t tx = a[9], ty = a[10], tz = a[11];
    r[9]  = (int32_t)((tx * b[0] + ty * b[3] + tz * b[6]) >> 12) + b[9];
    r[10] = (int32_t)((tx * b[1] + ty * b[4] + tz * b[7]) >> 12) + b[10];
    r[11] = (int32_t)((tx * b[2] + ty * b[5] + tz * b[8]) >> 12) + b[11];
    memcpy(out, r, sizeof(r));
}

static inline void readDcmMtxFx(const dcm_mtx_t *m, int32_t out[12]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 3; c++)
            out[r * 3 + c] = boss_mtx_fx(m, r, c);
}
static inline void writeDcmMtxFx(dcm_mtx_t *m, const int32_t in[12]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 3; c++)
            boss_mtx_set_fx(m, r, c, in[r * 3 + c]);
}

/* Load bind locals for model mi from MJNT into dst[0..nj-1]. */
__attribute__((optimize("O2")))
static void loadBindLocals(unsigned mi, LocalJnt *dst) {
    const Section *jnt = findSec("MJNT");
    const MdlHeader &mh = s_mdls[mi];
    const unsigned nj = mh.nj > 64 ? 64 : mh.nj;
    for (unsigned j = 0; j < nj; j++) {
        const uint8_t *je = jnt->data + (mh.fj + j) * 64u;
        const int32_t *q = reinterpret_cast<const int32_t *>(je + 4);
        dst[j].t[0] = q[0]; dst[j].t[1] = q[1]; dst[j].t[2] = q[2];
        for (int k = 0; k < 9; k++) dst[j].r[k] = q[3 + k];
        dst[j].s[0] = q[12]; dst[j].s[1] = q[13]; dst[j].s[2] = q[14];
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

        /* Translation: adaptive Q(12-tShift) int16[3] -> Q12 int32[3] */
        if (tm == 1u) {
            dst[j].t[0] = dst[j].t[1] = dst[j].t[2] = 0;
        } else if (tm == 2u || (tm == 3u && !interp)) {
            const int16_t *p = reinterpret_cast<const int16_t *>(pool + to + (tm == 3u ? s0 : 0u) * 6u);
            dst[j].t[0] = (int32_t)p[0] << tShift;
            dst[j].t[1] = (int32_t)p[1] << tShift;
            dst[j].t[2] = (int32_t)p[2] << tShift;
        } else if (tm == 3u) {
            const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + to + s0 * 6u);
            const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + to + s1 * 6u);
            dst[j].t[0] = (((int32_t)p0[0] * wa + (int32_t)p1[0] * wb) << tShift) / sp;
            dst[j].t[1] = (((int32_t)p0[1] * wa + (int32_t)p1[1] * wb) << tShift) / sp;
            dst[j].t[2] = (((int32_t)p0[2] * wa + (int32_t)p1[2] * wb) << tShift) / sp;
        }

        /* Scale: adaptive Q(12-sShift) int16[3] -> Q12 int32[3] */
        if (sm == 1u) {
            dst[j].s[0] = dst[j].s[1] = dst[j].s[2] = 4096;
        } else if (sm == 2u || (sm == 3u && !interp)) {
            const int16_t *p = reinterpret_cast<const int16_t *>(pool + so + (sm == 3u ? s0 : 0u) * 6u);
            dst[j].s[0] = (int32_t)p[0] << sShift;
            dst[j].s[1] = (int32_t)p[1] << sShift;
            dst[j].s[2] = (int32_t)p[2] << sShift;
        } else if (sm == 3u) {
            const int16_t *p0 = reinterpret_cast<const int16_t *>(pool + so + s0 * 6u);
            const int16_t *p1 = reinterpret_cast<const int16_t *>(pool + so + s1 * 6u);
            dst[j].s[0] = (((int32_t)p0[0] * wa + (int32_t)p1[0] * wb) << sShift) / sp;
            dst[j].s[1] = (((int32_t)p0[1] * wa + (int32_t)p1[1] * wb) << sShift) / sp;
            dst[j].s[2] = (((int32_t)p0[2] * wa + (int32_t)p1[2] * wb) << sShift) / sp;
        }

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
    const Section *jnt = findSec("MJNT");
    const Section *pal = findSec("MPAL");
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
                for (int i = 0; i < 3; i++) {
                    pwu[i * 3 + 0] = (int32_t)(((int64_t)pw[i * 3 + 0] * pi[i]) >> 12);
                    pwu[i * 3 + 1] = (int32_t)(((int64_t)pw[i * 3 + 1] * pi[i]) >> 12);
                    pwu[i * 3 + 2] = (int32_t)(((int64_t)pw[i * 3 + 2] * pi[i]) >> 12);
                }
                sr::mtx43Mul(w, rs, ps, pwu);
                for (int k = 9; k < 12; k++) w[k] += pw[k];
                for (int c = 0; c < 3; c++) {
                    acc[j][c] = (int32_t)(((int64_t)pa[c] * sc[c]) >> 12);
                    invAcc[j][c] = (acc[j][c] != 0) ? (int32_t)((16777216LL) / acc[j][c]) : 4096;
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
                invAcc[j][c] = (sc[c] != 0) ? (int32_t)((16777216LL) / sc[c]) : 4096;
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
            memcpy(m12, s_world[joint], sizeof(m12));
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
 * loaded, until the pieces fit (depth 5 = up to 1024 pieces of one face). Sky only: a dome around the camera has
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
struct SkyV { int16_t x, y, z; uint8_t u, v; int32_t sxy, sz, vz; };
/* the split also serves the models (REG-082): their pieces sort at model depth (s_splitSky
 * false: OT 120..880 from s_splitZShift) and keep the model's back-face culling (s_splitCull) */
static bool s_splitSky = true;
static int s_splitZShift = 0;
static unsigned s_splitCull = 0;
static inline void skyProject(SkyV &a) {
    write<Register::VXY0, Unsafe>((uint32_t)(uint16_t)a.x | ((uint32_t)(uint16_t)a.y << 16));
    write<Register::VZ0, Safe>((uint32_t)(uint16_t)a.z);
    Kernels::rtps();
    a.sxy = (int32_t)readRaw<Register::SXY2>();
    a.sz = (int32_t)readRaw<Register::SZ3>();
    a.vz = (int32_t)readRaw<Register::MAC3>();
}
static inline SkyV skyMid(const SkyV &a, const SkyV &b) {
    SkyV m;
    m.x = (int16_t)((a.x + b.x) >> 1); m.y = (int16_t)((a.y + b.y) >> 1); m.z = (int16_t)((a.z + b.z) >> 1);
    m.u = (uint8_t)((a.u + b.u + 1) >> 1); m.v = (uint8_t)((a.v + b.v + 1) >> 1);
    skyProject(m);
    return m;
}
static int skyTri(const SkyV &a, const SkyV &b, const SkyV &c, int depth, uint32_t cmd, bool untextured,
                  uint32_t pageHi, uint32_t clutHi) {
    const int minSz = 2;
    const bool front = a.sz >= minSz && b.sz >= minSz && c.sz >= minSz;
    if (a.sz < minSz && b.sz < minSz && c.sz < minSz) return 0;   /* wholly behind */
    const int16_t x0 = (int16_t)(a.sxy & 0xFFFF), y0 = (int16_t)(a.sxy >> 16);
    const int16_t x1 = (int16_t)(b.sxy & 0xFFFF), y1 = (int16_t)(b.sxy >> 16);
    const int16_t x2 = (int16_t)(c.sxy & 0xFFFF), y2 = (int16_t)(c.sxy >> 16);
    int16_t minX = x0, maxX = x0, minY = y0, maxY = y0;
    if (x1 < minX) minX = x1; if (x1 > maxX) maxX = x1; if (y1 < minY) minY = y1; if (y1 > maxY) maxY = y1;
    if (x2 < minX) minX = x2; if (x2 > maxX) maxX = x2; if (y2 < minY) minY = y2; if (y2 > maxY) maxY = y2;
    if (front) {
        if (maxX < 0 || minX >= 320 || maxY < 0 || minY >= 240) return 0;
        const bool fits = minX >= -1020 && maxX <= 1020 && minY >= -510 && maxY <= 510 &&
                          (int)maxX - (int)minX < 1020 && (int)maxY - (int)minY < 508;
        if (fits) {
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
            uint32_t *p = chainPrim(untextured ? 4 : 7, otz);
            if (!p) return 0;
            if (untextured) {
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
    const SkyV ab = skyMid(a, b), bc = skyMid(b, c), ca = skyMid(c, a);
    return skyTri(a, ab, ca, depth - 1, cmd, untextured, pageHi, clutHi) +
           skyTri(ab, b, bc, depth - 1, cmd, untextured, pageHi, clutHi) +
           skyTri(ca, bc, c, depth - 1, cmd, untextured, pageHi, clutHi) +
           skyTri(ab, bc, ca, depth - 1, cmd, untextured, pageHi, clutHi);
}
static SkyV skyVert(const uint8_t *verts, unsigned i) {
    const uint8_t *v = verts + i * kVtxBytes;
    SkyV r;
    r.x = (int16_t)le16(v + 0); r.y = (int16_t)le16(v + 2); r.z = (int16_t)le16(v + 4);
    r.u = v[8]; r.v = v[9];
    skyProject(r);
    return r;
}

/* the near-plane clip (view z >= s_splitNear, Sutherland-Hodgman in model space, the new vertices through RTPS),
 * then the pieces in front that still overflow the GPU's limits split by skyTri (depth 3) */
static int32_t s_splitNear = 16;
static SkyV skyLerpNear(const SkyV &a, const SkyV &b) {
    const int32_t t = (int32_t)(((int64_t)(s_splitNear - a.vz) << 12) / (b.vz - a.vz));
    SkyV m;
    m.x = (int16_t)(a.x + (((b.x - a.x) * t) >> 12));
    m.y = (int16_t)(a.y + (((b.y - a.y) * t) >> 12));
    m.z = (int16_t)(a.z + (((b.z - a.z) * t) >> 12));
    m.u = (uint8_t)(a.u + (((b.u - a.u) * t) >> 12));
    m.v = (uint8_t)(a.v + (((b.v - a.v) * t) >> 12));
    skyProject(m);
    return m;
}
static int skyClipTri(const SkyV &a, const SkyV &b, const SkyV &c, uint32_t cmd, bool untextured,
                      uint32_t pageHi, uint32_t clutHi) {
    const SkyV *in[3] = {&a, &b, &c};
    SkyV out[4];
    int n = 0;
    for (int i = 0; i < 3; i++) {
        const SkyV &p = *in[i], &q = *in[(i + 1) % 3];
        const bool pin = p.vz >= s_splitNear, qin = q.vz >= s_splitNear;
        if (pin) out[n++] = p;
        if (pin != qin) out[n++] = skyLerpNear(p, q);
    }
    if (n < 3) return 0;
    int d = skyTri(out[0], out[1], out[2], 3, cmd, untextured, pageHi, clutHi);
    if (n == 4) d += skyTri(out[0], out[2], out[3], 3, cmd, untextured, pageHi, clutHi);
    return d;
}
static int skySplitFace(const uint8_t *verts, const uint8_t *fe, uint32_t cmd, bool untextured,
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
/* Can a limb with this matrix reach the camera's plane, or be too large for the GPU's limits? A point is at most 32767
 * from the model's origin; most models are far from both. */
static inline bool limbIsNear(const uint32_t g[8]) {
    auto mag = [](uint32_t v) { const int32_t s = (int16_t)v; return (uint32_t)(s < 0 ? -s : s); };
    const int32_t reach = (int32_t)((mag(g[3]) + mag(g[3] >> 16) + mag(g[4])) * 8u);
    return (int32_t)g[7] - reach < reach / 2 + 16;
}
/* The faces of a limb that srLimbDraw has just left out: one that passes the camera's plane, one larger than the GPU can
 * draw. The limb's matrix is still loaded. */
__attribute__((noinline, optimize("Os"))) static int nearFaces(const SrLimbDrawArgs &da, int zScale) {
    s_splitSky = false;
    s_splitZShift = kBossZScaleBits - zScale;
    s_splitCull = da.cullMode;
    s_splitNear = modelNear();
    int drawn = 0;
    for (unsigned f = 0; f < da.nf; f++) {
        const uint8_t *fe = da.faces + f * 8;
        const unsigned n = fe[0];
        unsigned front = 0;
        int x0 = 32767, x1 = -32768, y0 = 32767, y1 = -32768;
        for (unsigned k = 0; k < n; k++) {
            const uint8_t *r = SR_LIMB_PAD + fe[4 + k] * 8u;
            const int x = (int16_t)le16(r), y = (int16_t)le16(r + 2);
            front += le16(r + 4) >= 16u;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
        if (front == 0) continue;
        if (front == n) {
            if (x1 < 0 || x0 >= 320 || y1 < 0 || y0 >= 240) continue;
            if (x1 - x0 < 1020 && y1 - y0 < 508 && x0 >= -1020 && x1 <= 1020 && y0 >= -510 && y1 <= 510) continue;
        }
        drawn += skySplitFace(da.verts, fe, 0x24000000u | (da.tintRgb & 0xffffffu), false, da.pageHi, da.clutHi);
    }
    return drawn;
}

static int emitFacesFallback(const uint8_t *verts, const uint8_t *faces, unsigned nv, unsigned nf,
                             uint32_t pageHi, uint32_t clutHi, unsigned cullMode,
                             bool isTrans, bool untextured, uint32_t flatBgr, uint32_t tintRgb,
                             int zScaleBits, bool isSky, bool preTransformed = false) {
    if (nv > 64) nv = 64;
    if (!preTransformed)
        srLimbTransform(s_rec, verts, nv);
    int drawn = 0;
    const int zToBaseShift = kBossZScaleBits - zScaleBits;
    const uint32_t rgb = tintRgb & 0x00FFFFFFu;
    const uint32_t cmdTri = untextured ? (isTrans ? 0x22000000u : 0x20000000u) : ((isTrans ? 0x26000000u : 0x24000000u) | rgb);
    const uint32_t cmdQud = untextured ? (isTrans ? 0x2A000000u : 0x28000000u) : ((isTrans ? 0x2E000000u : 0x2C000000u) | rgb);
    const uint32_t colWord = untextured ? (cmdTri | (flatBgr & 0xFFFFFFu)) : cmdTri;
    const uint32_t colWordQ = untextured ? (cmdQud | (flatBgr & 0xFFFFFFu)) : cmdQud;

    for (unsigned fi = 0; fi < nf; fi++) {
        const uint8_t *fe = faces + fi * 8;
        const unsigned n = fe[0];
        const unsigned i0 = fe[4], i1 = fe[5], i2 = fe[6], i3 = fe[7];
        const int32_t sz0 = s_rec[i0].sz, sz1 = s_rec[i1].sz, sz2 = s_rec[i2].sz;
        const int minSz = isSky ? 2 : 12;
        const int32_t xy0 = s_rec[i0].sxy, xy1 = s_rec[i1].sxy, xy2 = s_rec[i2].sxy;
        const int32_t sz3 = n == 4 ? s_rec[i3].sz : sz0;
        const int32_t xy3 = n == 4 ? s_rec[i3].sxy : 0;
        if (sz0 < minSz || sz1 < minSz || sz2 < minSz || sz3 < minSz) {
            if (!preTransformed) {
                s_splitSky = isSky;
                s_splitZShift = zToBaseShift;
                s_splitCull = isSky ? 0 : cullMode;
                s_splitNear = isSky ? 16 : modelNear();
                drawn += skySplitFace(verts, fe, untextured ? colWord : cmdTri, untextured, pageHi, clutHi);
                continue;
            }
            continue;
        }
        /* Enforce exact PS1 GPU hardware limits: 11-bit signed coords [-1020..1020] and span < 1020x508. */
        int16_t x0 = (int16_t)(xy0 & 0xFFFF), y0 = (int16_t)(xy0 >> 16);
        int16_t x1 = (int16_t)(xy1 & 0xFFFF), y1 = (int16_t)(xy1 >> 16);
        int16_t x2 = (int16_t)(xy2 & 0xFFFF), y2 = (int16_t)(xy2 >> 16);
        int16_t minX = x0, maxX = x0, minY = y0, maxY = y0;
        if (x1 < minX) minX = x1; if (x1 > maxX) maxX = x1;
        if (y1 < minY) minY = y1; if (y1 > maxY) maxY = y1;
        if (x2 < minX) minX = x2; if (x2 > maxX) maxX = x2;
        if (y2 < minY) minY = y2; if (y2 > maxY) maxY = y2;
        if (n == 4) {
            int16_t x3 = (int16_t)(xy3 & 0xFFFF), y3 = (int16_t)(xy3 >> 16);
            if (x3 < minX) minX = x3; if (x3 > maxX) maxX = x3;
            if (y3 < minY) minY = y3; if (y3 > maxY) maxY = y3;
        }
        if (maxX < 0 || minX >= 320 || maxY < 0 || minY >= 240) continue;
        if (minX < -1020 || maxX > 1020 || minY < -510 || maxY > 510 ||
            (int)maxX - (int)minX >= 1020 || (int)maxY - (int)minY >= 508) {
            if (!preTransformed) {
                s_splitSky = isSky;
                s_splitZShift = zToBaseShift;
                s_splitCull = isSky ? 0 : cullMode;
                s_splitNear = isSky ? 16 : modelNear();
                drawn += skySplitFace(verts, fe, untextured ? colWord : cmdTri, untextured, pageHi, clutHi);
                continue;
            }
            continue;
        }

        if (cullMode != 0) {
            int32_t x0 = (int16_t)(xy0 & 0xFFFF), y0 = (int16_t)(xy0 >> 16);
            int32_t x1 = (int16_t)(xy1 & 0xFFFF), y1 = (int16_t)(xy1 >> 16);
            int32_t x2 = (int16_t)(xy2 & 0xFFFF), y2 = (int16_t)(xy2 >> 16);
            int32_t cross = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            bool ok = (cullMode == 1) ? (cross < 0) : (cross > 0);
            if (!ok && n == 4) {
                int32_t x3 = (int16_t)(xy3 & 0xFFFF), y3 = (int16_t)(xy3 >> 16);
                int32_t c2 = (x3 - x1) * (y2 - y1) - (y3 - y1) * (x2 - x1);
                ok = (cullMode == 1) ? (c2 < 0) : (c2 > 0);
            }
            if (!ok) continue;
        }

        int otz;
        int32_t avg = (n == 4) ? ((sz0 + sz1 + sz2 + sz3) >> 2) : (((sz0 + sz1 + sz2) * 1365) >> 12);
        if (isSky) {
            /* Depth-sort multi-layer skyboxes cleanly in OT 900..990 (so skyline/clouds draw in front of sky dome). */
            otz = 900 + (avg >> 7);
            if (otz < 900) otz = 900;
            if (otz > 990) otz = 990;
        } else {
            otz = modelOtz(avg, zToBaseShift);
        }

        if (untextured) {
            if (n == 4) {
                uint32_t *p = chainPrim(5, otz);
                if (!p) break;
                p[0] = colWordQ; p[1] = (uint32_t)xy0; p[2] = (uint32_t)xy1; p[3] = (uint32_t)xy2; p[4] = (uint32_t)xy3;
                drawn += 2;
            } else {
                uint32_t *p = chainPrim(4, otz);
                if (!p) break;
                p[0] = colWord; p[1] = (uint32_t)xy0; p[2] = (uint32_t)xy1; p[3] = (uint32_t)xy2;
                drawn += 1;
            }
        } else {
            const uint32_t uv0 = le16(verts + i0 * kVtxBytes + 8);
            const uint32_t uv1 = le16(verts + i1 * kVtxBytes + 8);
            const uint32_t uv2 = le16(verts + i2 * kVtxBytes + 8);
            if (n == 4) {
                const uint32_t uv3 = le16(verts + i3 * kVtxBytes + 8);
                uint32_t *p = chainPrim(9, otz);
                if (!p) break;
                p[0] = colWordQ;
                p[1] = (uint32_t)xy0; p[2] = uv0 | clutHi;
                p[3] = (uint32_t)xy1; p[4] = uv1 | pageHi;
                p[5] = (uint32_t)xy2; p[6] = uv2;
                p[7] = (uint32_t)xy3; p[8] = uv3;
                drawn += 2;
            } else {
                uint32_t *p = chainPrim(7, otz);
                if (!p) break;
                p[0] = colWord;
                p[1] = (uint32_t)xy0; p[2] = uv0 | clutHi;
                p[3] = (uint32_t)xy1; p[4] = uv1 | pageHi;
                p[5] = (uint32_t)xy2; p[6] = uv2;
                drawn += 1;
            }
        }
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

bool bossPakLoadFromCd(uint32_t pakLba, uint32_t pakSize, uint8_t *resBuf, uint32_t resCap,
                       uint8_t *scratch32k, uint32_t *outResEnd) {
    BossPs1Work *keepW = s_w;
    bossPakReset();
    s_w = keepW;
    if (!g_ps1GPU || !resBuf || !scratch32k || pakSize < 2048) return false;
    if (!s_w && !bossPakAllocWork()) return false;
    memset(s_w, 0, sizeof(BossPs1Work));
    for (unsigned mi = 0; mi < kMaxBossModels; mi++) {
        s_w->modelTint[mi] = 0x00808080u;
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
        else if (memcmp(e, "ZEXD", 4) == 0 || memcmp(e, "VSSN", 4) == 0 || memcmp(e, "VSBZ", 4) == 0) {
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
    static constexpr uint16_t kBossPageX[kMaxBossPages] = {
        448, 768, 832, 448, 512, 576, 640, 704, 768, 832, 896, 960
    };
    static constexpr uint16_t kBossPageY[kMaxBossPages] = {
          0,   0,   0, 256, 256, 256, 256, 256, 256, 256, 256, 256
    };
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
    const int sx = s_camOfx + (int)(((int64_t)ex * s_camH) / gz);
    const int sy = s_camOfy - (int)(((int64_t)ey * s_camH) / gz);
    if (outSx) *outSx = sx;
    if (outSy) *outSy = sy;
    if (outOtz) *outOtz = bossDepthToOt(gz >> 12, false);
    if (outScaleQ12) *outScaleQ12 = (int32_t)(((int64_t)s_camH << 24) / gz);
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
bool bossPakReadTailSec(const char *tag, uint8_t *dst, uint32_t cap, uint32_t *outSz) {
    for (unsigned i = 0; i < s_ntails; i++) {
        if (memcmp(s_tails[i].tag, tag, 4) == 0) {
            const uint32_t sz = s_tails[i].sz;
            const uint32_t aligned = (sz + 2047u) & ~2047u;
            if (aligned > cap) return false;
            if (!sr_cdReadBlocking(s_pakLba + (s_tails[i].off >> 11), aligned >> 11, dst))
                return false;
            if (outSz) *outSz = sz;
            return true;
        }
    }
    return false;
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
    /* Extra Boss material / pattern / SRT anims (.dcc/.dcp/.dct) are timing-only on PS1. */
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
     * the entries of this file */
    for (int pass = 0; pass < 2; pass++) {
        for (const Swap *e = all; e < all + mpls->size / 12u; e++) {
            if (e->pal != h || (targetMi >= 0 && (int)e->model != targetMi)) continue;
            if (e->model >= kMaxBossModels || e->mat >= kMaxMatOvr) continue;
            if (pass == 0) s_w->matClutOvr[e->model][e->mat] = 0xFFFFu;
            else if (e->file == fileIdx) s_w->matClutOvr[e->model][e->mat] = e->clut;
        }
    }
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

    poseHierarchy(mi, s_locA, m->palette);
    s_w->worldOwner = m;
    m->posed = 1;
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
        poseHierarchy(mi, s_locA, nullptr);
        s_w->worldOwner = m;
    }
    int32_t mdl12[12], res12[12];
    readDcmMtxFx(&m->mdl_mtx, mdl12);
    mtx43MulQ12(res12, s_world[joint], mdl12);
    writeDcmMtxFx(out, res12);
}

const dcm_matstate_t *boss_model_matstates(const BossModel *m) { (void)m; return NULL; }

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

__attribute__((optimize("O2")))
int boss_ps1_model_draw_ex(const BossModel *m, const dcm_mtx_t *pal, const dcm_mtx_t *mtx, const u8 *vis, int list) {
    if (list != 0) return 0; /* PS1 OT draws OP+PT+TR in one pass! */
    if (!s_pakReady || !m || !m->res || !m->res->loaded || !m->res->bytes || (m->flag & 1)) return 0;
    const unsigned mi = (unsigned)((uintptr_t)m->res->bytes - 1u);
    if (mi >= s_nmdls) return 0;
    const MdlHeader &mh = s_mdls[mi];
    if (mh.nl == 0 || mh.nv == 0 || mh.nf == 0) return 0;

    const Section *matS = findSec("MMAT"), *texS = findSec("MTEX"),
                  *limS = findSec("MLIM"), *vtxS = findSec("MVTX"), *facS = findSec("MFAC");
    if (!matS || !texS || !limS || !vtxS || !facS) return 0;

    /* Build world->view matrix V12 (row vectors) */
    int32_t V12[12];
    memcpy(V12, s_camRot, sizeof(s_camRot));
    V12[9]  = -(int32_t)(((int64_t)s_camEye[0] * s_camRot[0] + (int64_t)s_camEye[1] * s_camRot[3] + (int64_t)s_camEye[2] * s_camRot[6]) >> 12);
    V12[10] = -(int32_t)(((int64_t)s_camEye[0] * s_camRot[1] + (int64_t)s_camEye[1] * s_camRot[4] + (int64_t)s_camEye[2] * s_camRot[7]) >> 12);
    V12[11] = -(int32_t)(((int64_t)s_camEye[0] * s_camRot[2] + (int64_t)s_camEye[1] * s_camRot[5] + (int64_t)s_camEye[2] * s_camRot[8]) >> 12);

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
    for (unsigned p = 0; p < np; p++) {
        if (pal) {
            int32_t p12[12];
            readDcmMtxFx(&pal[p], p12);
            mtx43MulQ12(s_palMv[p], p12, mv12);
        } else {
            memcpy(s_palMv[p], mv12, sizeof(mv12));
        }
        while (zScale > -16 && !tryPackGte(s_gtePal[p], s_palMv[p], mh.shift, zScale))
            zScale--;
    }
    /* Only re-pack earlier palette matrices if zScale actually had to decrease! */
    if (zScale != initZScale) {
        for (unsigned p = 0; p < np; p++)
            tryPackGte(s_gtePal[p], s_palMv[p], mh.shift, zScale);
    }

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

    uint32_t lastPi = 0xFFFFFFFFu, litFor = 0, litTint = 0;
    int totalDrawn = 0;

    for (unsigned li = 0; li < mh.nl; li++) {
        const uint8_t *le = limS->data + (mh.fl + li) * 16u;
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

        const uint8_t *me = matS->data + (mh.fm + (matIdx < mh.nm ? matIdx : 0u)) * 28u;
        const uint16_t texIdx = le16(me + 0);
        const uint16_t mflags = le16(me + 2);
        const uint32_t diffRgba = le32(me + 4);
        const bool isTrans = (mflags & kMfTrans) != 0;
        const bool untex = (texIdx == 0xFFFFu || texIdx >= mh.nt);

        uint32_t pageHi = 0, clutHi = 0;
        const uint16_t ovrClut = (matIdx < kMaxMatOvr) ? s_w->matClutOvr[mi][matIdx] : 0xFFFFu;
        if (!untex) {
            const uint8_t *te = texS->data + (mh.ft + texIdx) * 12u;
            const unsigned pg = te[0];
            const unsigned palIdx = le16(te + 2);
            pageHi = texpageAttr(pg) << 16;
            if (ovrClut != 0xFFFFu) clutHi = clutAttr(ovrClut) << 16;
            else if (blink == 1)    clutHi = s_whiteClutHi;
            else if (blink == 2)    clutHi = s_redClutHi;
            else                    clutHi = clutAttr(palIdx) << 16;
        }
        /* Keep weak-point / damage CLUT overrides full brightness (neutral 0x808080) even underwater! */
        uint32_t effTint = (ovrClut != 0xFFFFu) ? 0x00808080u : tintRgb;
        if (s_w->lightOn && ovrClut == 0xFFFFu) {
            const uint32_t lit = le32(me + 24); /* light mask << 16 | ambient (pack_boss.py); 0: not lit */
            effTint = 0x00808080u;
            if (lit) {
                const uint32_t own = s_w->modelCol[mi],
                               col = own ? own : (diffRgba >> 19 & 31u) | (diffRgba >> 6 & 0x3e0u) | (diffRgba << 7 & 0x7c00u) |
                                                 lit << 16,
                               key = (col & 0x7fff7fffu) | (lit >> 16 & 1u) << 15 | (lit >> 17 & 1u) << 31;
                if (key != litFor) {
                    uint16_t on[3];
                    for (unsigned k = 0; k < 3; k++) on[k] = lit >> (16 + k) & 1u ? s_w->light[k] : 0;
                    litTint = pm1LitTint(on, col & 0x7fffu, col >> 16 & 0x7fffu);
                    litFor = key;
                }
                effTint = litTint;
            }
        }
        da.tintRgb = effTint;
        const uint32_t flatBgr = (blink == 1) ? 0xFFFFFFu : ((blink == 2) ? 0x6060FFu :
            (((diffRgba & 0xFFu) << 16) | (diffRgba & 0xFF00u) | ((diffRgba >> 16) & 0xFFu)));

        const bool cullBack  = (mflags & kMfCullBack) != 0;
        const bool cullFront = (mflags & kMfCullFront) != 0;
        const unsigned cullMode = (cullBack && !cullFront) ? 1u : ((cullFront && !cullBack) ? 2u : 0u);
        const uint8_t *baseV = vtxS->data + (mh.fv + fv) * kVtxBytes;
        const uint8_t *baseF = facS->data + (mh.ff + ff) * 8u;
        const bool mixedPal = (lflags & 1u) != 0;

        if (fastAsm && !isTrans && !untex) {
            da.verts = baseV; da.faces = baseF;
            da.nv = countV; da.nf = nf;
            da.pageHi = pageHi; da.clutHi = clutHi;
            da.cullMode = cullMode;
            if (!mixedPal) {
                if (pi != lastPi && pi < np) {
                    gteLoadFast(s_gtePal[pi]);
                    lastPi = pi;
                }
                srLimbDraw(&da);
                if (pi < np && limbIsNear(s_gtePal[pi])) {
                    cf.used = da.used; cf.prims = da.prims; cf.words = da.words;
                    chainFastEnd(cf);
                    totalDrawn += (int)da.prims + nearFaces(da, zScale);
                    da.prims = 0; da.words = 0;
                    chainFastBegin(cf);
                    da.used = cf.used;
                }
            } else {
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
            if (mixedPal) {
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
                                                isTrans, untex, flatBgr, effTint, zScale, isSky, true);
            } else {
                totalDrawn += emitFacesFallback(baseV, baseF, countV, nf, pageHi, clutHi, cullMode,
                                                isTrans, untex, flatBgr, effTint, zScale, isSky, false);
            }
            chainFastBegin(cf);
            da.used = cf.used;
        }
    }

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

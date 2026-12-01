/* P06 WP2: the GTE model path.  Geometry is P04's MDLH/MJNT/MPAL/MMAT/MTEX/MLIM/MVTX/MFAC; ANIM holds the
 * build-time decoded Q12 joint channels (or MPOS holds baked palette matrices). */
#pragma GCC optimize("O2")
#include "render/pm1.hh"
#include "srbuild.h"

#include <stdint.h>
#include <psyqo/gpu.hh>
#include <psyqo/gte-kernels.hh>
#include <psyqo/gte-registers.hh>
#include "gpu_chain.hh"
#include "render/limb_hot.hh"

extern psyqo::GPU *g_ps1GPU;

namespace {
constexpr uint32_t kPageBytes = 32768;
constexpr uint32_t kClutBytes = 32;
constexpr int kH = 100;
constexpr uint16_t kMfRepeatS = 1u, kMfRepeatT = 2u, kMfFlipS = 4u, kMfFlipT = 8u;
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
SrLimbRec s_rec[64];
uint16_t s_uv[64];
const uint8_t *s_anim, *s_animBase; unsigned s_animFrames, s_animNodes, s_animModel;
int32_t s_world[64][12], s_palette[64][12];

inline __attribute__((always_inline)) uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline __attribute__((always_inline)) uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
const Section *sec(const char *t) {
    for (unsigned i = 0; i < s_nsec; i++)
        if (s_sec[i].tag[0] == t[0] && s_sec[i].tag[1] == t[1] && s_sec[i].tag[2] == t[2] && s_sec[i].tag[3] == t[3])
            return &s_sec[i];
    return nullptr;
}
inline uint32_t texpageAttr(unsigned p) { return (uint32_t)(s_pageX[p] / 64u) | (s_pageY[p] ? (1u << 4) : 0u); }
inline uint32_t clutAttr(unsigned p) { return ((uint32_t)s_clutY[p] << 6) | ((uint32_t)s_clutX[p] >> 4); }

inline int wrapCoord(int v, int dim, bool repeat, bool flip) {
    if (dim <= 1) return 0;
    if (!repeat) {
        if (v < 0) return 0;
        return v >= dim ? dim - 1 : v;
    }
    const int mask = dim - 1;
    if ((dim & mask) == 0) {
        if (flip) {
            const int period = dim << 1;
            int m = v & (period - 1);
            return m >= dim ? (period - 1 - m) : m;
        }
        return v & mask;
    }
    int m = v % dim;
    if (m < 0) m += dim;
    return m;
}

using namespace psyqo::GTE;
inline int32_t toVtxScale(int32_t q12, unsigned shift) {
    return shift >= 12 ? (q12 << (shift - 12)) : (q12 >> (12 - shift));
}
inline void gteLoad(const int32_t *m, unsigned shift, int32_t cz) {
    /* DS 3D (+X right, +Y up, +Z toward camera) -> PS1 GTE (+X right, +Y down, +Z into screen):
     * negate row 1 (Y) and row 2 (Z) — determinant +1 preserves winding order. */
    const int16_t r11 = (int16_t)m[0],  r12 = (int16_t)m[1],  r13 = (int16_t)m[2];
    const int16_t r21 = (int16_t)-m[3], r22 = (int16_t)-m[4], r23 = (int16_t)-m[5];
    const int16_t r31 = (int16_t)-m[6], r32 = (int16_t)-m[7], r33 = (int16_t)-m[8];
    write<Register::R11R12>((uint32_t)(uint16_t)r11 | ((uint32_t)(uint16_t)r12 << 16));
    write<Register::R13R21>((uint32_t)(uint16_t)r13 | ((uint32_t)(uint16_t)r21 << 16));
    write<Register::R22R23>((uint32_t)(uint16_t)r22 | ((uint32_t)(uint16_t)r23 << 16));
    write<Register::R31R32>((uint32_t)(uint16_t)r31 | ((uint32_t)(uint16_t)r32 << 16));
    write<Register::R33>((uint32_t)(uint16_t)r33);
    write<Register::TRX>(toVtxScale(m[9], shift));
    write<Register::TRY>(-toVtxScale(m[10], shift));
    write<Register::TRZ>(-toVtxScale(m[11], shift) + cz);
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

void prepareMaps() {
    const Section *t = sec("MTEX");
    s_npage = s_nclut = 0;
    for (unsigned i = 0; i < 256; i++) { s_pageMap[i] = -1; s_clutMap[i] = -1; }
    if (!t) return;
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
                s_clutX[k] = (uint16_t)((k & 15u) * 16u);
                s_clutY[k] = (uint16_t)(s_clutBaseY + (k >> 4));
            }
        }
    }
}

inline __attribute__((always_inline)) int32_t qmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 12); }
inline __attribute__((always_inline)) int32_t qmul16(int32_t a, int32_t b) { return (a * b) >> 12; }

void evalAnimation(unsigned frame) {
    const Section *mj = sec("MJNT"), *pal = sec("MPAL");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    int32_t acc[64][3]; bool one[64];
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
        const bool unit = (sc[0] == 4096 && sc[1] == 4096 && sc[2] == 4096);
        int32_t *w = s_world[j];
        if (parent >= 0 && (unsigned)parent < nj) {
            const int32_t *pw = s_world[parent];
            const bool pone = one[parent];
            int32_t loc[12];
            if (pone && unit) {
                for (int i = 0; i < 9; i++) loc[i] = r[i];
                loc[9] = t[0]; loc[10] = t[1]; loc[11] = t[2];
            } else {
                for (int i = 0; i < 3; i++) {
                    const int32_t fscale = pone ? sc[i] : qmul(sc[i], acc[parent][i]);
                    loc[i * 3 + 0] = qmul16(r[i * 3 + 0], fscale);
                    loc[i * 3 + 1] = qmul16(r[i * 3 + 1], fscale);
                    loc[i * 3 + 2] = qmul16(r[i * 3 + 2], fscale);
                    loc[9 + i] = pone ? t[i] : qmul(t[i], acc[parent][i]);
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
            acc[j][0] = qmul(sc[0], acc[parent][0]);
            acc[j][1] = qmul(sc[1], acc[parent][1]);
            acc[j][2] = qmul(sc[2], acc[parent][2]);
            one[j] = pone && unit;
        } else {
            for (int i = 0; i < 3; i++) {
                if (unit) {
                    w[i * 3 + 0] = r[i * 3 + 0]; w[i * 3 + 1] = r[i * 3 + 1]; w[i * 3 + 2] = r[i * 3 + 2];
                } else {
                    w[i * 3 + 0] = qmul16(r[i * 3 + 0], sc[i]);
                    w[i * 3 + 1] = qmul16(r[i * 3 + 1], sc[i]);
                    w[i * 3 + 2] = qmul16(r[i * 3 + 2], sc[i]);
                }
                w[9 + i] = t[i];
                acc[j][i] = sc[i];
            }
            one[j] = unit;
        }
    }
    for (unsigned p = 0; p < s_h.np && p < 64; p++) {
        const uint8_t *pe = pal->data + (s_h.fp + p) * 8;
        const unsigned kind = pe[0], joint = *(const uint16_t *)(pe + 2);
        const int32_t *w = (kind == 0 && joint < nj) ? s_world[joint] : nullptr;
        int32_t *dst = s_palette[p];
        if (w) {
            dst[0] = w[0]; dst[1] = w[3]; dst[2] = w[6];
            dst[3] = w[1]; dst[4] = w[4]; dst[5] = w[7];
            dst[6] = w[2]; dst[7] = w[5]; dst[8] = w[8];
            dst[9] = w[9]; dst[10] = w[10]; dst[11] = w[11];
        } else {
            for (int k = 0; k < 12; k++) dst[k] = 0;
            dst[0] = dst[4] = dst[8] = 4096;
        }
    }
}
}  // namespace

namespace sr {
void pm1SetVramBase(uint16_t pageX0, uint16_t pageY0, uint16_t pageCols, uint16_t clutY0) {
    s_vramBaseX = pageX0; s_vramBaseY = pageY0; s_vramCols = pageCols ? pageCols : 1; s_clutBaseY = clutY0;
    if (s_nmodels) prepareMaps();
}

bool pm1Load(const uint8_t *image, uint32_t size) {
    s_img = image; s_size = size;
    if (!image || size < 32 || image[0] != 'R' || image[1] != 'P' || image[2] != 'A' || image[3] != 'K') return false;
    s_nsec = le16(image + 6);
    if (s_nsec > 16 || le32(image + 8) != size || 32 + s_nsec * 16 > size) return false;
    for (unsigned i = 0; i < s_nsec; i++) {
        const uint8_t *e = image + 32 + i * 16;
        const uint32_t off = le32(e + 4), len = le32(e + 8);
        if ((off & 2047) || off > size || len > size - off) return false;
        for (int k = 0; k < 4; k++) s_sec[i].tag[k] = (char)e[k];
        s_sec[i].data = image + off; s_sec[i].size = len;
    }
    loadHeader();
    const Section *pos = sec("MPOS");
    s_frames = 1; s_pals = s_h.np; s_pos = nullptr;
    if (pos && pos->size >= 4) {
        s_frames = le16(pos->data); s_pals = le16(pos->data + 2);
        if (!s_frames) s_frames = 1;
        if (s_pals > 64 || pos->size < 4 + (uint32_t)s_frames * s_pals * 48) return false;
        s_pos = pos->data + 4;
    }
    const Section *an = sec("ANIM");
    s_anim = s_animBase = nullptr; s_animModel = 0; s_animFrames = 0; s_animNodes = 0;
    if (an && an->size >= 12) {
        s_animFrames = le16(an->data); s_animNodes = le16(an->data + 2); s_animModel = le16(an->data + 4);
        if (s_animFrames && s_animNodes <= 64 && an->size >= 12 + s_animNodes * 16)
            s_animBase = an->data + 12;
    }
    prepareMaps();
    return s_h.nj && s_h.nv && s_h.nf;
}

void pm1Upload() {
    const Section *tp = sec("MTPG"), *tc = sec("MTPL");
    if (!tp || !tc) return;
    for (unsigned p = 0; p < s_npage && p < 16; p++) {
        const uint8_t *src = tp->data + p * kPageBytes;
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                               {.pos = {{.x = (int16_t)s_pageX[p], .y = (int16_t)s_pageY[p]}},
                                .size = {{.w = 64, .h = 256}}});
    }
    for (unsigned p = 0; p < s_nclut && p < 64; p++) {
        const uint8_t *src = tc->data + p * kClutBytes;
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                               {.pos = {{.x = (int16_t)s_clutX[p], .y = (int16_t)s_clutY[p]}},
                                .size = {{.w = 16, .h = 1}}});
    }
}

unsigned pm1Models() { return s_nmodels; }

void pm1Select(unsigned model) {
    if (model >= s_nmodels) model = 0;
    s_h = s_models[model];
    s_anim = (s_animBase && model == s_animModel) ? s_animBase : nullptr;
}

void pm1Draw(unsigned frame, int screenX, int screenY, int z) { pm1DrawModel(0, frame, screenX, screenY, z); }

void pm1DrawModel(unsigned model, unsigned frame, int screenX, int screenY, int z) {
    pm1DrawModelEx(model, frame, screenX, screenY, z, 0, 4096, 0, 4096);
}

void pm1DrawModelEx(unsigned model, unsigned frame, int screenX, int screenY, int z,
                    int32_t yawSin, int32_t yawCos, int32_t rollSin, int32_t rollCos) {
    pm1Select(model);
    if (!s_h.nv) return;
    const int f = (int)(frame % s_frames);
    const int32_t *m = s_pos ? reinterpret_cast<const int32_t *>(s_pos + (uint32_t)f * s_pals * 48) : nullptr;
    if (!s_pos) {
        evalAnimation(frame);
        if (yawSin != 0 || yawCos != 4096 || rollSin != 0 || rollCos != 4096) {
            /* Pre-multiply each column-major palette matrix by R_roll(Z) * R_yaw(Y) in DS space:
             * R_yaw(Y):   [ cY, 0, sY;  0, 1, 0;  -sY, 0, cY ]
             * R_roll(Z):  [ cR,-sR, 0; sR, cR, 0;   0, 0, 1  ]
             * R = R_roll * R_yaw:
             *   r00 =  cR*cY, r01 = -sR, r02 =  cR*sY
             *   r10 =  sR*cY, r11 =  cR, r12 =  sR*sY
             *   r20 = -sY,    r21 =   0, r22 =  cY */
            const int32_t r00 = qmul16(rollCos, yawCos), r01 = -rollSin, r02 = qmul16(rollCos, yawSin);
            const int32_t r10 = qmul16(rollSin, yawCos), r11 =  rollCos, r12 = qmul16(rollSin, yawSin);
            const int32_t r20 = -yawSin,                 r21 =  0,       r22 = yawCos;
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
    const Section *pal = sec("MPAL"), *lim = sec("MLIM"), *vtx = sec("MVTX"), *fac = sec("MFAC"),
                  *mat = sec("MMAT"), *tex = sec("MTEX");
    s_cx = screenX; s_cy = screenY; s_cz = z << s_h.shift;
    write<Register::OFX>((uint32_t)(screenX + 160) << 16);
    write<Register::OFY>((uint32_t)(screenY + 120) << 16);
    write<Register::H>((uint32_t)kH);
#if SR_LIMB_ASM
    ChainFast cf;
    chainFastBegin(cf);
    SrLimbDrawArgs da;
    da.arena = cf.arena;
    da.ot = cf.ot;
    da.used = cf.used;
    da.cap = cf.cap;
    da.prims = 0;
    da.words = 0;
#endif
    unsigned lastPi = 0xffffffffu;
    /* For Sonic/Blaze (36-joint player rigs), vis 2..4 are alternate facial expressions and
     * vis 6..8 / 32..34 are alternate hand poses that DS NSBVA hides by default (keeping vis 1 head,
     * vis 5 left hand, vis 31 right hand, vis 35 body). */
    const bool hidePlayerAlts = (s_h.nj == 36 && s_h.np >= 18 && s_h.np <= 24);
    for (unsigned li = 0; li < s_h.nl; li++) {
        const uint8_t *le = lim->data + (s_h.fl + li) * 16;
        if (!le[12]) continue;  /* default visibility off (spin-ball / alt meshes) */
        const unsigned vis = le[11];
        if (hidePlayerAlts && ((vis >= 2 && vis <= 4) || (vis >= 6 && vis <= 8) || (vis >= 32 && vis <= 34))) continue;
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
        const uint8_t *baseV = vtx->data + (s_h.fv + fv) * 20;
        const unsigned countV = nv > 64 ? 64 : nv;
        const bool cullBack = (mflags & kMfCullBack) != 0;
        const bool cullFront = (mflags & kMfCullFront) != 0;
        const unsigned cullMode = (cullBack && !cullFront) ? 1u : ((cullFront && !cullBack) ? 2u : 0u);
        if (!mixedPal) {
            if (pi != lastPi) {
                const uint8_t *pe = pal->data + (s_h.fp + pi) * 8;
                if (pe[0] != 0) continue;
                const unsigned joint = *(const uint16_t *)(pe + 2);
                const int32_t *jm = !s_pos ? s_palette[pi] : (m + joint * 12);
                gteLoad(jm, s_h.shift, s_cz);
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
            /* Mixed-bone stitching limb (ankles, knees, wrists, hips): each vertex carries its own palette index at +6. */
#if SR_LIMB_ASM
            volatile uint8_t *spad = reinterpret_cast<volatile uint8_t *>(0x1F800000u);
            for (unsigned k = 0; k < countV; k++) {
                const uint8_t *vk = baseV + k * 20;
                const unsigned vpi = *(const uint16_t *)(vk + 6);
                if (vpi != lastPi && vpi < s_h.np) {
                    const uint8_t *pe = pal->data + (s_h.fp + vpi) * 8;
                    if (pe[0] == 0) {
                        const unsigned joint = *(const uint16_t *)(pe + 2);
                        const int32_t *jm = !s_pos ? s_palette[vpi] : (m + joint * 12);
                        gteLoad(jm, s_h.shift, s_cz);
                        lastPi = vpi;
                    }
                }
                write<Register::VXY0>((uint32_t)le16(vk) | ((uint32_t)le16(vk + 2) << 16));
                write<Register::VZ0>(le16(vk + 4));
                asm volatile("nop\nnop" ::: "memory");
                Kernels::rtps();
                volatile uint8_t *dst = spad + (k << 3);
                *reinterpret_cast<volatile uint32_t *>(dst) = readRaw<Register::SXY2>();
                *reinterpret_cast<volatile uint16_t *>(dst + 4) = (uint16_t)readRaw<Register::SZ3>();
                *reinterpret_cast<volatile uint16_t *>(dst + 6) = *(const uint16_t *)(vk + 14);
            }
            da.verts = baseV;
            da.faces = fac->data + (s_h.ff + ff) * 8;
            da.nv = countV;
            da.nf = nf;
            da.pageHi = pageHi;
            da.clutHi = clutHi;
            da.cullMode = cullMode;
            srLimbFaces(&da);
            continue;
#endif
        }
#if !SR_LIMB_ASM
        for (unsigned k = 0; k < countV; k++) {
            const uint8_t *vk = baseV + k * 20;
            if (mixedPal) {
                const unsigned vpi = *(const uint16_t *)(vk + 6);
                if (vpi != lastPi && vpi < s_h.np) {
                    const uint8_t *pe = pal->data + (s_h.fp + vpi) * 8;
                    if (pe[0] == 0) {
                        const unsigned joint = *(const uint16_t *)(pe + 2);
                        const int32_t *jm = !s_pos ? s_palette[vpi] : (m + joint * 12);
                        gteLoad(jm, s_h.shift, s_cz);
                        lastPi = vpi;
                    }
                }
            }
            write<Register::VXY0>((uint32_t)le16(vk) | ((uint32_t)le16(vk + 2) << 16));
            write<Register::VZ0>(le16(vk + 4));
            asm volatile("nop\nnop" ::: "memory");
            Kernels::rtps();
            s_rec[k].sxy = (int32_t)readRaw<Register::SXY2>();
            s_rec[k].sz = (int32_t)(uint16_t)readRaw<Register::SZ3>();
            s_uv[k] = le16(vk + 14);
        }
        for (unsigned fi = 0; fi < nf; fi++) {
            const uint8_t *fe = fac->data + (s_h.ff + ff + fi) * 8;
            const unsigned n = fe[0] == 4 ? 4 : 3;
            const unsigned i0 = fe[4], i1 = fe[5], i2 = fe[6];
            if (s_rec[i0].sz < 16 || s_rec[i1].sz < 16 || s_rec[i2].sz < 16) continue;
            const int32_t sxy0 = s_rec[i0].sxy, sxy1 = s_rec[i1].sxy, sxy2 = s_rec[i2].sxy;
            if (cullMode) {
                const int x0 = (int16_t)sxy0, y0 = sxy0 >> 16;
                const int x1 = (int16_t)sxy1, y1 = sxy1 >> 16;
                const int x2 = (int16_t)sxy2, y2 = sxy2 >> 16;
                const int cross = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (cullMode == 1 && cross >= 0) continue;
                if (cullMode == 2 && cross <= 0) continue;
            }
            const unsigned i3 = (n == 4) ? fe[7] : i2;
            if (n == 4 && s_rec[i3].sz < 16) continue;
            int dz = (s_rec[i0].sz + s_rec[i1].sz + s_rec[i2].sz + s_rec[i3].sz) >> 2;
            int b = 128 + (dz >> 7);
            if (b < 128) b = 128; else if (b > 900) b = 900;
            if (n == 4) {
                uint32_t *p = chainPrim(9, b);
                if (!p) break;
                p[0] = 0x2C808080u;
                p[1] = (uint32_t)sxy0;          p[2] = clutHi | s_uv[i0];
                p[3] = (uint32_t)sxy1;          p[4] = pageHi | s_uv[i1];
                p[5] = (uint32_t)s_rec[i3].sxy; p[6] = s_uv[i3];
                p[7] = (uint32_t)sxy2;          p[8] = s_uv[i2];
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
}  // namespace sr

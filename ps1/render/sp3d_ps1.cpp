/*
 * P13: the Special Stage's 3D on the GTE (SPECIAL.OVL), all integer.
 *
 *  - The stage's pack (SP.PAK special/3d/ss<n>.pak) is a boss-format pack: boss_ps1.cpp loads it (pages, CLUTs, poses,
 *    visibility); the drawing here is the overlay's own, because the stage is seen from inside at 3 .. 1,500 units and
 *    needs a finer depth order near the camera than the boss runtime's one bucket per 8 units.
 *  - Depth order (buckets 120..989): z < 64 units 8 buckets a unit from 160, beyond one bucket per 8 units from 672; the
 *    sky 990. The half-pipe's faces are 30 units long and sort 18 units further back, so that what stands on them is
 *    drawn over them.
 *  - The half-pipe: per face through the GTE's limb transform; faces near the camera are split (affine texture) and
 *    the pieces behind the near plane dropped: what they would cover is outside the screen.
 *  - Materials: the pack's SPMA rows (texture, alpha, uv offset a frame) for the four animated models.
 */
#include "render/sp3d_ps1.hh"

#include <psyqo/gte-kernels.hh>
#include <psyqo/gte-registers.hh>
#include <psyqo/xprintf.h>
#include <string.h>

#include "gpu_chain.hh"
#include "platform/arena.hh"
#include "platform/cdread.hh"
#include "render/boss_ps1.hh"
#include "render/gte_mtx.hh"
#include "render/limb_hot.hh"

extern "C" {
#include "boss/boss_internal.h"
}

uint32_t g_sp3dFaces, g_sp3dSplit;

/* sp_limb.S */
extern "C" void spLimbDraw(SrLimbDrawArgs *args);
extern "C" void spLimbDrawMixed(SrLimbDrawArgs *args, const uint32_t *gtePal, uint32_t *last);

namespace {

using namespace sr;
using namespace psyqo::GTE;

constexpr unsigned kVtx = 12;
constexpr int kMaxPal = 48;
constexpr int kOtSky = 990;

struct Limb {             /* a limb as the asm loops take it */
    const uint8_t *verts, *faces;
    uint32_t page, clut;
    int16_t c[3], e[3];   /* the box around its vertices: centre and half sizes */
    uint8_t nv, nf, pi, cull, vis, visDef, mixed, plain;   /* plain: an opaque textured material */
};
struct Mdl {              /* one model of the pack: the handle of sp3d_model_load */
    BossModelRes res;
    BossModel bm;         /* its pose: palette and animation objects */
    const uint8_t *h;     /* MDLH entry */
    const uint8_t *spma;  /* its SPMA entry or null */
    const uint8_t *spnm;  /* its face normals or null */
    Limb *limbs;
    const void *poseRes;
    int poseIdx, poseFrame;
};
struct Anm {
    BossAnimRes res;
    int kind;
    const uint8_t *spma;
};

uint8_t *s_res;
const uint8_t *s_mdlh, *s_mmat, *s_mtex, *s_mlim, *s_mvtx, *s_mfac, *s_spma, *s_spnm;
int32_t s_view[12];
int s_h, s_tint;
SrLimbRec s_rec[64];
uint32_t s_gte[kMaxPal][8];

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
const uint8_t *sec(const char *tag) { return bossPakFindResidentSec(tag, nullptr); }

/* boss_ps1.cpp's places of the pack's pages and CLUTs */
uint32_t pageHi(unsigned p, int abr) {
    static const uint16_t kAttr[5] = {448 / 64, 768 / 64, 832 / 64, 448 / 64 | 16, 512 / 64 | 16};
    return (uint32_t)(kAttr[p < 5 ? p : 0] | abr << 5) << 16;
}
uint32_t clutHi(unsigned c) { return ((506u + c / 20u) << 6 | c % 20u) << 16; }

/* out = a * b (row vectors); out may be a or b */
void mul43(int32_t out[12], const int32_t a[12], const int32_t b[12]) {
    const int32_t bt[3] = {b[9], b[10], b[11]};
    mtx43Mul(out, a, a + 9, b);
    for (int c = 0; c < 3; c++) out[9 + c] += bt[c];
}
/* o = v * the view's rotation, which stays in the GTE from one sprite to the next */
bool s_viewIn;
inline void viewVec(int32_t *o, const int32_t *v) {
    const uint32_t lim = ((uint32_t)v[0] + 0x20000000u) | ((uint32_t)v[1] + 0x20000000u) | ((uint32_t)v[2] + 0x20000000u);
    if (!s_viewIn) {
        if (!gteFits9(s_view)) return vecMul(o, v, s_view);
        gteLoadM(s_view);
        s_viewIn = true;
    }
    if (lim >= 0x40000000u) {
        s_viewIn = false;
        return vecMul(o, v, s_view);
    }
    gteVec(v, o);
}

/* the view matrix mv for vertices of 1 << shift a unit, screen coordinates in 1 << zs a unit; false: zs too high */
bool packGte(uint32_t d[8], const int32_t mv[12], int shift, int zs) {
    const int rs = shift - zs, ts = 12 - zs;
    int32_t c[9];
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) {
            int32_t v = mv[k * 3 + r];
            v = rs >= 0 ? v >> rs : v << -rs;
            if (v < -31000 || v > 31000) return false;
            c[r * 3 + k] = r ? -v : v;
        }
    const int32_t tx = ts >= 0 ? mv[9] >> ts : mv[9] << -ts, ty = -(ts >= 0 ? mv[10] >> ts : mv[10] << -ts),
                  tz = -(ts >= 0 ? mv[11] >> ts : mv[11] << -ts);
    if (tz > 36000 || tz < -36000 || tx > 28000 || tx < -28000 || ty > 28000 || ty < -28000) return false;
    d[0] = (uint16_t)c[0] | (uint32_t)(uint16_t)c[1] << 16;
    d[1] = (uint16_t)c[2] | (uint32_t)(uint16_t)c[3] << 16;
    d[2] = (uint16_t)c[4] | (uint32_t)(uint16_t)c[5] << 16;
    d[3] = (uint16_t)c[6] | (uint32_t)(uint16_t)c[7] << 16;
    d[4] = (uint16_t)c[8];
    d[5] = (uint32_t)tx;
    d[6] = (uint32_t)ty;
    d[7] = (uint32_t)tz;
    return true;
}
inline void loadGte(const uint32_t g[8]) {
    write<Register::R11R12>(g[0]);
    write<Register::R13R21>(g[1]);
    write<Register::R22R23>(g[2]);
    write<Register::R31R32>(g[3]);
    write<Register::R33>(g[4]);
    write<Register::TRX>(g[5]);
    write<Register::TRY>(g[6]);
    write<Register::TRZ>(g[7]);
}

/* z in 1/8 units */
inline int otOf(int z8) {
    const int ot = z8 < 64 * 8 ? 160 + z8 : 664 + (z8 >> 6);
    return ot < 120 ? 120 : ot > 989 ? 989 : ot;
}

inline uint32_t grey(int t) { return (uint32_t)(t | t << 8 | t << 16); }

/* ------------------------------------------------------------ the pipe's near faces */
inline int sx(int32_t xy) { return (int16_t)xy; }
inline int sy(int32_t xy) { return xy >> 16; }
inline int iabs(int v) { return v < 0 ? -v : v; }

/* A face is 30 units along the pipe and 12 across. Near the camera it is cut along its long edges into 2, 4 or 8. An
 * edge's own depth says how many, so the two faces that share it cut it at the same points: no gaps between them. A
 * face whose edges differ runs through the finer one and stays on a point of the coarser. */
struct Pt { uint32_t sxy, uv; int32_t sz; };
struct EdgeBuf { Pt p[9]; int n; };
static_assert(sizeof(EdgeBuf) * 8 <= 1024);
constexpr uintptr_t kScratch = 0x1f800000u;   /* free here: the limb code (limb_hot.S) uses it only while it runs */

/* the row of the matrix that gives a vertex's depth, 1 << zs a unit: for the vertices behind the camera, where the
 * GTE says 0 */
int32_t s_dz[4];
constexpr int kWholeZ = 60;
inline int edgeCuts(int za, int zb, int zs) {
    const int z = (za < zb ? za : zb) >> zs;
    return z >= kWholeZ ? 1 : z >= 28 ? 2 : z >= 12 ? 4 : 8;
}
inline int trueZ(const int16_t *v) { return ((v[0] * s_dz[0] + v[1] * s_dz[1] + v[2] * s_dz[2]) >> 12) + s_dz[3]; }
__attribute__((optimize("O2"))) void cutEdge(EdgeBuf &e, const uint8_t *va, const uint8_t *vb, const SrLimbRec &ra,
                                             const SrLimbRec &rb, int zs, int near) {
    if (ra.sz < near || rb.sz < near) {
        /* through the near plane: the part before it, in 8 */
        const int16_t *a = reinterpret_cast<const int16_t *>(va), *b = reinterpret_cast<const int16_t *>(vb);
        int za = trueZ(a), zb = trueZ(b);
        e.n = 0;
        if (za < near && zb < near) return;
        int ta = 0, tb = 4096;
        if (za < near) ta = ((near - za) << 12) / (zb - za) + 1;
        else tb = ((za - near) << 12) / (za - zb) - 1;
        e.n = 8;
        const int dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2], du = vb[8] - va[8], dv = vb[9] - va[9];
        for (int k = 0, t = ta << 3; k <= 8; k++, t += tb - ta) {
            write<Register::VXY0, Unsafe>((uint32_t)(uint16_t)(a[0] + (dx * t >> 15)) | (uint32_t)(a[1] + (dy * t >> 15)) << 16);
            write<Register::VZ0, Safe>((uint32_t)(uint16_t)(a[2] + (dz * t >> 15)));
            Kernels::rtps();
            Pt &p = e.p[k];
            p.uv = (uint32_t)(va[8] + ((du * t + 0x4000) >> 15)) | (uint32_t)(va[9] + ((dv * t + 0x4000) >> 15)) << 8;
            p.sxy = readRaw<Register::SXY2>();
            p.sz = (int32_t)readRaw<Register::SZ3>();
        }
        return;
    }
    const int n = edgeCuts(ra.sz, rb.sz, zs);
    const int16_t *a = reinterpret_cast<const int16_t *>(va), *b = reinterpret_cast<const int16_t *>(vb);
    e.n = n;
    e.p[0] = {(uint32_t)ra.sxy, le16(va + 8), ra.sz};
    e.p[n] = {(uint32_t)rb.sxy, le16(vb + 8), rb.sz};
    if (n == 1) return;
    const int s = n == 2 ? 1 : n == 4 ? 2 : 3;
    const int dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2], du = vb[8] - va[8], dv = vb[9] - va[9];
    int x = a[0] << s, y = a[1] << s, z = a[2] << s, u = (va[8] << s) + (n >> 1), v = (va[9] << s) + (n >> 1);
    for (int k = 1; k < n; k++) {
        x += dx; y += dy; z += dz; u += du; v += dv;
        write<Register::VXY0, Unsafe>((uint32_t)(uint16_t)(x >> s) | (uint32_t)(y >> s) << 16);
        write<Register::VZ0, Safe>((uint32_t)(uint16_t)(z >> s));
        Kernels::rtps();
        Pt &p = e.p[k];
        p.uv = (uint32_t)(u >> s) | (uint32_t)(v >> s) << 8;
        p.sxy = readRaw<Register::SXY2>();
        p.sz = (int32_t)readRaw<Register::SZ3>();
    }
}
struct Emit {
    uint32_t cmd, clut, page;
    int near, nearCut, zs, bias;   /* nearCut: a little less, for the rounding of a cut at the near plane */
    unsigned cull;
};
/* the strip between two cut edges; swap: the edges are the face's 0-1 and 2-3 */
__attribute__((optimize("O2"))) void emitStrip(const EdgeBuf &l, const EdgeBuf &r, const Emit &e, ChainFast &cf) {
    if (!l.n || !r.n) return;
    const int n = l.n > r.n ? l.n : r.n;
    /* the counts are 1, 2, 4 or 8: a point of the coarser edge stands for 1 << hl (hr) of the finer's */
    int hl = 0, hr = 0;
    while (l.n << hl < n) hl++;
    while (r.n << hr < n) hr++;
    unsigned cull = e.cull;
    const int guard = 12 << e.zs, nearCut = e.nearCut;
    /* a piece begins with the two points the last one ended with */
    const Pt *pc = l.p, *pd = r.p;
    int cx = sx((int32_t)pc->sxy), cy = sy((int32_t)pc->sxy), cz = pc->sz;
    int dx = sx((int32_t)pd->sxy), dy = sy((int32_t)pd->sxy), dz = pd->sz;
    for (int k = 1; k <= n; k++) {
        const Pt &a = *pc, &b = *pd;
        const int ax = cx, ay = cy, az = cz, bx = dx, by = dy, bz = dz;
        const Pt &c = l.p[k >> hl], &d = r.p[k >> hr];
        pc = &c;
        pd = &d;
        cx = sx((int32_t)c.sxy); cy = sy((int32_t)c.sxy); cz = c.sz;
        dx = sx((int32_t)d.sxy); dy = sy((int32_t)d.sxy); dz = d.sz;
        if (az < nearCut || bz < nearCut || cz < nearCut || dz < nearCut) continue;
        if ((ax & bx & cx & dx) < 0 || (ax >= 320 && bx >= 320 && cx >= 320 && dx >= 320)) continue;
        if ((ay & by & cy & dy) < 0 || (ay >= 240 && by >= 240 && cy >= 240 && dy >= 240)) continue;
        if (cull) {   /* the strip is flat: its first piece on the screen speaks for all */
            const int c1 = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax), c2 = (dx - bx) * (cy - by) - (dy - by) * (cx - bx);
            if (cull == 1 ? c1 >= 0 && c2 >= 0 : c1 <= 0 && c2 <= 0) {
                if (c1 | c2) return;
                continue;
            }
            cull = 0;
        }
        /* the GPU draws no polygon wider than 1,023 or higher than 511: such a piece is at the very edge of the screen */
        if ((az < guard || bz < guard || cz < guard || dz < guard) && (iabs(ax - dx) > 1000 || iabs(bx - cx) > 1000 || iabs(ax - bx) > 1000 || iabs(cx - dx) > 1000 ||
            iabs(ay - dy) > 500 || iabs(by - cy) > 500 || iabs(ay - cy) > 500 || iabs(by - dy) > 500))
            continue;
        if (cf.used + 10 > cf.cap) return;
        const int z8 = ((az + bz + cz + dz) << 1 >> e.zs) + e.bias;
        uint32_t *p = cf.arena + cf.used, *ot = cf.ot + otOf(z8);
        cf.used += 10;
        cf.prims++;
        cf.words += 9;
        p[0] = 9u << 24 | (*ot & 0xffffffu);
        *ot = (uint32_t)(uintptr_t)p & 0xffffffu;
        p[1] = e.cmd;
        p[2] = a.sxy; p[3] = e.clut | a.uv;
        p[4] = b.sxy; p[5] = e.page | b.uv;
        p[6] = c.sxy; p[7] = c.uv;
        p[8] = d.sxy; p[9] = d.uv;
        g_sp3dSplit++;
    }
}

/* ------------------------------------------------------------ faces in C++: blended, untextured, lit, moved uv */
struct Look {
    uint32_t page, clut, rgb;
    int abr;               /* -1 opaque */
    int du, dv;
    bool untex;
    unsigned cull;
    const int32_t *lit;    /* face normals' matrix (model to world, Q12) for the emerald, or null */
    const uint8_t *nrm;
    uint32_t dif, amb;     /* 0xRRGGBB */
};
/* the DS lights of SpecialStage_Init over a face: diffuse * sum(colour * max(0, -n . d)) + ambient */
uint32_t litFace(const Look &k, unsigned f) {
    static const int16_t dir[3][3] = {{0, -4096, 0}, {0xec7, -0x600, 0}, {0, 0x620, 0xec7}};
    static const uint8_t col[3][3] = {{31, 31, 31}, {17, 17, 17}, {8, 8, 8}};
    const int8_t *n = reinterpret_cast<const int8_t *>(k.nrm + f * 4u);
    int32_t w[3], sum[3] = {0, 0, 0};
    for (int c = 0; c < 3; c++) w[c] = (n[0] * k.lit[c] + n[1] * k.lit[3 + c] + n[2] * k.lit[6 + c]) / 127;
    for (int l = 0; l < 3; l++) {
        const int32_t d = -((w[0] >> 2) * dir[l][0] + (w[1] >> 2) * dir[l][1] + (w[2] >> 2) * dir[l][2]) >> 10;
        if (d > 0)
            for (int c = 0; c < 3; c++) sum[c] += d * col[l][c] / 31;
    }
    uint32_t out = 0;
    for (int c = 0; c < 3; c++) {
        int v = ((int)(k.dif >> (16 - 8 * c) & 255) * sum[c] >> 12) + (int)(k.amb >> (16 - 8 * c) & 255);
        v = (v > 255 ? 255 : v) * s_tint >> 7;
        out |= (uint32_t)(v > 255 ? 255 : v) << (8 * c);
    }
    return out;
}
__attribute__((optimize("O2"))) void emitFaces(const uint8_t *verts, const uint8_t *faces, unsigned nf, unsigned first,
                                               int zs, const Look &k) {
    const uint32_t semi = k.abr >= 0 ? 0x02000000u : 0;
    for (unsigned f = 0; f < nf; f++) {
        const uint8_t *fe = faces + f * 8;
        const unsigned n = fe[0];
        const SrLimbRec *r[4] = {&s_rec[fe[4]], &s_rec[fe[5]], &s_rec[fe[6]], &s_rec[n == 4 ? fe[7] : fe[6]]};
        int x0 = 9999, x1 = -9999, y0 = 9999, y1 = -9999, z = 0;
        bool ok = true;
        for (unsigned i = 0; i < n; i++) {
            const int x = sx(r[i]->sxy), y = sy(r[i]->sxy);
            if (r[i]->sz < 16) ok = false;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            z += r[i]->sz;
        }
        if (!ok || x1 < 0 || x0 >= 320 || y1 < 0 || y0 >= 240 || x0 < -1000 || x1 > 1000 || y0 < -500 || y1 > 500 ||
            x1 - x0 > 1000 || y1 - y0 > 500)
            continue;
        if (k.cull) {
            const int ax = sx(r[0]->sxy), ay = sy(r[0]->sxy), bx = sx(r[1]->sxy), by = sy(r[1]->sxy),
                      cx = sx(r[2]->sxy), cy = sy(r[2]->sxy);
            int cr = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (n == 4 && (k.cull == 1 ? cr >= 0 : cr <= 0)) {
                const int dx = sx(r[3]->sxy), dy = sy(r[3]->sxy);
                cr = (dx - bx) * (cy - by) - (dy - by) * (cx - bx);
            }
            if (k.cull == 1 ? cr >= 0 : cr <= 0) continue;
        }
        const int ot = otOf((n == 4 ? z << 1 : z * 8 / 3) >> zs);
        const uint32_t rgb = k.lit ? litFace(k, first + f) : k.rgb;
        g_sp3dFaces++;
        if (k.untex) {
            uint32_t *p = chainPrim(n + 2, ot);
            if (!p) return;
            *p++ = 0xE1000000u | (uint32_t)(k.abr > 0 ? k.abr : 0) << 5;
            *p++ = (n == 4 ? 0x28000000u : 0x20000000u) | semi | rgb;
            for (unsigned i = 0; i < n; i++) *p++ = (uint32_t)r[i]->sxy;
            continue;
        }
        uint32_t *p = chainPrim(n * 2 + 1, ot);
        if (!p) return;
        *p++ = (n == 4 ? 0x2C000000u : 0x24000000u) | semi | rgb;
        for (unsigned i = 0; i < n; i++) {
            const uint8_t *vp = verts + fe[4 + i] * kVtx;
            *p++ = (uint32_t)r[i]->sxy;
            *p++ = (uint32_t)(uint8_t)(vp[8] + k.du) | (uint32_t)(uint8_t)(vp[9] + k.dv) << 8 |
                   (i == 0 ? k.clut : i == 1 ? k.page : 0);
        }
    }
}

const uint8_t *findSpma(const char *file) {
    const uint32_t n = s_spma ? le32(s_spma) : 0;
    for (uint32_t i = 0; i < n; i++)
        if (strncmp(reinterpret_cast<const char *>(s_spma + 4 + i * 40), file, 31) == 0) return s_spma + 4 + i * 40;
    return nullptr;
}

void setAnim(BossModel &bm, int slot, const Sp3dAnim &a) {
    bm.anm[slot] = bm.anm2[slot] = nullptr;
    const Anm *r = static_cast<const Anm *>(a.res);
    if (!r || !r->res.loaded) return;
    boss_Model_SetAnimation(&bm, (u32)slot, &r->res, (u32)a.idx);
    if (bm.anm[slot]) bm.anm[slot]->frame = a.frame << 12;
}

/* s_gte = each palette matrix * mv, packed as packGte does; false: something does not fit (the caller's slow way) */
__attribute__((optimize("O2"))) bool paletteGte(const dcm_mtx_t *pal, unsigned np, const int32_t mv[12], int shift, int zs) {
    if (!gteFits9(mv)) return false;
    gteLoadM(mv);
    const int rs = shift - zs, ts = 12 - zs;
    if (rs < 0 || ts < 0) return false;
    uint32_t bad = 0;
    for (unsigned p = 0; p < np; p++) {
        const int32_t *a = reinterpret_cast<const int32_t *>(&pal[p]);
        if (!gteFits9(a)) return false;
        int32_t r0[3], r1[3], r2[3], t[3];
        gteRow(a, r0);
        gteRow(a + 3, r1);
        gteRow(a + 6, r2);
        gteVec(a + 9, t);
        uint32_t *d = s_gte[p];
        const int32_t x0 = r0[0] >> rs, x1 = r1[0] >> rs, x2 = r2[0] >> rs, y0 = -(r0[1] >> rs), y1 = -(r1[1] >> rs),
                      y2 = -(r2[1] >> rs), z0 = -(r0[2] >> rs), z1 = -(r1[2] >> rs), z2 = -(r2[2] >> rs);
        bad |= (uint32_t)(x0 + 0x7fff) | (uint32_t)(x1 + 0x7fff) | (uint32_t)(x2 + 0x7fff) | (uint32_t)(y0 + 0x7fff) |
               (uint32_t)(y1 + 0x7fff) | (uint32_t)(y2 + 0x7fff) | (uint32_t)(z0 + 0x7fff) | (uint32_t)(z1 + 0x7fff) |
               (uint32_t)(z2 + 0x7fff);
        d[0] = (uint16_t)x0 | (uint32_t)x1 << 16;
        d[1] = (uint16_t)x2 | (uint32_t)y0 << 16;
        d[2] = (uint16_t)y1 | (uint32_t)y2 << 16;
        d[3] = (uint16_t)z0 | (uint32_t)z1 << 16;
        d[4] = (uint16_t)z2;
        const int32_t tx = (t[0] + mv[9]) >> ts, ty = -((t[1] + mv[10]) >> ts), tz = -((t[2] + mv[11]) >> ts);
        if (tz > 36000 || tz < -36000 || tx > 28000 || tx < -28000 || ty > 28000 || ty < -28000) return false;
        d[5] = (uint32_t)tx;
        d[6] = (uint32_t)ty;
        d[7] = (uint32_t)tz;
    }
    return bad < 0x10000u;
}

/* the joints at the animation's frame (the after-images draw the same pose again) */
void pose(Mdl *m, const Sp3dAnim &a) {
    if (m->bm.posed && m->poseRes == a.res && m->poseIdx == a.idx && m->poseFrame == a.frame) return;
    setAnim(m->bm, 0, a);
    m->bm.posed = 0;
    boss_model_pose(&m->bm, nullptr);
    m->poseRes = a.res;
    m->poseIdx = a.idx;
    m->poseFrame = a.frame;
}

}  // namespace

bool sp3d_load(uint32_t lba, uint32_t size, uint8_t *scratch) {
    if (!lowSlotBoss()) return false;
    sp3d_unload();
    if (!bossPakAllocWork() || !sr_cdReadBlocking(lba, 1, scratch)) return false;
    uint32_t end = 0;
    const unsigned n = le16(scratch + 6);
    for (unsigned i = 0; i < n && 48u + i * 16u <= 2048u; i++) {
        const uint8_t *e = scratch + 32 + i * 16;
        const uint32_t e1 = le32(e + 4) + le32(e + 8);
        if (memcmp(e, "MTPG", 4) && memcmp(e, "MTPL", 4) && e1 > end) end = e1;
    }
    end = (end + 2047u) & ~2047u;
    s_res = static_cast<uint8_t *>(sp_heap_alloc_high(end));
    if (!s_res || !bossPakLoadFromCd(lba, size, s_res, end, scratch, nullptr)) {
        printf("special: 3D pack not loaded (%u B)\n", (unsigned)end);
        return false;
    }
    s_mdlh = sec("MDLH");
    s_mmat = sec("MMAT");
    s_mtex = sec("MTEX");
    s_mlim = sec("MLIM");
    s_mvtx = sec("MVTX");
    s_mfac = sec("MFAC");
    s_spma = sec("SPMA");
    s_spnm = sec("SPNM");
    return s_mdlh && s_mmat && s_mtex && s_mlim && s_mvtx && s_mfac;
}

static int s_nsky = -1;
void sp3d_unload() {
    s_nsky = -1;
    if (lowSlotIsBoss()) bossPakReset();
    sp_heap_free(s_res);
    s_res = nullptr;
}

void *sp3d_model_load(const char *file) {
    Mdl *m = static_cast<Mdl *>(sp_heap_alloc(sizeof(Mdl)));
    if (!m) return nullptr;
    memset(m, 0, sizeof(*m));
    if (boss_res_load_model(&m->res, file) != 0) {
        printf("special: model %s missing\n", file);
        sp_heap_free(m);
        return nullptr;
    }
    m->h = s_mdlh + ((uintptr_t)m->res.bytes - 1u) * 64u;
    boss_Model_Init(&m->bm, 0);
    m->bm.res = &m->res;
    const u32 np = le16(m->h + 24) ? le16(m->h + 24) : 1u;
    m->bm.palette = static_cast<dcm_mtx_t *>(sp_heap_alloc(np * (u32)sizeof(dcm_mtx_t)));
    if (!m->bm.palette) {
        sp_heap_free(m);
        return nullptr;
    }
    memset(m->bm.palette, 0, np * sizeof(dcm_mtx_t));
    m->spma = findSpma(file);
    const unsigned nl = le16(m->h + 30), nt = le16(m->h + 28);
    m->limbs = static_cast<Limb *>(sp_heap_alloc(nl * (uint32_t)sizeof(Limb)));
    if (!m->limbs) return nullptr;
    for (unsigned l = 0; l < nl; l++) {
        const uint8_t *lim = s_mlim + (le32(m->h + 52) + l) * 16, *me = s_mmat + (le32(m->h + 44) + lim[10]) * 28;
        Limb &b = m->limbs[l];
        b.verts = s_mvtx + (le32(m->h + 56) + le16(lim + 2)) * kVtx;
        b.faces = s_mfac + (le32(m->h + 60) + le16(lim + 6)) * 8;
        b.nv = (uint8_t)(le16(lim + 4) > 64 ? 64 : le16(lim + 4));
        b.nf = (uint8_t)le16(lim + 8);
        b.pi = (uint8_t)le16(lim);
        int lo[3] = {32767, 32767, 32767}, hi[3] = {-32768, -32768, -32768};
        for (unsigned i = 0; i < b.nv; i++) {
            const int16_t *v = reinterpret_cast<const int16_t *>(b.verts + i * kVtx);
            for (int k = 0; k < 3; k++) {
                if (v[k] < lo[k]) lo[k] = v[k];
                if (v[k] > hi[k]) hi[k] = v[k];
            }
        }
        for (int k = 0; k < 3; k++) {
            b.c[k] = (int16_t)((lo[k] + hi[k]) >> 1);
            b.e[k] = (int16_t)(((hi[k] - lo[k]) >> 1) + 1);
        }
        const unsigned mf = le16(me + 2), tx = le16(me);
        b.cull = (mf & 0x300) == 0x100 ? 1 : (mf & 0x300) == 0x200 ? 2 : 0;
        b.vis = lim[11];
        b.visDef = lim[12];
        b.mixed = lim[13] & 1;
        b.plain = tx < nt;
        if (tx < nt) {
            const uint8_t *te = s_mtex + (le32(m->h + 48) + tx) * 12;
            b.page = pageHi(te[0], 0);
            b.clut = clutHi(le16(te + 2));
        }
    }
    const uint32_t nn = s_spnm ? le32(s_spnm) : 0;
    for (uint32_t i = 0; i < nn; i++)
        if (strncmp(reinterpret_cast<const char *>(s_spnm + 4 + i * 40), file, 31) == 0)
            m->spnm = s_spnm + le32(s_spnm + 4 + i * 40 + 36);
    return m;
}

void *sp3d_anim_load(const char *file, int kind) {
    Anm *a = static_cast<Anm *>(sp_heap_alloc(sizeof(Anm)));
    if (!a) return nullptr;
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    if (kind >= 2) {
        /* a material track: the rows of the model it plays on (pack_special.py spma) */
        const bool own = strncmp(file, "narc__ss_act_lz7__eff_", 22) == 0;
        if (own) {
            char base[32];
            size_t n = strlen(file) - 4;
            if (n > 31) n = 31;
            memcpy(base, file, n);
            base[n] = 0;
            for (uint32_t i = 0; s_spma && i < le32(s_spma); i++)
                if (strncmp(reinterpret_cast<const char *>(s_spma + 4 + i * 40), base, n) == 0)
                    a->spma = s_spma + 4 + i * 40;
        } else {
            const char *w = kind == 4 ? "mod__ss_map_sky" : "mod__ss_eme_light";
            for (uint32_t i = 0; s_spma && i < le32(s_spma); i++)
                if (strncmp(reinterpret_cast<const char *>(s_spma + 4 + i * 40), w, strlen(w)) == 0)
                    a->spma = s_spma + 4 + i * 40;
        }
        if (a->spma) return a;
    } else if (boss_res_load_anim(&a->res, file) == 0 && a->res.loaded) {
        return a;
    }
    printf("special: animation %s missing\n", file);
    sp_heap_free(a);
    return nullptr;
}

int sp3d_anim_frames(const void *anim, int idx) {
    const Anm *a = static_cast<const Anm *>(anim);
    if (!a) return -1;
    if (a->kind >= 2) return le16(a->spma + 32);
    BossModel t;
    boss_Model_Init(&t, 0);
    boss_Model_SetAnimation(&t, 0, &a->res, (u32)idx);
    return t.anm[0] && t.anm[0]->numFrames ? t.anm[0]->numFrames : -1;
}

bool sp3d_joint_world(void *mdl, const Sp3dAnim &jnt, const int32_t base[12], int joint, int32_t out[12]) {
    Mdl *m = static_cast<Mdl *>(mdl);
    if (!m) return false;
    pose(m, jnt);
    dcm_mtx_t o;
    memcpy(&m->bm.mdl_mtx, base, sizeof(dcm_mtx_t));   /* fx32 in the float fields, as boss_mtx_fx reads them */
    boss_model_joint_world(&m->bm, joint, &o);
    memcpy(out, &o, sizeof(o));
    return true;
}

void sp3d_begin(const int32_t view[12], int h, int tint) {
    memcpy(s_view, view, sizeof(s_view));
    s_viewIn = false;
    s_h = h;
    s_tint = tint;
    g_sp3dFaces = g_sp3dSplit = 0;
    write<Register::OFX>((uint32_t)(160 << 16));
    write<Register::OFY>((uint32_t)(120 << 16));
    write<Register::H>((uint32_t)h);
    write<Register::ZSF3>(1);
    write<Register::ZSF4>(1);
}

__attribute__((optimize("O2"))) void sp3d_pipe(void *mdl, const int32_t world[12]) {
    Mdl *m = static_cast<Mdl *>(mdl);
    if (!m) return;
    s_viewIn = false;
    int32_t mv[12];
    uint32_t g[8];
    mul43(mv, world, s_view);
    const uint8_t *h = m->h;
    /* 1/64 unit for the pieces around the camera (H / z must stay under 2 down to the near plane), else coarser: the
     * GTE's translation holds 36,000 */
    int zs = 6;
    while (!packGte(g, mv, h[20], zs))
        if (zs-- == 0) return;
    loadGte(g);
    const unsigned nl = le16(h + 30);
    const uint8_t *lim = s_mlim + le32(h + 52) * 16, *vtx = s_mvtx + le32(h + 56) * kVtx,
                  *fac = s_mfac + le32(h + 60) * 8, *mat = s_mmat + le32(h + 44) * 28, *tex = s_mtex + le32(h + 48) * 12;
    Emit e;
    e.cmd = 0x2C000000u | grey(s_tint);
    e.near = 3 << zs;
    e.nearCut = e.near - (e.near >> 2);
    s_dz[0] = (int16_t)(g[3] & 0xffff); s_dz[1] = (int16_t)(g[3] >> 16); s_dz[2] = (int16_t)g[4]; s_dz[3] = (int32_t)g[7];
    const int dx[4] = {(int16_t)(g[0] & 0xffff), (int16_t)(g[0] >> 16), (int16_t)(g[1] & 0xffff), (int32_t)g[5]},
              dy[4] = {(int16_t)(g[1] >> 16), (int16_t)(g[2] & 0xffff), (int16_t)(g[2] >> 16), (int32_t)g[6]};
    e.zs = zs;
    e.bias = 18 * 8;
    const int wholeZ = kWholeZ << zs, splitZ = kWholeZ << zs, farZ = 1500 << zs;
    for (unsigned l = 0; l < nl; l++, lim += 16) {
        const uint8_t *v0 = vtx + le16(lim + 2) * kVtx, *f0 = fac + le16(lim + 6) * 8;
        const unsigned nv = le16(lim + 4), nf = le16(lim + 8);
        const uint8_t *me = mat + lim[10] * 28, *te = tex + le16(me) * 12;
        const unsigned mf = le16(me + 2), cull = (mf & 0x300) == 0x100 ? 1 : (mf & 0x300) == 0x200 ? 2 : 0;
        e.page = pageHi(te[0], 0);
        e.clut = clutHi(le16(te + 2));
        e.cull = cull;
        /* its depths, from its extents: a far limb goes to the asm loop as it is */
        const Limb &lb = m->limbs[l];
        const int zc = ((lb.c[0] * s_dz[0] + lb.c[1] * s_dz[1] + lb.c[2] * s_dz[2]) >> 12) + s_dz[3],
                  zh = ((lb.e[0] * iabs(s_dz[0]) + lb.e[1] * iabs(s_dz[1]) + lb.e[2] * iabs(s_dz[2])) >> 12) + 1;
        const int zmin = zc - zh, zmax = zc + zh;
        if (zmax < e.near || zmin > farZ) continue;
        /* all of it beside, above or below the screen: |x| H > 160 z for its nearest point at its farthest depth */
        {
            const int xc = ((lb.c[0] * dx[0] + lb.c[1] * dx[1] + lb.c[2] * dx[2]) >> 12) + dx[3],
                      xh = ((lb.e[0] * iabs(dx[0]) + lb.e[1] * iabs(dx[1]) + lb.e[2] * iabs(dx[2])) >> 12) + 1;
            if ((iabs(xc) - xh) * s_h > zmax * 164) continue;
            const int yc = ((lb.c[0] * dy[0] + lb.c[1] * dy[1] + lb.c[2] * dy[2]) >> 12) + dy[3],
                      yh = ((lb.e[0] * iabs(dy[0]) + lb.e[1] * iabs(dy[1]) + lb.e[2] * iabs(dy[2])) >> 12) + 1;
            if ((iabs(yc) - yh) * s_h > zmax * 124) continue;
        }
        if (zmin >= splitZ) {
            ChainFast cf;
            chainFastBegin(cf);
            SrLimbDrawArgs da;
            da.verts = v0;
            da.faces = f0;
            da.nv = nv;
            da.nf = nf;
            da.pageHi = e.page;
            da.clutHi = e.clut;
            da.cullMode = cull;
            da.arena = cf.arena;
            da.ot = cf.ot + 504 + (e.bias >> 6);   /* otOf's far slope */
            da.used = cf.used;
            da.cap = cf.cap;
            da.prims = cf.prims;
            da.words = cf.words;
            da.near = zmin < 16;
            da.zShift = (uint32_t)(zs + 5);
            da.tintRgb = grey(s_tint);
            spLimbDraw(&da);
            cf.used = da.used;
            cf.prims = da.prims;
            cf.words = da.words;
            chainFastEnd(cf);
            continue;
        }
        srLimbTransform(s_rec, v0, nv > 64 ? 64 : nv);
        ChainFast cf;
        chainFastBegin(cf);
        /* the last eight edges cut: the next face of the row shares one with this face */
        EdgeBuf *const eb = reinterpret_cast<EdgeBuf *>(kScratch);
        uint32_t key[8] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
        unsigned slot = 0;
        auto edge = [&](unsigned p, unsigned q) -> const EdgeBuf & {
            const uint32_t kk = p << 8 | q;
            for (unsigned i = 0; i < 8; i++)
                if (key[i] == kk) return eb[i];
            EdgeBuf &d = eb[slot];
            key[slot] = kk;
            slot = (slot + 1) & 7;
            cutEdge(d, v0 + p * kVtx, v0 + q * kVtx, s_rec[p], s_rec[q], zs, e.near);
            return d;
        };
        for (unsigned f = 0; f < nf; f++) {
            const uint8_t *fe = f0 + f * 8;
            const unsigned i0 = fe[4], i1 = fe[5], i2 = fe[6], i3 = fe[fe[0] == 4 ? 7 : 6];
            const SrLimbRec &a = s_rec[i0], &b = s_rec[i1], &c = s_rec[i2], &d = s_rec[i3];
            if (a.sz < e.near || b.sz < e.near || c.sz < e.near || d.sz < e.near) {
                if (a.sz < e.near && b.sz < e.near && c.sz < e.near && d.sz < e.near) continue;
            } else {
                /* all of it beside the screen: nothing to cut */
                const int32_t all = a.sxy & b.sxy & c.sxy & d.sxy;
                if (all < 0 || (int16_t)all < 0) continue;
                if (sx(a.sxy) >= 320 && sx(b.sxy) >= 320 && sx(c.sxy) >= 320 && sx(d.sxy) >= 320) continue;
                if (sy(a.sxy) >= 240 && sy(b.sxy) >= 240 && sy(c.sxy) >= 240 && sy(d.sxy) >= 240) continue;
            }
            if (a.sz >= wholeZ && b.sz >= wholeZ && c.sz >= wholeZ && d.sz >= wholeZ) {
                /* no edge of it is cut (edgeCuts) */
                if (cull) {
                    const int bx = sx(b.sxy), by = sy(b.sxy), cx = sx(c.sxy), cy = sy(c.sxy), ax = sx(a.sxy), ay = sy(a.sxy);
                    int k = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
                    if (cull == 1 ? k >= 0 : k <= 0) {
                        const int dx = sx(d.sxy), dy = sy(d.sxy);
                        k = (dx - bx) * (cy - by) - (dy - by) * (cx - bx);
                        if (cull == 1 ? k >= 0 : k <= 0) continue;
                    }
                }
                if (cf.used + 10 > cf.cap) break;
                const uint8_t *const ta = v0 + i0 * kVtx + 8, *const tb = v0 + i1 * kVtx + 8, *const tc = v0 + i2 * kVtx + 8,
                              *const td = v0 + i3 * kVtx + 8;
                uint32_t *p = cf.arena + cf.used, *ot = cf.ot + otOf(((a.sz + b.sz + c.sz + d.sz) << 1 >> zs) + e.bias);
                cf.used += 10;
                cf.prims++;
                cf.words += 9;
                p[0] = 9u << 24 | (*ot & 0xffffffu);
                *ot = (uint32_t)(uintptr_t)p & 0xffffffu;
                p[1] = e.cmd;
                p[2] = (uint32_t)a.sxy; p[3] = e.clut | le16(ta);
                p[4] = (uint32_t)b.sxy; p[5] = e.page | le16(tb);
                p[6] = (uint32_t)c.sxy; p[7] = le16(tc);
                p[8] = (uint32_t)d.sxy; p[9] = le16(td);
                continue;
            }
            /* its edges 0-2 and 1-3 run along the pipe (pack_special.py) */
            const EdgeBuf &el = edge(i0, i2);
            emitStrip(el, edge(i1, i3), e, cf);
        }
        chainFastEnd(cf);
    }
}

/* 64 quads in the plane z = -scale, facing the camera: the same grid on the screen in every frame, only its texture
 * moves. The quads on the screen are kept from the first frame. */
struct SkyQuad { uint32_t xy[4]; uint16_t uv[4]; uint32_t mat; };   /* its corners as the GPU takes them */
static SkyQuad s_sky[64];
static void skyBuild(const uint8_t *h) {
    const uint8_t *lim = s_mlim + le32(h + 52) * 16, *vtx = s_mvtx + le32(h + 56) * kVtx, *fac = s_mfac + le32(h + 60) * 8;
    s_nsky = 0;
    for (unsigned l = 0; l < le16(h + 30); l++, lim += 16) {
        const uint8_t *v0 = vtx + le16(lim + 2) * kVtx, *f0 = fac + le16(lim + 6) * 8;
        for (unsigned f = 0; f < le16(lim + 8) && s_nsky < 64; f++) {
            SkyQuad &q = s_sky[s_nsky];
            int px[4], py[4];
            for (int i = 0; i < 4; i++) {
                const uint8_t *vp = v0 + f0[f * 8 + 4 + i] * kVtx;
                const int z = le16(vp + 4) ? -(int16_t)le16(vp + 4) : 1;
                px[i] = 160 + (int16_t)le16(vp) * s_h / z;
                py[i] = 120 - (int16_t)le16(vp + 2) * s_h / z;
                q.uv[i] = le16(vp + 8);
            }
            /* a Z-order quad with its sides along the axes: two opposite corners say it all; flip: 0-1 runs down */
            const uint32_t x0 = (uint16_t)px[0], x1 = (uint16_t)px[3], y0 = (uint32_t)py[0] << 16, y1 = (uint32_t)py[3] << 16;
            const bool flip = px[1] == px[0];
            q.xy[0] = x0 | y0;
            q.xy[1] = flip ? x0 | y1 : x1 | y0;
            q.xy[2] = flip ? x1 | y0 : x0 | y1;
            q.xy[3] = x1 | y1;
            q.mat = lim[10] & 3u;
            if ((px[0] < 0 && px[3] < 0) || (px[0] >= 320 && px[3] >= 320) || (py[0] < 0 && py[3] < 0) ||
                (py[0] >= 240 && py[3] >= 240))
                continue;
            s_nsky++;
        }
    }
}
__attribute__((optimize("O2"))) void sp3d_sky(void *mdl, const Sp3dAnim &mat, int scale) {
    Mdl *m = static_cast<Mdl *>(mdl);
    if (!m) return;
    (void)scale;           /* the plane's size and distance scale together: the picture does not depend on it */
    const uint8_t *h = m->h, *mt = s_mmat + le32(h + 44) * 28, *tex = s_mtex + le32(h + 48) * 12;
    if (s_nsky < 0) skyBuild(h);
    const Anm *an = static_cast<const Anm *>(mat.res);
    const uint8_t *rows = nullptr;
    unsigned nm = 0;
    if (an && an->spma) {
        const int nf = le16(an->spma + 32);
        nm = le16(an->spma + 34);
        rows = s_spma + le32(an->spma + 36) + (unsigned)(mat.frame < nf ? mat.frame : nf - 1) * nm * 4u;
    }
    uint32_t page[4] = {}, clut[4] = {};
    uint32_t duv[4] = {};
    for (unsigned k = 0; k < 4 && k < le16(h + 26); k++) {
        const uint8_t *te = tex + le16(mt + k * 28) * 12;
        page[k] = pageHi(te[0], 0);
        clut[k] = clutHi(le16(te + 2));
        if (k < nm) {
            duv[k] = (uint32_t)rows[k * 4 + 2] | (uint32_t)rows[k * 4 + 3] << 8;
        }
    }
    const uint32_t cmd = 0x2C000000u | grey(s_tint);
    ChainFast cf;
    chainFastBegin(cf);
    uint32_t *const ot = cf.ot + kOtSky;
    for (int i = 0; i < s_nsky && cf.used + 10 <= cf.cap; i++) {
        const SkyQuad &q = s_sky[i];
        const uint32_t d = duv[q.mat], lo = d & 0x7f7fu;
        /* u and v each move by their own part of d, modulo 256 */
        auto uv = [&](int c) { const uint32_t t = q.uv[c]; return ((t & 0x7f7fu) + lo) ^ ((t ^ d) & 0x8080u); };
        uint32_t *p = cf.arena + cf.used;
        cf.used += 10;
        p[0] = 9u << 24 | (*ot & 0xffffffu);
        *ot = (uint32_t)(uintptr_t)p & 0xffffffu;
        p[1] = cmd;
        p[2] = q.xy[0];
        p[3] = uv(0) | clut[q.mat];
        p[4] = q.xy[1];
        p[5] = uv(1) | page[q.mat];
        p[6] = q.xy[2];
        p[7] = uv(2);
        p[8] = q.xy[3];
        p[9] = uv(3);
        cf.prims++;
        cf.words += 9;
    }
    chainFastEnd(cf);
}

__attribute__((optimize("O2"))) void sp3d_model(void *mdl, const Sp3dAnim &jnt, const Sp3dAnim &vis,
                                                const Sp3dAnim &mat, const int32_t world[12], int light) {
    Mdl *m = static_cast<Mdl *>(mdl);
    if (!m) return;
    s_viewIn = false;
    const uint8_t *h = m->h;
    const int shift = h[20];
    unsigned np = le16(h + 24);
    if (np == 0) np = 1;
    if (np > (unsigned)kMaxPal) np = kMaxPal;
    int32_t mv[12];
    mul43(mv, world, s_view);
    const int z0 = -mv[11] >> 12;
    if (z0 < -60 || z0 > 1500) return;
    pose(m, jnt);
    int zs = shift - 2 > 8 ? 8 : shift - 2;
    if (!paletteGte(m->bm.palette, np, mv, shift, zs)) {
        static int32_t pm[kMaxPal][12];
        for (unsigned p = 0; p < np; p++) {
            mul43(pm[p], reinterpret_cast<const int32_t *>(&m->bm.palette[p]), mv);
            while (zs > 0 && !packGte(s_gte[p], pm[p], shift, zs)) zs--;
        }
        for (unsigned p = 0; p < np; p++) packGte(s_gte[p], pm[p], shift, zs);
    }
    u8 vb[64];
    const u8 *vp = nullptr;
    const Anm *va = static_cast<const Anm *>(vis.res);
    if (va && va->res.loaded) {
        setAnim(m->bm, 4, vis);
        boss_ps1_visibility(m->bm.anm[4], &m->res.mdl, vb);
        vp = vb;
    }
    const uint8_t *rows = nullptr;
    unsigned nrow = 0;
    const Anm *an = static_cast<const Anm *>(mat.res);
    if (an && an->spma) {
        const int nf = le16(an->spma + 32);
        nrow = le16(an->spma + 34);
        rows = s_spma + le32(an->spma + 36) + (unsigned)(mat.frame < nf ? mat.frame : nf - 1) * nrow * 4u;
    }
    /* the after-images' light colour 0x6182 over Sonic's materials (diffuse 0xb5b5b5, half ambient) */
    uint32_t tint = grey(s_tint);
    if (light) tint = (uint32_t)(0x08 * s_tint >> 7) | (uint32_t)(0x2e * s_tint >> 7) << 8 | (uint32_t)(0x5b * s_tint >> 7) << 16;

    const bool nearMap = z0 < 72;
    ChainFast cf;
    chainFastBegin(cf);
    SrLimbDrawArgs da;
    memset(&da, 0, sizeof(da));
    da.arena = cf.arena;
    da.ot = nearMap ? cf.ot : cf.ot + 504;   /* otOf's two slopes: srLimbDraw sorts at 160 + (sum of 4 z >> zShift) */
    da.used = cf.used;
    da.cap = cf.cap;
    da.zShift = (uint32_t)(nearMap ? zs - 1 : zs + 5);
    da.tintRgb = tint;
    uint32_t last = 0xffffffffu;
    const uint8_t *lim = s_mlim + le32(h + 52) * 16;
    const uint8_t *vtx = s_mvtx + le32(h + 56) * kVtx, *fac = s_mfac + le32(h + 60) * 8;
    const uint8_t *mats = s_mmat + le32(h + 44) * 28, *texs = s_mtex + le32(h + 48) * 12;
    const unsigned nt = le16(h + 28), nl = le16(h + 30);
    const bool clear = z0 >= (rows ? 24 : 14);   /* nothing of it near the camera (Sonic: about 5 units around his centre) */
    const bool simple = !rows && !m->spnm && zs >= 2;
    da.near = !clear;
    for (unsigned l = 0; l < nl; l++, lim += 16) {
        const Limb &b = m->limbs[l];
        if (simple && b.plain) {
            if (!b.nv || !b.nf) continue;
            if (b.vis != 0xff && (vp ? b.vis < 64 && !vp[b.vis] : !b.visDef)) continue;
            da.verts = b.verts;
            da.faces = b.faces;
            da.nv = b.nv;
            da.nf = b.nf;
            da.pageHi = b.page;
            da.clutHi = b.clut;
            da.cullMode = b.cull;
            if (b.mixed) {
                (clear ? spLimbDrawMixed : srLimbDrawMixed)(&da, &s_gte[0][0], &last);
            } else {
                if (b.pi != last && b.pi < np) loadGte(s_gte[b.pi]);
                last = b.pi;
                if (clear) spLimbDraw(&da);
                else srLimbDraw(&da);
            }
            continue;
        }
        const unsigned pi = le16(lim), nv = le16(lim + 4), nf = le16(lim + 8), vn = lim[11];
        if (!nv || !nf) continue;
        if (vp ? (vn != 0xff && vn < 64 && !vp[vn]) : (vn != 0xff && !lim[12])) continue;
        const uint8_t *me = mats + lim[10] * 28;
        unsigned tx = le16(me);
        const unsigned mf = le16(me + 2);
        const uint8_t *v0 = vtx + le16(lim + 2) * kVtx, *f0 = fac + le16(lim + 6) * 8;
        Look k;
        memset(&k, 0, sizeof(k));
        k.abr = -1;
        k.cull = (mf & 0x300) == 0x100 ? 1 : (mf & 0x300) == 0x200 ? 2 : 0;
        int alpha = 31;
        if (rows && lim[10] < nrow) {
            const uint8_t *r = rows + lim[10] * 4;
            alpha = r[1];
            if (alpha == 0) continue;
            k.du = (int8_t)r[2];
            k.dv = (int8_t)r[3];
            if ((int8_t)r[0] >= 0 && r[0] != tx && r[0] < nt && tx < nt) {
                const uint8_t *t0 = texs + tx * 12, *t1 = texs + r[0] * 12;
                k.du += t1[4] - t0[4];
                k.dv += t1[6] - t0[6];
                tx = r[0];
            }
        }
        k.untex = tx >= nt;
        if (!k.untex) {
            const uint8_t *te = texs + tx * 12;
            k.page = pageHi(te[0], 0);
            k.clut = clutHi(le16(te + 2));
        }
        const bool gem = m->spnm != nullptr;
        if (gem) {
            /* the emerald (ss_eme<n>): two materials, translucent stone in its colour and the reflections over it */
            k.lit = world;
            k.nrm = m->spnm;
            const uint32_t d = le32(me + 4);
            k.dif = d & 0xffffff;
            k.amb = k.untex ? (k.dif >> 1 & 0x7f7f7f) : 0x4a4a4a;
            k.abr = k.untex ? 0 : -1;
        }
        if (alpha < 28) k.abr = alpha < 12 ? 3 : 0;
        k.page |= (uint32_t)(k.abr > 0 ? k.abr : 0) << 21;
        k.rgb = tint;
        if (k.abr < 0 && !k.untex && !k.du && !k.dv && !gem && zs >= 2) {
            da.verts = v0;
            da.faces = f0;
            da.nv = nv;
            da.nf = nf;
            da.pageHi = k.page;
            da.clutHi = k.clut;
            da.cullMode = k.cull;
            if (lim[13] & 1) {
                (clear ? spLimbDrawMixed : srLimbDrawMixed)(&da, &s_gte[0][0], &last);
            } else {
                if (pi != last && pi < np) loadGte(s_gte[pi]);
                last = pi;
                (clear ? spLimbDraw : srLimbDraw)(&da);
            }
            continue;
        }
        g_sp3dFaces += da.prims;
        cf.used = da.used;
        cf.prims = da.prims;
        cf.words = da.words;
        chainFastEnd(cf);
        da.prims = da.words = 0;
        for (unsigned i = 0; i < (nv > 64 ? 64 : nv); i++) {
            const unsigned vpi = (lim[13] & 1) ? le16(v0 + i * kVtx + 6) : pi;
            if (vpi != last && vpi < np) {
                loadGte(s_gte[vpi]);
                last = vpi;
            }
            if (!(lim[13] & 1)) {
                srLimbTransform(s_rec, v0, nv > 64 ? 64 : nv);
                break;
            }
            srLimbTransform(&s_rec[i], v0 + i * kVtx, 1);
        }
        emitFaces(v0, f0, nf, le16(lim + 6), zs, k);
        chainFastBegin(cf);
        da.used = cf.used;
    }
    g_sp3dFaces += da.prims;
    cf.used = da.used;
    cf.prims = da.prims;
    cf.words = da.words;
    chainFastEnd(cf);
}

/* .text.spRing: next to the loop that calls them (overlay.ld), some 90 times a picture */
__attribute__((optimize("O2"), section(".text.spRing"))) void sp3d_sprite(const Sp3dSprite &im, const int32_t world[12], bool facing,
                                                                          int32_t kx, int32_t ky, bool hflip, ChainFast &cf) {
    int32_t v[12];
    viewVec(v + 9, world + 9);
    for (int c = 0; c < 3; c++) v[9 + c] += s_view[9 + c];
    if (!facing) {
        viewVec(v, world);
        viewVec(v + 3, world + 3);
    }
    sp3d_sprite_view(im, v, facing, kx, ky, hflip, cf);
}
/* round(a * inv / 2^24): the screen's pixels from Q12 units and H / z in Q20 */
SR_GTE_INLINE int32_t toPixel(int32_t a, int32_t inv) { return (int32_t)(((int64_t)a * inv + 0x800000) >> 24); }
__attribute__((optimize("O2"), section(".text.spRing"))) void sp3d_sprite_view(const Sp3dSprite &im, const int32_t v[12], bool facing,
                                                                               int32_t kx, int32_t ky, bool hflip, ChainFast &cf) {
    const int32_t z = -v[11];
    if (z < 3 * 4096 || z > 1500 * 4096) return;
    const int w = im.w, h = im.h, ox = hflip ? w - im.ox : im.ox, oy = im.oy;
    const int32_t z4 = z >> 4;                    /* Q8 */
    int xa, ya, xb, yb, xc, yc, xd, yd;           /* its corners: a b above c d */
    if (facing) {
        /* one division: H / z in Q20 (positions Q4, scales Q12) */
        const int32_t inv = (int32_t)(((uint32_t)s_h << 20) / (uint32_t)z4);
        const int32_t px = (160 << 4) + (int32_t)((int64_t)v[9] * inv >> 20), py = (120 << 4) - (int32_t)((int64_t)v[10] * inv >> 20);
        const int32_t sxf = (int32_t)((int64_t)kx * inv >> 12), syf = (int32_t)((int64_t)ky * inv >> 12);
        const int32_t l = px - (ox * sxf >> 8), r = l + (w * sxf >> 8), u = py - (oy * syf >> 8), d = u + (h * syf >> 8);
        xa = xc = (int16_t)((l + 8) >> 4);
        xb = xd = (int16_t)((r + 8) >> 4);
        ya = yb = (int16_t)((u + 8) >> 4);
        yc = yd = (int16_t)((d + 8) >> 4);
    } else {
        /* the first corner and the steps along the two sides, Q12 (the sides' vectors are under 16 units) */
        const int32_t a0 = v[0], a1 = v[1], a2 = v[2], b0 = v[3], b1 = v[4], b2 = v[5];
        const int32_t X = v[9] - a0 * ox + b0 * oy, Y = v[10] - a1 * ox + b1 * oy;
        const int32_t wx = a0 * w, wy = a1 * w, hx = b0 * h, hy = b1 * h;
        int32_t za = z, zb = z, zc = z, zd = z;
        if (a2 | b2) {
            const int32_t Z = v[11] - a2 * ox + b2 * oy, wz = a2 * w, hz = b2 * h;
            za = -Z; zb = -(Z + wz); zc = -(Z - hz); zd = -(Z + wz - hz);
        }
        za >>= 4; zb >>= 4; zc >>= 4; zd >>= 4;
        if (za < 3 * 256 || zb < 3 * 256 || zc < 3 * 256 || zd < 3 * 256) return;
        const uint32_t H = (uint32_t)s_h << 20;
        int32_t inv = (int32_t)(H / (uint32_t)za);   /* nearly always all four at the same depth */
        xa = (int16_t)(160 + toPixel(X, inv));
        ya = (int16_t)(120 - toPixel(Y, inv));
        if (zb != za) inv = (int32_t)(H / (uint32_t)zb);
        xb = (int16_t)(160 + toPixel(X + wx, inv));
        yb = (int16_t)(120 - toPixel(Y + wy, inv));
        if (zc != zb) inv = (int32_t)(H / (uint32_t)zc);
        xc = (int16_t)(160 + toPixel(X - hx, inv));
        yc = (int16_t)(120 - toPixel(Y - hy, inv));
        if (zd != zc) inv = (int32_t)(H / (uint32_t)zd);
        xd = (int16_t)(160 + toPixel(X + wx - hx, inv));
        yd = (int16_t)(120 - toPixel(Y + wy - hy, inv));
    }
    int x0 = xa, x1 = xa, y0 = ya, y1 = ya;
    if (xb < x0) x0 = xb;
    if (xb > x1) x1 = xb;
    if (xc < x0) x0 = xc;
    if (xc > x1) x1 = xc;
    if (xd < x0) x0 = xd;
    if (xd > x1) x1 = xd;
    if (yb < y0) y0 = yb;
    if (yb > y1) y1 = yb;
    if (yc < y0) y0 = yc;
    if (yc > y1) y1 = yc;
    if (yd < y0) y0 = yd;
    if (yd > y1) y1 = yd;
    if (x1 <= 0 || x0 >= 320 || y1 <= 0 || y0 >= 240 || x1 - x0 > 1000 || y1 - y0 > 500 || x0 < -1000 || y0 < -500 ||
        x1 == x0 || y1 == y0)
        return;
    const uint32_t used = cf.used;
    if (used + 10 > cf.cap) return;               /* chainFastEnd counts it */
    uint32_t *const p = cf.arena + used, *const ot = cf.ot + otOf(z >> 9);
    cf.used = used + 10;
    cf.prims++;
    cf.words += 9;
    unsigned u0 = im.u, u1 = u0 + (unsigned)w, v0 = im.v, v1 = v0 + (unsigned)h;
    if (u1 > 255) u1 = 255;
    if (v1 > 255) v1 = 255;
    if (hflip) {
        const unsigned s = u0;
        u0 = u1;
        u1 = s;
    }
    v0 <<= 8;
    v1 <<= 8;
    p[0] = 9u << 24 | (*ot & 0xffffffu);
    *ot = (uint32_t)(uintptr_t)p & 0xffffffu;
    p[1] = 0x2C000000u | grey(s_tint);
    p[2] = (uint32_t)(uint16_t)xa | (uint32_t)ya << 16;
    p[3] = u0 | v0 | (uint32_t)im.clut << 16;
    p[4] = (uint32_t)(uint16_t)xb | (uint32_t)yb << 16;
    p[5] = u1 | v0 | (uint32_t)im.tpage << 16;
    p[6] = (uint32_t)(uint16_t)xc | (uint32_t)yc << 16;
    p[7] = u0 | v1;
    p[8] = (uint32_t)(uint16_t)xd | (uint32_t)yd << 16;
    p[9] = u1 | v1;
}

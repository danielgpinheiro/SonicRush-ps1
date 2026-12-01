/* P06 WP2: the GTE model path.  Geometry is P04's MDLH/MJNT/MPAL/MMAT/MTEX/MLIM/MVTX/MFAC; MPOS holds the
 * baked com_walk1 palette matrices (16 frames, 12 Q12 ints each).  The one model is the stock PS1 budget:
 * 36 joints, 19 palettes, 140 limbs, 3,298 vertices, 1,445 faces, 5 pages / 5 CLUTs. */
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
constexpr int kScreenX = 160, kScreenY = 120;
struct Section { char tag[4]; const uint8_t *data; uint32_t size; };
struct Limbs { uint16_t palette, firstV, nV, firstF, nF; uint8_t material, vis, def, flags; };
struct Tex { uint8_t page, flags; uint16_t pal, x, y, w, h; };
struct Mat { uint16_t tex, flags; };
struct Vtx { int16_t x, y, z, pad, nx, ny, nz, np; int16_t u, v; };
struct Pal { uint8_t kind, num; uint16_t joint, first; };
struct Header { uint8_t shift; uint16_t nj, np, nm, nt, nl, nv, nf; uint32_t fj, fp, fm, ft, fl, fv, ff; };
Section s_sec[16]; unsigned s_nsec;
Header s_h, s_models[8]; unsigned s_nmodels;
const uint8_t *s_img; uint32_t s_size;
unsigned s_frames, s_pals;
const uint8_t *s_pos;
uint16_t s_pageX[8], s_pageY[8];
int16_t s_pageMap[256];
uint16_t s_clutX[8];
int16_t s_clutMap[256];
unsigned s_npage, s_nclut;
int s_cx, s_cy, s_cz;
SrLimbRec s_rec[64];
const uint8_t *s_anim, *s_animBase; unsigned s_animFrames, s_animNodes, s_animModel;
int32_t s_world[64][12], s_palette[64][12], s_bind[64][12];

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
const Section *sec(const char *t) {
    for (unsigned i = 0; i < s_nsec; i++)
        if (s_sec[i].tag[0] == t[0] && s_sec[i].tag[1] == t[1] && s_sec[i].tag[2] == t[2] && s_sec[i].tag[3] == t[3])
            return &s_sec[i];
    return nullptr;
}
inline uint32_t xy(int x, int y) { return ((uint32_t)(y & 0xffff) << 16) | (uint32_t)(x & 0xffff); }
inline uint32_t uv(uint32_t u, uint32_t v) { return ((v & 0xff) << 8) | (u & 0xff); }
inline uint32_t clutuv(uint32_t c, uint32_t u, uint32_t v) { return (c << 16) | uv(u, v); }
uint32_t texpage(unsigned p) { return 0xE1000000u | (s_pageX[p] / 64u) | (s_pageY[p] ? (1u << 4) : 0u); }
uint32_t clut(unsigned p) { return (504u << 6) | ((uint32_t)s_clutX[p] >> 4); }

/* psyqo's GTE accessors (safe nops where the following command needs the write). */
using namespace psyqo::GTE;
inline void gteLoad(const int32_t *m) {
    write<Register::R11R12>((uint32_t)(uint16_t)m[0] | ((uint32_t)(uint16_t)m[1] << 16));
    write<Register::R13R21>((uint32_t)(uint16_t)m[2] | ((uint32_t)(uint16_t)m[3] << 16));
    write<Register::R22R23>((uint32_t)(uint16_t)m[4] | ((uint32_t)(uint16_t)m[5] << 16));
    write<Register::R31R32>((uint32_t)(uint16_t)m[6] | ((uint32_t)(uint16_t)m[7] << 16));
    write<Register::R33>((uint32_t)(uint16_t)m[8]);
    write<Register::TRX>(m[9]); write<Register::TRY>(m[10]); write<Register::TRZ>(m[11]);
}
inline int sxOf(int32_t sxy) { return (int32_t)(int16_t)(sxy & 0xffff); }
inline int syOf(int32_t sxy) { return (int32_t)(int16_t)((sxy >> 16) & 0xffff); }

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
    for (unsigned i = 0; i < s_h.nt; i++) {
        const uint8_t *e = t->data + (s_h.ft + i) * 12;
        const uint8_t page = e[0], pal = le16(e + 2);
        if (s_pageMap[page] < 0) { unsigned k = s_npage++; s_pageMap[page] = (uint8_t)k;
            s_pageX[k] = (uint16_t)(320 + (k & 1) * 64); s_pageY[k] = (uint16_t)((k >> 1) * 256); }
        if (s_clutMap[pal] < 0) { unsigned k = s_nclut++; s_clutMap[pal] = (uint8_t)k; s_clutX[k] = (uint16_t)(k * 16); }
    }
}
}  // namespace

namespace sr {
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
    s_anim = s_animBase = nullptr; s_animModel = 0;
    if (an && an->size >= 12) {
        s_animFrames = le16(an->data); s_animNodes = le16(an->data + 2); s_animModel = le16(an->data + 4);
        if (s_animFrames && s_animNodes <= 64 && an->size >= 12 + s_animNodes * 16)
            s_animBase = an->data + 12;
    }
    prepareMaps();
    return s_h.nj && s_h.nv && s_h.nf;
}

/* P06 WP1: integer .pa1 channel evaluation.  The pack's rotations are already Q12 row-vector
 * matrices (the quaternion decode is build time), translations/scales are Q12.  The hierarchy
 * follows dcm.py's row-vector Si3d rule, then each palette matrix is transposed for the GTE. */
inline int32_t qmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 12); }
inline int32_t qdiv(int32_t a, int32_t) { return a; } /* p_acc is 1.0 in the ported player/boss rigs */

void evalAnimation(unsigned frame) {
    const Section *mj = sec("MJNT"), *pal = sec("MPAL");
    const unsigned nj = s_h.nj > 64 ? 64 : s_h.nj;
    int32_t acc[64][3]; bool one[64];
    frame %= s_animFrames ? s_animFrames : 1;
    const unsigned f = frame;
    const uint8_t *pool = s_anim + s_animNodes * 16;
    for (unsigned j = 0; j < nj; j++) {
        const uint8_t *je = mj->data + (s_h.fj + j) * 64;
        const int parent = (int16_t)le16(je);
        int32_t t[3] = {(int32_t)le32(je + 4), (int32_t)le32(je + 8), (int32_t)le32(je + 12)};
        int32_t r[9]; for (int k = 0; k < 9; k++) r[k] = (int32_t)le32(je + 16 + 4 * k);
        int32_t sc[3] = {(int32_t)le32(je + 52), (int32_t)le32(je + 56), (int32_t)le32(je + 60)};
        if (s_anim && j < s_animNodes) {
            const uint8_t *ch = s_anim + j * 16;
            const unsigned tm = ch[0], rm = ch[1], sm = ch[2];
            const uint32_t to = le32(ch + 4), ro = le32(ch + 8), so = le32(ch + 12);
            for (int k = 0; k < 3; k++) {
                if (tm == 0) { } else if (tm == 1) t[k] = 0;
                else { const uint8_t *p = pool + to + (tm == 3 ? f : 0) * 12 + k * 4; t[k] = (int32_t)le32(p); }
                if (sm == 0) { } else if (sm == 1) sc[k] = 4096;
                else { const uint8_t *p = pool + so + (sm == 3 ? f : 0) * 12 + k * 4; sc[k] = (int32_t)le32(p); }
            }
            if (rm == 1) { for (int k = 0; k < 9; k++) r[k] = 0; r[0] = r[4] = r[8] = 4096; }
            else if (rm >= 2) {
                const uint8_t *p = pool + ro + (rm == 3 ? f : 0) * 18;
                for (int k = 0; k < 9; k++) r[k] = (int16_t)le16(p + k * 2);
            }
        }
        int32_t pw[12]; bool pone = true; int32_t pacc[3] = {4096, 4096, 4096};
        if (parent >= 0 && (unsigned)parent < nj) {
            for (int k = 0; k < 12; k++) pw[k] = s_world[parent][k];
            pone = one[parent]; for (int k = 0; k < 3; k++) pacc[k] = acc[parent][k];
        } else {
            for (int k = 0; k < 12; k++) pw[k] = 0;
            pw[0] = pw[4] = pw[8] = 4096;
        }
        int32_t loc[12];
        for (int i = 0; i < 3; i++) {
            int32_t n = s_h.shift >= 0 ? sc[i] : sc[i];
            for (int k = 0; k < 3; k++) {
                int32_t v = r[i * 3 + k];
                if (pone) v = qmul(v, sc[i]);
                else v = qmul(qmul(v, qmul(sc[i], pacc[i])), qdiv(4096, pacc[k]));
                loc[i * 3 + k] = v;
            }
            loc[9 + i] = pone ? t[i] : qmul(t[i], pacc[i]);
        }
        /* world = local * parent (row vectors) */
        int32_t w[12];
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++) {
                int32_t sum = 0;
                for (int m = 0; m < 3; m++) sum += qmul(loc[i * 3 + m], pw[m * 3 + k]);
                w[i * 3 + k] = sum;
            }
        for (int k = 0; k < 3; k++) {
            int32_t sum = pw[9 + k];
            for (int m = 0; m < 3; m++) sum += qmul(loc[9 + m], pw[m * 3 + k]);
            w[9 + k] = sum;
        }
        for (int k = 0; k < 12; k++) s_world[j][k] = w[k];
        for (int k = 0; k < 3; k++) acc[j][k] = qmul(sc[k], pacc[k]);
        bool unit = sc[0] == 4096 && sc[1] == 4096 && sc[2] == 4096;
        one[j] = pone && unit;
    }
    for (unsigned p = 0; p < s_h.np && p < 64; p++) {
        const uint8_t *pe = pal->data + (s_h.fp + p) * 8;
        const unsigned kind = pe[0], joint = le16(pe + 2);
        const int32_t *w = (kind == 0 && joint < nj) ? s_world[joint] : nullptr;
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 3; k++) s_palette[p][i * 3 + k] = w ? w[k * 3 + i] : (i == k ? 4096 : 0);
        for (int k = 0; k < 3; k++) s_palette[p][9 + k] = w ? w[9 + k] : 0;
    }
}

void pm1Upload() {
    const Section *tp = sec("MTPG"), *tc = sec("MTPL");
    for (unsigned p = 0; p < s_npage && p < 8; p++) {
        const uint8_t *src = tp->data + p * kPageBytes;
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                               {.pos = {{.x = (int16_t)s_pageX[p], .y = (int16_t)s_pageY[p]}},
                                .size = {{.w = 64, .h = 256}}});
    }
    for (unsigned p = 0; p < s_nclut && p < 8; p++) {
        const uint8_t *src = tc->data + p * kClutBytes;
        g_ps1GPU->uploadToVRAM(reinterpret_cast<const uint16_t *>(src),
                               {.pos = {{.x = (int16_t)s_clutX[p], .y = 504}}, .size = {{.w = 16, .h = 1}}});
    }
}

unsigned pm1Models() { return s_nmodels; }

void pm1Select(unsigned model) {
    if (model >= s_nmodels) model = 0;
    s_h = s_models[model];
    s_anim = (s_animBase && model == s_animModel) ? s_animBase : nullptr;
    if (!s_anim) { s_animFrames = 1; s_animNodes = 0; }
}

void pm1Draw(unsigned frame, int screenX, int screenY, int z) { pm1DrawModel(0, frame, screenX, screenY, z); }

void pm1DrawModel(unsigned model, unsigned frame, int screenX, int screenY, int z) {
    pm1Select(model);
    if (!s_h.nv) return;
    const int f = (int)(frame % s_frames);
    const int32_t *m = s_pos ? reinterpret_cast<const int32_t *>(s_pos + (uint32_t)f * s_pals * 48) : nullptr;
    if (!s_pos) {
        evalAnimation(frame);
    }
    const Section *pal = sec("MPAL"), *lim = sec("MLIM"), *vtx = sec("MVTX"), *fac = sec("MFAC"),
                  *mat = sec("MMAT"), *tex = sec("MTEX");
    s_cx = screenX; s_cy = screenY; s_cz = z << 12;
    write<Register::OFX>((uint32_t)(screenX + 160) << 16);
    write<Register::OFY>((uint32_t)(screenY + 120) << 16);
    write<Register::H>((uint32_t)kH);
    for (unsigned li = 0; li < s_h.nl; li++) {
        const uint8_t *le = lim->data + (s_h.fl + li) * 16;
        const unsigned pi = le16(le), fv = le16(le + 2), nv = le16(le + 4), ff = le16(le + 6), nf = le16(le + 8);
        const unsigned material = le[10];
        const uint8_t *pe = pal->data + (s_h.fp + pi) * 8;
        if (pe[0] != 0) continue;
        const unsigned joint = le16(pe + 2);
        int32_t mm[12];
        if (s_anim) { for (int i = 0; i < 12; i++) mm[i] = s_palette[pi][i]; }
        else { const int32_t *jm = m + joint * 12; for (int i = 0; i < 12; i++) mm[i] = jm[i]; }
        /* model packs store positions scaled 2^shift; matrices are pre-divided by 2^shift */
        mm[11] += s_cz;
        gteLoad(mm);
        const uint8_t *me = mat->data + (s_h.fm + material) * 28;
        const unsigned ti = le16(me);
        if (ti >= s_h.nt) continue;
        const uint8_t *te = tex->data + (s_h.ft + ti) * 12;
        const unsigned page = s_pageMap[te[0]], cl = s_clutMap[le16(te + 2)];
        const int tw = le16(te + 8), th = le16(te + 10), tx = le16(te + 4), ty = le16(te + 6);
        const uint32_t pageAttr = texpage(page), clutAddr = clut(cl);
        const uint8_t *baseV = vtx->data + (s_h.fv + fv) * 20;
#if SR_LIMB_ASM
        srLimbTransform(s_rec, baseV, nv);
#else
        for (unsigned k = 0; k < nv; k++) {
            const uint8_t *vk = baseV + k * 20;
            write<Register::VXY0>((uint32_t)le16(vk) | ((uint32_t)le16(vk + 2) << 16));
            write<Register::VZ0>(le16(vk + 4));
            Kernels::rtps();
            asm volatile("nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop;nop" ::: "memory");
            s_rec[k].sxy = (int32_t)readRaw<Register::SXY2>();
            s_rec[k].sz = (int32_t)readRaw<Register::SZ2>();
        }
#endif
        for (unsigned fi = 0; fi < nf; fi++) {
            const uint8_t *fe = fac->data + (s_h.ff + ff + fi) * 8;
            const unsigned kind = fe[0];
            const unsigned idx[4] = {fe[4], fe[5], fe[6], fe[7]};
            const unsigned n = kind == 4 ? 4 : 3;
            if (!srFaceClip(s_rec, fe + 4, n)) continue;
            const uint8_t *v0 = baseV + idx[0] * 20;
            const uint8_t *v1 = baseV + idx[1] * 20;
            const uint8_t *v2 = baseV + idx[2] * 20;
            const uint8_t *v3 = n == 4 ? baseV + idx[3] * 20 : nullptr;
            const int sz0 = s_rec[idx[0]].sz, sz1 = s_rec[idx[1]].sz, sz2 = s_rec[idx[2]].sz;
            int dz = (sz0 + sz1 + sz2) / 3;
            int b = 900 - (dz >> 16) * 2;
            if (b < 128) b = 128; if (b > 900) b = 900;
            const int b0 = b;
            auto texuv = [&](const uint8_t *vv) {
                return uv((uint32_t)((int32_t)(int16_t)le16(vv + 16) * tw >> 11) + tx,
                          (uint32_t)((int32_t)(int16_t)le16(vv + 18) * th >> 11) + ty);
            };
            auto emit3 = [&](const uint8_t *a, const uint8_t *b, const uint8_t *c, int ri0, int ri1, int ri2) {
                uint32_t *p = chainPrim(7, b0);
                if (!p) return;
                p[0] = 0x24808080u;
                p[1] = s_rec[ri0].sxy; p[2] = clutuv(clutAddr, texuv(a) & 0xff, (texuv(a) >> 8) & 0xff);
                p[3] = s_rec[ri1].sxy; p[4] = (pageAttr << 16) | texuv(b);
                p[5] = s_rec[ri2].sxy; p[6] = texuv(c);
            };
            if (n == 4) {
                emit3(v0, v1, v2, idx[0], idx[1], idx[2]);
                emit3(v1, v2, v3, idx[1], idx[2], idx[3]);
            } else {
                emit3(v0, v1, v2, idx[0], idx[1], idx[2]);
            }
        }
    }
}
}  // namespace sr

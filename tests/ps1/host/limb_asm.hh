/* Runs the console's own ps1/render/limb_hot.S on a computer: a small MIPS I interpreter (only the instructions that file
 * uses) over the assembled code, with the stand-in GTE. Its packets go to gpu.hh's list, so both drawing paths compare.
 * The program needs limb.bin (code at 0x80010000) and LIMB_TRANSFORM, LIMB_DRAW, LIMB_FACES, LIMB_MIXED (addresses). */
#pragma once
#include "gpu.hh"
#include "render/limb_hot.hh"
#include <psyqo/gte-registers.hh>

namespace mips {
static uint8_t ram[1 << 20], pad[1024];
static uint32_t r[32], lo;
static uint8_t (*reach)(const uint32_t *);   /* srLimbRun's matReach, called at 0x8000ffe0 */
static uint8_t *at(uint32_t a, unsigned n) {
    CHECK(a % n == 0, "address %08x not aligned to %u", a, n);
    if (a >= 0x1f800000u && a + n <= 0x1f800400u) return pad + (a - 0x1f800000u);
    const uint32_t p = a & 0x1fffffffu;
    CHECK((a >> 28 == 8 || a >> 28 == 0) && p >= 0x10000 && p + n <= sizeof ram, "access outside memory: %08x", a);
    return ram + p;
}
template <class T> static T rd(uint32_t a) { T v; memcpy(&v, at(a, sizeof(T)), sizeof(T)); return v; }
template <class T> static void wr(uint32_t a, T v) { memcpy(at(a, sizeof(T)), &v, sizeof(T)); }
static void run(uint32_t entry, uint32_t a0, uint32_t a1, uint32_t a2) {
    static bool loaded = false;
    if (!loaded) {
        FILE *f = fopen("limb.bin", "rb");
        CHECK(f && fread(ram + 0x10000, 1, 0x8000, f) > 0, "limb.bin");
        fclose(f);
        loaded = true;
    }
    int32_t *cop = psyqo::GTE::g_gte;
    r[4] = a0; r[5] = a1; r[6] = a2; r[29] = 0x800ff000u; r[31] = 0x8000fff0u;
    uint32_t pc = entry, next = pc + 4;
    for (long n = 0; pc != 0x8000fff0u; n++) {
        if (pc == 0x8000ffe0u) {
            r[2] = reach(reinterpret_cast<const uint32_t *>(at(r[4], 4)));
            pc = r[31]; next = pc + 4;
        }
        CHECK(n < 5000000, "the assembly does not end");
        const uint32_t i = rd<uint32_t>(pc), op = i >> 26, s = i >> 21 & 31, t = i >> 16 & 31, d = i >> 11 & 31, sh = i >> 6 & 31;
        const int32_t im = (int16_t)i;
        const uint32_t ea = r[s] + im;
        pc = next; next = pc + 4;
        auto br = [&](bool c) { if (c) next = pc + (uint32_t)(im * 4); };
        switch (op) {
        case 0:
            switch (i & 63) {
            case 0: r[d] = r[t] << sh; break;
            case 2: r[d] = r[t] >> sh; break;
            case 3: r[d] = (uint32_t)((int32_t)r[t] >> sh); break;
            case 6: r[d] = r[t] >> (r[s] & 31); break;
            case 8: next = r[s]; break;
            case 9: { const uint32_t to = r[s]; r[d] = next; next = to; break; }
            case 18: r[d] = lo; break;
            case 24: lo = r[s] * r[t]; break;
            case 33: r[d] = r[s] + r[t]; break;
            case 35: r[d] = r[s] - r[t]; break;
            case 36: r[d] = r[s] & r[t]; break;
            case 37: r[d] = r[s] | r[t]; break;
            case 38: r[d] = r[s] ^ r[t]; break;
            case 42: r[d] = (int32_t)r[s] < (int32_t)r[t]; break;
            case 43: r[d] = r[s] < r[t]; break;
            default: CHECK(0, "instruction %08x at %08x", i, pc - 4);
            }
            break;
        case 1: CHECK(t < 2, "instruction %08x", i); br(((int32_t)r[s] < 0) == (t == 0)); break;
        case 3: r[31] = next; next = (pc & 0xf0000000u) | (i & 0x3ffffffu) << 2; break;
        case 4: br(r[s] == r[t]); break;
        case 5: br(r[s] != r[t]); break;
        case 6: br((int32_t)r[s] <= 0); break;
        case 7: br((int32_t)r[s] > 0); break;
        case 9: r[t] = r[s] + im; break;
        case 10: r[t] = (int32_t)r[s] < im; break;
        case 11: r[t] = r[s] < (uint32_t)im; break;
        case 12: r[t] = r[s] & (i & 0xffff); break;
        case 13: r[t] = r[s] | (i & 0xffff); break;
        case 14: r[t] = r[s] ^ (i & 0xffff); break;
        case 15: r[t] = i << 16; break;
        case 33: r[t] = (uint32_t)(int32_t)rd<int16_t>(ea); break;
        case 35: r[t] = rd<uint32_t>(ea); break;
        case 36: r[t] = rd<uint8_t>(ea); break;
        case 37: r[t] = rd<uint16_t>(ea); break;
        case 40: wr<uint8_t>(ea, (uint8_t)r[t]); break;
        case 41: wr<uint16_t>(ea, (uint16_t)r[t]); break;
        case 43: wr<uint32_t>(ea, r[t]); break;
        case 50: cop[t] = rd<int32_t>(ea); break;
        case 58: wr<uint32_t>(ea, (uint32_t)cop[t]); break;
        case 18:
            if (i & 1u << 25) {
                switch (i & 63) {
                case 1: psyqo::GTE::Kernels::rtps(); break;
                case 0x30: psyqo::GTE::Kernels::rtpt(); break;
                case 6: psyqo::GTE::Kernels::nclip(); break;
                case 0x12: CHECK((i & 0x1ffffff) == 0x480012u, "GTE command %08x", i); psyqo::GTE::Kernels::rtv0tr(); break;
                default: CHECK(0, "GTE command %08x", i);
                }
            } else if (s == 0) r[t] = (uint32_t)cop[d];
            else if (s == 4) cop[d] = (int32_t)r[t];
            else if (s == 6) cop[32 + d] = (int32_t)r[t];
            else CHECK(0, "instruction %08x", i);
            break;
        default: CHECK(0, "instruction %08x at %08x", i, pc - 4);
        }
        r[0] = 0;
    }
}
}  // namespace mips

static uint32_t g_ot[1024];
namespace sr {
void chainFastBegin(ChainFast &cf) { cf = {nullptr, g_ot, 0, 40000, 0, 0}; }
void chainFastEnd(const ChainFast &) {}
}  // namespace sr

/* the packets of the list at 0x80050000 to gpu.hh's */
static void limbPackets(SrLimbDrawArgs *a) {
    using namespace mips;
    constexpr uint32_t A = 0x8003d000, O = 0x80040000, M = 0x80050000;
    const uint32_t end = M + rd<uint32_t>(A + 36) * 4;
    std::vector<int> bucket(1 << 18, -1);
    for (int z = 0; z < 1024; z++)
        for (uint32_t p = rd<uint32_t>(O + z * 4) & 0xffffff; p != 0xffffff; p = rd<uint32_t>(0x80000000u | p) & 0xffffff) bucket[p >> 2] = z;
    unsigned prims = 0, words = 0;
    for (uint32_t p = M; p < end; prims++) {
        const unsigned n = rd<uint32_t>(p) >> 24;
        CHECK(bucket[(p & 0xffffff) >> 2] >= 0, "packet not linked");
        uint32_t *o = sr::chainPrim(n, bucket[(p & 0xffffff) >> 2]);
        for (unsigned k = 0; k < n; k++) o[k] = rd<uint32_t>(p + 4 + k * 4);
        words += n;
        p += 4 + n * 4;
    }
    CHECK(prims == rd<uint32_t>(A + 44) && words == rd<uint32_t>(A + 48), "packet count");
    a->prims += prims;
    a->words += words;
    a->left = rd<uint32_t>(A + 64);
    for (unsigned k = 0; k < sizeof(a->list); k++) a->list[k] = rd<uint8_t>(A + 76 + k);
}
static void limbCall(uint32_t entry, SrLimbDrawArgs *a, const uint32_t *pal, uint32_t *last) {
    using namespace mips;
    constexpr uint32_t V = 0x80020000, F = 0x80030000, P = 0x8003c000, A = 0x8003d000, L = 0x8003d100, O = 0x80040000, M = 0x80050000;
    if (a->verts) memcpy(ram + 0x20000, a->verts, a->nv * 12);
    memcpy(ram + 0x30000, a->faces, a->nf * 8);
    if (pal) memcpy(ram + 0x3c000, pal, 64 * 32);
    if (last) wr<uint32_t>(L, *last);
    for (int z = 0; z < 1024; z++) wr<uint32_t>(O + z * 4, 0xffffff);
    const uint32_t w[17] = {V, F, a->nv, a->nf, a->pageHi, a->clutHi, a->cullMode, M, O + (uint32_t)((a->ot - g_ot) * 4), 0,
                            a->cap, 0, 0, a->zShift, a->tintRgb, a->near, 0};
    for (int k = 0; k < 17; k++) wr<uint32_t>(A + k * 4, w[k]);
    wr<uint32_t>(A + 68, a->window); wr<uint32_t>(A + 72, a->uv);
    run(entry, A, P, L);
    if (last) *last = rd<uint32_t>(L);
    limbPackets(a);
}

extern "C" {
void srLimbTransform(SrLimbRec *out, const void *verts, unsigned n) {
    memcpy(mips::ram + 0x20000, verts, n * 12);
    mips::run(LIMB_TRANSFORM, 0x80030000, 0x80020000, n);
    memcpy(out, mips::ram + 0x30000, n * 8);
}
void srLimbDraw(SrLimbDrawArgs *a) { limbCall(LIMB_DRAW, a, nullptr, nullptr); }
void srLimbDrawWin(SrLimbDrawArgs *a) { limbCall(LIMB_WIN, a, nullptr, nullptr); }
void srLimbDrawMixed(SrLimbDrawArgs *a, const uint32_t *pal, uint32_t *last) { limbCall(LIMB_MIXED, a, pal, last); }
unsigned srLimbCodes(unsigned nv, uint8_t *code) {
    mips::run(LIMB_CODES, nv, 0x80020000, 0);
    memcpy(code, mips::ram + 0x20000, nv);
    return mips::r[2];
}
void srLimbRun(SrLimbRun *q) {
    using namespace mips;
    constexpr uint32_t P = 0x8003c000, A = 0x8003d000, R = 0x8003d200, W = 0x8003e000, X = 0x8003e100, C = 0x8003e200, O = 0x80040000, M = 0x80050000,
                       L = 0x80070000, B = 0x80078000, V = 0x80080000, F = 0x800c0000;
    const unsigned n = (unsigned)(q->end - q->le) / 16;
    unsigned nv = 0, nf = 0;
    for (unsigned i = 0; i < n; i++) {
        uint16_t w[5];
        memcpy(w, q->le + i * 16, 10);
        if (w[1] + w[2] > (int)nv) nv = w[1] + w[2];
        if (w[3] + w[4] > (int)nf) nf = w[3] + w[4];
    }
    CHECK(q->np <= 64 && q->nm <= 256 && n <= 2048 && nv * 12 <= 0x40000 && nf * 8 <= 0x30000, "a model larger than the test's memory");
    memcpy(at(L, 4), q->le, n * 16); memcpy(at(B, 4), q->ball, n * 8);
    memcpy(at(V, 4), q->verts, nv * 12); memcpy(at(F, 4), q->faces, nf * 8);
    memcpy(at(P, 4), q->gtePal, q->np * 32); memcpy(at(W, 4), q->reach, 64);
    if (q->vis) memcpy(at(X, 4), q->vis, 64);
    memcpy(at(C, 4), q->looks, q->nm * 12);
    memcpy(at(C + 0x1000, 4), q->moves, 64);
    SrLimbDrawArgs *a = q->da;
    for (int z = 0; z < 1024; z++) wr<uint32_t>(O + z * 4, 0xffffff);
    const uint32_t w[17] = {0, 0, 0, 0, 0, 0, 0, M, O + (uint32_t)((a->ot - g_ot) * 4), 0, a->cap, 0, 0, a->zShift, a->tintRgb, 0, 0};
    for (int k = 0; k < 17; k++) wr<uint32_t>(A + k * 4, w[k]);
    const uint32_t v[26] = {L, L + n * 16, B, P, W, q->vis ? X : 0, q->lastPi, C, A, V, F, q->np, (uint32_t)q->camH, (uint32_t)q->ofx, (uint32_t)q->sideX,
                            (uint32_t)q->ofy, (uint32_t)q->sideY, (uint32_t)q->planeL, (uint32_t)q->planeR, (uint32_t)q->planeU, (uint32_t)q->planeD,
                            0, 0x8000ffe0u, q->nm, LIMB_WIN, C + 0x1000};
    for (int k = 0; k < 26; k++) wr<uint32_t>(R + k * 4, v[k]);
    reach = q->matReach;
    run(LIMB_RUN, R, 0, 0);
    memcpy(q->reach, at(W, 4), 64);
    q->ball += rd<uint32_t>(R + 8) - B;
    q->le += rd<uint32_t>(R) - L;
    q->lastPi = rd<uint32_t>(R + 24);
    q->split = rd<uint32_t>(R + 84);
    if (q->split) { /* the limb just drawn, for nearFaces: its own points and faces */
        uint16_t e[5];
        memcpy(e, q->le - 16, 10);
        a->verts = q->verts + e[1] * 12; a->faces = q->faces + e[3] * 8;
        a->nv = e[2]; a->nf = e[4];
        a->pageHi = rd<uint32_t>(A + 16); a->clutHi = rd<uint32_t>(A + 20); a->cullMode = rd<uint32_t>(A + 24);
        a->tintRgb = rd<uint32_t>(A + 56); a->near = rd<uint32_t>(A + 60);
        a->window = rd<uint32_t>(A + 68); a->uv = rd<uint32_t>(A + 72);
    }
    limbPackets(a);
}
void srLimbFaces(SrLimbDrawArgs *a) { a->nv = 0; limbCall(LIMB_FACES, a, nullptr, nullptr); }
}

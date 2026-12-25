/* a small GTE for the renderer tests on a computer: rotation, translation, H, OFX, OFY, RTPS / RTPT, NCLIP, two forms of MVMVA (psx-spx).
 * Data registers 0..31, control registers 32..63. */
#pragma once
#include <stdint.h>
namespace psyqo::GTE {
enum class Safety { Safe, Unsafe };
using enum Safety;
enum class Register {
    VXY0 = 0, VZ0 = 1, VXY1 = 2, VZ1 = 3, IR1 = 9, SXY0 = 12, SXY1 = 13, SXY2 = 14, SZ0 = 16, SZ3 = 19, MAC0 = 24, MAC1, MAC2, MAC3,
    R11R12 = 32, R13R21, R22R23, R31R32, R33, TRX, TRY, TRZ, L11L12, L13L21, OFX = 56, OFY, H, ZSF3 = 61, ZSF4
};
inline int32_t g_gte[64];
template <Register R, Safety S = Safe> void write(uint32_t v) { g_gte[(int)R] = (int32_t)v; }
template <Register R, Safety S = Safe> uint32_t readRaw() { return (uint32_t)g_gte[(int)R]; }
namespace Kernels {
inline long g_points; /* points transformed */
inline void rtp(int v) {
    g_points++;
    const int32_t *g = g_gte, *c = g_gte + 32;
    auto lo = [](int32_t x) { return (int64_t)(int16_t)x; };
    auto hi = [](int32_t x) { return (int64_t)(int16_t)(x >> 16); };
    auto lim = [](int64_t x, int64_t a, int64_t b) { return x < a ? a : x > b ? b : x; };
    const int64_t x = lo(g[v * 2]), y = hi(g[v * 2]), z = lo(g[v * 2 + 1]);
    const int64_t m1 = ((int64_t)c[5] * 4096 + lo(c[0]) * x + hi(c[0]) * y + lo(c[1]) * z) >> 12;
    const int64_t m2 = ((int64_t)c[6] * 4096 + hi(c[1]) * x + lo(c[2]) * y + hi(c[2]) * z) >> 12;
    const int64_t m3 = ((int64_t)c[7] * 4096 + lo(c[3]) * x + hi(c[3]) * y + lo(c[4]) * z) >> 12;
    const int64_t sz = lim(m3, 0, 65535), h = (uint16_t)c[26];
    const int64_t q = h < sz * 2 ? lim((h * 0x20000 / sz + 1) / 2, 0, 0x1ffff) : 0x1ffff;
    const int64_t sx = lim((q * lim(m1, -32768, 32767) + c[24]) >> 16, -1024, 1023);
    const int64_t sy = lim((q * lim(m2, -32768, 32767) + c[25]) >> 16, -1024, 1023);
    g_gte[12] = g_gte[13]; g_gte[13] = g_gte[14];
    g_gte[14] = (int32_t)((uint32_t)(uint16_t)sx | (uint32_t)(uint16_t)sy << 16);
    g_gte[16] = g_gte[17]; g_gte[17] = g_gte[18]; g_gte[18] = g_gte[19];
    g_gte[19] = (int32_t)sz;
    g_gte[25] = (int32_t)m1; g_gte[26] = (int32_t)m2; g_gte[27] = (int32_t)m3;
}
inline void rtps() { rtp(0); }
inline void rtpt() { rtp(0); rtp(1); rtp(2); }
inline void nclip() {
    auto x = [](int i) { return (int64_t)(int16_t)g_gte[12 + i]; };
    auto y = [](int i) { return (int64_t)(g_gte[12 + i] >> 16); };
    g_gte[24] = (int32_t)(x(0) * y(1) + x(1) * y(2) + x(2) * y(0) - x(0) * y(2) - x(1) * y(0) - x(2) * y(1));
}
enum class MX { RT, LL }; enum class MV { V0, V1 }; enum class TV { TR, Zero }; enum class SF { Unshifted, Shifted }; enum class LM { Unlimited, Limited };
/* MVMVA: the matrix times V0 / V1 plus the translation, to MAC1..3 (only MAC1 and IR1 from the light matrix: its first row) */
template <MX M, MV V, TV T, SF F, LM L> void mvmva() {
    static_assert(F == SF::Shifted);
    const int32_t *v = g_gte + ((int)V * 2), *c = g_gte + (M == MX::RT ? 32 : 40);
    const int64_t x = (int16_t)v[0], y = v[0] >> 16, z = (int16_t)v[1];
    const int64_t m[9] = {(int16_t)c[0], c[0] >> 16, (int16_t)c[1], c[1] >> 16, (int16_t)c[2], c[2] >> 16, (int16_t)c[3], c[3] >> 16, (int16_t)c[4]};
    for (int r = 0; r < (M == MX::RT ? 3 : 1); r++) {
        const int64_t t = T == TV::TR ? (int64_t)g_gte[32 + 5 + r] * 4096 : 0;
        g_gte[25 + r] = (int32_t)((t + m[r * 3] * x + m[r * 3 + 1] * y + m[r * 3 + 2] * z) >> 12);
        const int32_t lo = L == LM::Limited ? 0 : -32768, i = g_gte[25 + r];
        g_gte[9 + r] = i < lo ? lo : i > 32767 ? 32767 : i;
    }
}
inline void rtv0tr() { mvmva<MX::RT, MV::V0, TV::TR, SF::Shifted, LM::Unlimited>(); }
}  // namespace Kernels
}  // namespace psyqo::GTE

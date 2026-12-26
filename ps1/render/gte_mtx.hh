/*
 * P13: products of the game's fx32 (Q12) matrices on the GTE, equal to the last bit to the C code's
 * (int32_t)((a0 * b0 + a1 * b3 + a2 * b6) >> 12) with 64-bit sums. Row vectors: out = v * M, M three rows of three.
 * The rotation registers are overwritten: load yours again afterwards.
 */
#pragma once
#include <stdint.h>

namespace sr {

/* plain instructions: psyqo's templates stay calls in the units compiled for size */
#define SR_GTE_INLINE inline __attribute__((always_inline))

SR_GTE_INLINE bool gteFits9(const int32_t *m) {
    return (((uint32_t)m[0] + 0x8000u) | ((uint32_t)m[1] + 0x8000u) | ((uint32_t)m[2] + 0x8000u) |
            ((uint32_t)m[3] + 0x8000u) | ((uint32_t)m[4] + 0x8000u) | ((uint32_t)m[5] + 0x8000u) |
            ((uint32_t)m[6] + 0x8000u) | ((uint32_t)m[7] + 0x8000u) | ((uint32_t)m[8] + 0x8000u)) < 0x10000u;
}
/* M's columns as the GTE's rows; its elements fit 16 bits */
SR_GTE_INLINE void gteLoadM(const int32_t *m) {
    const uint32_t a = (uint32_t)(uint16_t)m[0] | (uint32_t)m[3] << 16, b = (uint32_t)(uint16_t)m[6] | (uint32_t)m[1] << 16,
                   c = (uint32_t)(uint16_t)m[4] | (uint32_t)m[7] << 16, d = (uint32_t)(uint16_t)m[2] | (uint32_t)m[5] << 16,
                   e = (uint32_t)(uint16_t)m[8];
    asm volatile("ctc2 %0, $0\n\tctc2 %1, $1\n\tctc2 %2, $2\n\tctc2 %3, $3\n\tctc2 %4, $4\n\tnop\n\tnop"
                 : : "r"(a), "r"(b), "r"(c), "r"(d), "r"(e));
}
/* MVMVA rotation * V0, no translation, >> 12 or not; the results are MAC1..3 */
#define SR_GTE_MV(op, xy, z, x, y, w)                                                                        \
    asm volatile("mtc2 %3, $0\n\tmtc2 %4, $1\n\tnop\n\tnop\n\tcop2 " op                                    \
                 "\n\tmfc2 %0, $25\n\tmfc2 %1, $26\n\tmfc2 %2, $27\n\tnop"                                 \
                 : "=&r"(x), "=&r"(y), "=&r"(w) : "r"(xy), "r"(z))
#define SR_MVMVA12 "0x0486012"
#define SR_MVMVA0 "0x0406012"
/* v: 16-bit elements */
SR_GTE_INLINE void gteRow(const int32_t *v, int32_t *o) {
    const uint32_t xy = (uint32_t)(uint16_t)v[0] | (uint32_t)v[1] << 16;
    int32_t a, b, c;
    SR_GTE_MV(SR_MVMVA12, xy, v[2], a, b, c);
    o[0] = a; o[1] = b; o[2] = c;
}
/* v: up to 30 bits, as v = h * 2^15 + l: (l M + h M 2^15) >> 12 = (l M >> 12) + (h M << 3) */
inline __attribute__((optimize("O2"))) void gteVec(const int32_t *v, int32_t *o) {
    const int32_t v0 = v[0], v1 = v[1], v2 = v[2];
    int32_t a, b, c, d, e, f;
    if ((((uint32_t)v0 + 0x8000u) | ((uint32_t)v1 + 0x8000u) | ((uint32_t)v2 + 0x8000u)) < 0x10000u) {
        const uint32_t xy = (uint32_t)(uint16_t)v0 | (uint32_t)v1 << 16;
        SR_GTE_MV(SR_MVMVA12, xy, v2, a, b, c);
        o[0] = a; o[1] = b; o[2] = c;
        return;
    }
    const uint32_t hi = (uint32_t)(v0 >> 15 & 0xffff) | (uint32_t)(v1 >> 15) << 16,
                   lo = (uint32_t)(v0 & 0x7fff) | (uint32_t)(v1 & 0x7fff) << 16;
    SR_GTE_MV(SR_MVMVA0, hi, v2 >> 15, a, b, c);
    SR_GTE_MV(SR_MVMVA12, lo, v2 & 0x7fff, d, e, f);
    o[0] = (a << 3) + d;
    o[1] = (b << 3) + e;
    o[2] = (c << 3) + f;
}
/* out = a * b for the 3 x 3 part (out may be a or b) */
inline __attribute__((optimize("O2"))) void mtx33Mul(int32_t *out, const int32_t *a, const int32_t *b) {
    if (gteFits9(a) && gteFits9(b)) {
        gteLoadM(b);
        gteRow(a, out);
        gteRow(a + 3, out + 3);
        gteRow(a + 6, out + 6);
        return;
    }
    int32_t r[9];
    for (int i = 0; i < 3; i++)
        for (int c = 0; c < 3; c++)
            r[i * 3 + c] = (int32_t)(((int64_t)a[i * 3] * b[c] + (int64_t)a[i * 3 + 1] * b[3 + c] + (int64_t)a[i * 3 + 2] * b[6 + c]) >> 12);
    for (int i = 0; i < 9; i++) out[i] = r[i];
}
/* o = v * M's 3 x 3 part */
inline __attribute__((optimize("O2"))) void vecMul(int32_t *o, const int32_t *v, const int32_t *m) {
    const uint32_t lim = ((uint32_t)v[0] + 0x20000000u) | ((uint32_t)v[1] + 0x20000000u) | ((uint32_t)v[2] + 0x20000000u);
    if (lim < 0x40000000u && gteFits9(m)) {
        gteLoadM(m);
        gteVec(v, o);
        return;
    }
    int32_t r[3];
    for (int c = 0; c < 3; c++)
        r[c] = (int32_t)(((int64_t)v[0] * m[c] + (int64_t)v[1] * m[3 + c] + (int64_t)v[2] * m[6 + c]) >> 12);
    for (int c = 0; c < 3; c++) o[c] = r[c];
}

/* one matrix product, M loaded once: w = r * M (3 x 3), w[9..11] = t * M (no translation added) */
inline __attribute__((optimize("O2"))) void mtx43Mul(int32_t *w, const int32_t *r, const int32_t *t, const int32_t *m) {
    const uint32_t lim = ((uint32_t)t[0] + 0x20000000u) | ((uint32_t)t[1] + 0x20000000u) | ((uint32_t)t[2] + 0x20000000u);
    if (lim < 0x40000000u && gteFits9(r) && gteFits9(m)) {
        int32_t o[3];
        gteLoadM(m);
        gteVec(t, o);
        gteRow(r, w);
        gteRow(r + 3, w + 3);
        gteRow(r + 6, w + 6);
        w[9] = o[0]; w[10] = o[1]; w[11] = o[2];
        return;
    }
    int32_t o[3];
    vecMul(o, t, m);
    mtx33Mul(w, r, m);
    w[9] = o[0]; w[10] = o[1]; w[11] = o[2];
}

/* out[i] = the i-th of n matrices (twelve words each) * M, M's translation added: M is loaded once for all of them */
__attribute__((noinline, optimize("O2"), unused)) static void mtx43MulAll(int32_t (*out)[12], const void *mats, unsigned n, const int32_t *m) {
    typedef int32_t __attribute__((may_alias)) Word;
    const bool fits = gteFits9(m);
    if (fits) gteLoadM(m);
    int32_t *o = *out;
    for (const Word *a = static_cast<const Word *>(mats); n; n--, a += 12, o += 12) {
        const uint32_t lim = ((uint32_t)a[9] + 0x20000000u) | ((uint32_t)a[10] + 0x20000000u) | ((uint32_t)a[11] + 0x20000000u);
        if (fits && lim < 0x40000000u && gteFits9(a)) {
            gteVec(a + 9, o + 9);
            gteRow(a, o);
            gteRow(a + 3, o + 3);
            gteRow(a + 6, o + 6);
        } else {
            mtx43Mul(o, a, a + 9, m); /* it loads M, or leaves the registers alone */
            if (fits) gteLoadM(m);
        }
        o[9] += m[9]; o[10] += m[10]; o[11] += m[11];
    }
}

}  // namespace sr

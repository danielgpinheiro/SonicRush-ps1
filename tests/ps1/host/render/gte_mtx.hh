/* ps1/render/gte_mtx.hh without its MIPS assembly: "equal to the last bit to the C code's" 64-bit sums */
#pragma once
#include <stdint.h>
namespace sr {
inline void vecMul(int32_t *o, const int32_t *v, const int32_t *m) {
    int32_t r[3];
    for (int c = 0; c < 3; c++) r[c] = (int32_t)(((int64_t)v[0] * m[c] + (int64_t)v[1] * m[3 + c] + (int64_t)v[2] * m[6 + c]) >> 12);
    for (int c = 0; c < 3; c++) o[c] = r[c];
}
inline void mtx33Mul(int32_t *out, const int32_t *a, const int32_t *b) {
    int32_t r[9];
    for (int i = 0; i < 3; i++) vecMul(r + i * 3, a + i * 3, b);
    for (int i = 0; i < 9; i++) out[i] = r[i];
}
inline void mtx43Mul(int32_t *w, const int32_t *r, const int32_t *t, const int32_t *m) {
    int32_t o[3];
    vecMul(o, t, m);
    mtx33Mul(w, r, m);
    w[9] = o[0]; w[10] = o[1]; w[11] = o[2];
}
inline void mtx43MulAll(int32_t (*out)[12], const void *mats, unsigned n, const int32_t *m) {
    for (unsigned i = 0; i < n; i++) {
        int32_t a[12];
        __builtin_memcpy(a, (const char *)mats + i * 48, 48);
        mtx43Mul(out[i], a, a + 9, m);
        for (int k = 9; k < 12; k++) out[i][k] += m[k];
    }
}
}  // namespace sr

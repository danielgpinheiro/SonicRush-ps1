/* floor(sqrt(v)) of a 64-bit value on a 32-bit CPU (sp_math.c, SRUSH_PS1) */
#ifndef SP_ISQRT_H
#define SP_ISQRT_H
#include <stdint.h>
static inline uint32_t sp_isqrt32(uint32_t v) {
    uint32_t r = 0, bit = 1u << 30;
    while (bit > v)
        bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else
            r >>= 1;
        bit >>= 2;
    }
    return r;
}
static inline uint32_t sp_isqrt64(uint64_t v) {
    uint32_t hi = (uint32_t)(v >> 32);
    int s = 0;
    uint64_t r;
    if (hi == 0)
        return sp_isqrt32((uint32_t)v);
    while (hi) {   /* v >> s fits 32 bits, s even */
        hi >>= 2;
        s += 2;
    }
    r = (uint64_t)(sp_isqrt32((uint32_t)(v >> s)) + 1) << (s >> 1);   /* above the root */
    r = (r + v / r) >> 1;                                             /* still not below it, 2^-31 off */
    if (r > 0xffffffffu)
        r = 0xffffffffu;
    while (r * r > v)
        r--;
    return (uint32_t)r;
}
#endif

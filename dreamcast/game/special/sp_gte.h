/* PS1: sp_mult_run (sp_ps1.cpp) without the call, for the loops over the objects: as a routine of its own it pushed them
 * out of the instruction cache, for every object. The same numbers: v * m = (l m >> 12) + (h m << 3), v = h * 2^15 + l. */
#ifndef SP_GTE_H
#define SP_GTE_H
#include "sp_internal.h"
extern const MtxFx43 *g_sp_run;   /* the run's matrix in the GTE */
#define SP_GTE_MV(op, xy, z, x, y, w)                                                                        \
    __asm__ volatile("mtc2 %3, $0\n\tmtc2 %4, $1\n\tnop\n\tnop\n\tcop2 " op                                 \
                     "\n\tmfc2 %0, $25\n\tmfc2 %1, $26\n\tmfc2 %2, $27\n\tnop"                              \
                     : "=&r"(x), "=&r"(y), "=&r"(w) : "r"(xy), "r"(z))
static inline __attribute__((always_inline)) void sp_mult_run_in(const VecFx32 *v, const MtxFx43 *m, VecFx32 *d) {
    const s32 x = v->x, y = v->y, z = v->z;
    s32 a, b, c, e, f, g;
    if (m != g_sp_run || (((u32)x + 0x20000000u) | ((u32)y + 0x20000000u) | ((u32)z + 0x20000000u)) >= 0x40000000u) {
        sp_mult_run(v, m, d);
        return;
    }
    SP_GTE_MV("0x0406012", (u32)(x >> 15 & 0xffff) | (u32)(y >> 15) << 16, z >> 15, a, b, c);
    SP_GTE_MV("0x0486012", (u32)(x & 0x7fff) | (u32)(y & 0x7fff) << 16, z & 0x7fff, e, f, g);
    d->x = (a << 3) + e + m->m[9];
    d->y = (b << 3) + f + m->m[10];
    d->z = (c << 3) + g + m->m[11];
}
#endif

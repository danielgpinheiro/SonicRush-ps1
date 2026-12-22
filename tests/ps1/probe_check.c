/* dcp_probe_long against the reference query of level_format.h, at random places of real levels (test_probe.py). */
#include <stdio.h>
#include <stdlib.h>
#include "dcp_collision.h"
#include "dcp_player.h"
DcpWorld g_dcp_world;
static u32 s_r = 12345;
static u32 rnd(void) { s_r = s_r * 1103515245u + 12345u; return (s_r >> 8) & 0xffffff; }
int main(int argc, char **argv) {
    long n = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        rlvl_map_t m;
        if (!f) return 2;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        void *p = malloc((size_t)sz);
        rewind(f);
        if (fread(p, 1, (size_t)sz, f) != (size_t)sz || rlvl_bind(&m, p)) return 2;
        fclose(f);
        dcp_bind_map(&m);
        for (long k = 0; k < 400000; k++) {
            static const u32 kFlags[8] = {0, 1, 0x80, 0x81, 0x40, 0xc1, 0x20, 0x41};
            const s32 x = (s32)(rnd() % (u32)(m.right + 80)) - 40, y = (s32)(rnd() % (u32)(m.bottom + 80)) - 40;
            const u32 fl = kFlags[rnd() & 7], dir = rnd() & 3;
            u8 a0 = (u8)rnd(), b0 = (u8)rnd(), a1 = a0, b1 = b0;
            const s32 r0 = rlvl_probe_distance_long(&m, x, y, fl, dir, &a0, &b0), r1 = dcp_probe_long(x, y, fl, dir, &a1, &b1);
            n++;
            if (r0 != r1 || a0 != a1 || b0 != b1) {
                if (bad++ < 5) printf("%s (%d,%d) flags %x dir %u: %d %02x %02x, fast %d %02x %02x\n", argv[i], (int)x, (int)y,
                                      (unsigned)fl, (unsigned)dir, (int)r0, a0, b0, (int)r1, a1, b1);
            }
        }
        free(p);
    }
    printf("%ld probes, %ld differ\n", n, bad);
    return bad != 0;
}

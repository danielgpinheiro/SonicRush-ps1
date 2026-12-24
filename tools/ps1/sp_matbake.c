/* P13 (host tool of pack_special.py): the Special Stage material animations (.dcc colour, .dcp pattern, .dct texture
 * SRT) evaluated by the Dreamcast port's own model runtime (dcm_matanim_apply / dcm_matstate_uv) for every frame and
 * material, as text: "f m texture alpha diffuse a d e f" (the affine in Q12, u' = a*u + e, v' = d*v + f).
 *     sp_matbake MODEL.dcm SET...
 * pack_boss.py (REG-147) asks for one animation of one set, "ambient" and "is it bound" at the end of each line:
 *     sp_matbake -a INDEX MODEL.dcm SET */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "model/model.h"

/* model.c's stage camera reads the Dreamcast engine's view size: not used here */
float g_view_x = 0, g_view_y = 0, g_view_w = 640, g_view_h = 480, g_view_scale = 1;

static uint8_t *slurp(const char *p, uint32_t *n) {
    FILE *f = fopen(p, "rb");
    uint8_t *b;
    long z;
    if (!f) { fprintf(stderr, "sp_matbake: %s missing\n", p); exit(1); }
    fseek(f, 0, SEEK_END);
    z = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)z + 32);
    if (fread(b, 1, (size_t)z, f) != (size_t)z) exit(1);
    fclose(f);
    *n = (uint32_t)z;
    return b;
}

int main(int argc, char **argv) {
    dcm_model_t mdl;
    dca_set_t set[4];
    uint32_t n;
    int k, f, m, nset, nf = 1, ai = -1;
    uint8_t *b;
    if (argc > 3 && !strcmp(argv[1], "-a")) {
        ai = atoi(argv[2]);
        argc -= 2;
        argv += 2;
    }
    nset = argc - 2;
    if (argc < 3 || nset > 4) return 2;
    b = slurp(argv[1], &n);
    if (dcm_model_load(&mdl, b, n, 0) != 0) return 1;
    for (k = 0; k < nset; k++) {
        b = slurp(argv[2 + k], &n);
        if (dca_set_load(&set[k], b, n) != 0) return 1;
        if (ai >= set[k].hdr->num_anims) return 1;
        if (set[k].anims[ai < 0 ? 0 : ai].num_frames > nf) nf = set[k].anims[ai < 0 ? 0 : ai].num_frames;
    }
    for (f = 0; f < nf; f++) {
        static dcm_matstate_t st[128];
        dcm_matstate_init(&mdl, st);
        for (k = 0; k < nset; k++) dcm_matanim_apply(&set[k], ai < 0 ? 0 : ai, f, &mdl, st);
        for (m = 0; m < (int)mdl.hdr->num_materials; m++) {
            float a = 1, d = 1, e = 0, g = 0;
            dcm_matstate_uv(&mdl, m, &st[m], &a, &d, &e, &g);
            printf("%d %d %d %d %u %ld %ld %ld %ld", f, m, st[m].texture == 0xffff ? -1 : st[m].texture, st[m].alpha,
                   (unsigned)st[m].diffuse, lrintf(a * 4096), lrintf(d * 4096), lrintf(e * 4096), lrintf(g * 4096));
            if (ai >= 0) printf(" %u %d", (unsigned)st[m].ambient, st[m].animated);
            putchar('\n');
        }
    }
    return 0;
}

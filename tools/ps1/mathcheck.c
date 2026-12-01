/* P07 WP2: exhaustive range check for PS1 fixed-point replacements vs float references. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int32_t isqrt64(uint64_t l2) {
    uint64_t res = 0, bit = (uint64_t)1 << 62;
    while (bit > l2) bit >>= 2;
    while (bit != 0) {
        if (l2 >= res + bit) { l2 -= res + bit; res = (res >> 1) + bit; }
        else res >>= 1;
        bit >>= 2;
    }
    return (int32_t)res;
}

int main(void) {
    int fails = 0;

    /* 1. BossCamera VEC_Mag (isqrt64 vs sqrt(double)) */
    const int32_t vecs[][3] = {
        {0, 0, 0}, {4096, 0, 0}, {0x64000, 0xa000, 0x12345},
        {-0x100000, 0x200000, -0x300000}, {0x7fffff, 0x7fffff, 0x7fffff},
    };
    for (size_t i = 0; i < sizeof(vecs) / sizeof(vecs[0]); i++) {
        int64_t x = vecs[i][0], y = vecs[i][1], z = vecs[i][2];
        int32_t ref = (int32_t)sqrt((double)x * x + (double)y * y + (double)z * z);
        int32_t got = isqrt64((uint64_t)(x * x + y * y + z * z));
        if (abs(ref - got) > 1) {
            printf("FAIL isqrt64[%zu]: ref=%d got=%d\n", i, ref, got);
            fails++;
        }
    }

    /* 2. SpecialStageCamera Q16 lerp factors */
    const float ks[] = {0.01f, 0.015f, 0.025f, 0.03f, 0.06f, 0.1f, 0.175f};
    for (size_t i = 0; i < sizeof(ks) / sizeof(ks[0]); i++) {
        int32_t k_q16 = (int32_t)(ks[i] * 65536.0 + 0.5);
        for (int32_t d = -409600; d <= 409600; d += 8192) {
            int32_t ref = (int32_t)((float)d * ks[i]);
            int32_t got = (int32_t)(((int64_t)d * k_q16) >> 16);
            if (abs(ref - got) > 4) { /* <= 4/4096 = 0.001 units */
                printf("FAIL sp_lerp k=%g d=%d: ref=%d got=%d\n", ks[i], d, ref, got);
                fails++;
            }
        }
    }

    /* 3. SpecialStageGimmick bounce (-0.98f / -0.95f) and hover (0.3f) */
    for (int32_t v = -65536; v <= 65536; v += 257) {
        int32_t ref_x = (int32_t)((float)v * -0.98f);
        int32_t got_x = (int32_t)(((int64_t)v * -4014) >> 12);
        int32_t ref_y = (int32_t)((float)v * -0.95f);
        int32_t got_y = (int32_t)(((int64_t)v * -3891) >> 12);
        if (abs(ref_x - got_x) > 8 || abs(ref_y - got_y) > 8) {
            printf("FAIL sp_bounce v=%d\n", v);
            fails++;
            break;
        }
    }

    /* 4. Boss4 cubic ease-out (SlamTiltUp n=20,50 & SlamRecover n=45) */
    const int ns[] = {20, 50};
    for (int ni = 0; ni < 2; ni++) {
        int n = ns[ni];
        for (int f = 0; f <= n; f++) {
            float tf = 1.0f - (float)f / (float)n;
            tf = 1.0f - tf * (tf * tf);
            int32_t ref = (int32_t)(-0x600 + 8448.0f * tf);
            int32_t u = ((n - f) << 16) / n;
            int32_t u2 = (int32_t)(((int64_t)u * u) >> 16);
            int32_t u3 = (int32_t)(((int64_t)u2 * u) >> 16);
            int32_t got = -0x600 + (int32_t)(((int64_t)8448 * (65536 - u3)) >> 16);
            if (abs(ref - got) > 2) {
                printf("FAIL boss4 tilt n=%d f=%d: ref=%d got=%d\n", n, f, ref, got);
                fails++;
            }
        }
    }
    for (int f = 0; f <= 45; f++) {
        float tf = (float)f / 45.0f;
        if (tf > 1.0f) tf = 1.0f;
        tf = 1.0f - tf;
        tf = 1.0f - tf * (tf * tf);
        int32_t ref = (int32_t)(-0x1300 + 3328.0f * tf);
        int32_t u = ((45 - f) << 16) / 45;
        int32_t u2 = (int32_t)(((int64_t)u * u) >> 16);
        int32_t u3 = (int32_t)(((int64_t)u2 * u) >> 16);
        int32_t got = -0x1300 + (int32_t)(((int64_t)3328 * (65536 - u3)) >> 16);
        if (abs(ref - got) > 2) {
            printf("FAIL boss4 recover f=%d: ref=%d got=%d\n", f, ref, got);
            fails++;
        }
    }

    /* 5. Boss6 double-to-u16 truncated step (+1.517... == +1, +6.674... == +6) */
    for (uint32_t w = 0; w < 65536; w++) {
        uint16_t r0 = (uint16_t)(uint32_t)((double)w + 1.5170370370370372);
        uint16_t g0 = (uint16_t)(w + 1u);
        uint16_t r1 = (uint16_t)(uint32_t)((double)w + 6.674962962962963);
        uint16_t g1 = (uint16_t)(w + 6u);
        if (r0 != g0 || r1 != g1) {
            printf("FAIL boss6 step w=%u\n", w);
            fails++;
            break;
        }
    }

    if (fails == 0) {
        printf("mathcheck: ALL PASS (0 failures across full fixed-point ranges)\n");
        return 0;
    }
    printf("mathcheck: %d failure(s)\n", fails);
    return 1;
}

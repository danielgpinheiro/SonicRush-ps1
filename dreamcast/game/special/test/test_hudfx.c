/* sp_hudfx.h against the float formulas of sp_hud.c, over every input the game can give them. */
#include <stdio.h>
#include <math.h>
#include "../sp_hudfx.h"
#include "../sp_isqrt.h"
static uint32_t s_r = 1;
static uint32_t rnd(void) { s_r ^= s_r << 13; s_r ^= s_r >> 17; s_r ^= s_r << 5; return s_r; }
static uint32_t slow64(uint64_t v) {
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1;
        bit >>= 2;
    }
    return (uint32_t)r;
}
static int bad, worst;
static void eq(const char *w, int a, int b, int in, int tol) {
    int d = a > b ? a - b : b - a;
    if (d > worst) worst = d;
    if (d > tol) { if (bad < 40) printf("FAIL %s(%d): int %d float %d\n", w, in, a, b); bad++; }
}
int main(void) {
    int n, k, i, near = 0, tot = 0;
    for (n = 1; n < 0x118; n++) eq("start", sp_hfx_start_speed(n), (int)(9216.0f * n / 280.0f), n, 0);
    for (n = 0; n <= 60; n++) eq("fail", sp_hfx_fail_speed(n), (int)(12288.0f * (1.0f - n / 60.0f)), n, 0);
    for (i = 32; i <= 224; i += 32) {
        float f2 = (0.0f - 512) / 225.0f;
        volatile float a = 34.133335f, c = -256.0f + i;
        for (k = 0; k < 14; k++) {
            eq("slide", sp_hfx_slide_x(i, k), (short)c, k, 0);
            c = c + a; a = a + f2;
        }
    }
    for (n = 6; n < 80; n++)
        for (k = 8193; k <= (n - 1) * 4096; k += 7) {
            volatile float v = (float)(k >> 12) + (float)(k & 4095) / 4096.0f;
            int a = sp_hfx_progress1(k, n), b = (int)(2048.0f * (v - 2.0f) / (float)(n - 5));
            tot++; near += a != b;
            eq("progress1", a, b, k, 1);
        }
    for (n = 0; n <= 400; n++) {
        volatile float f = n / 60.0f; float s;
        if (f > 1.0f) f = 1.0f;
        f = 1.0f - f;
        s = 120.0f - 70.0f * (1.0f - f * (f * f));
        if (s < 50.0f) s = 50.0f;
        for (k = -4096; k <= 4096; k += 3) {
            volatile float t = s * (k / 4096.0f);
            int a = sp_hfx_circle_pos(128, sp_hfx_circle_radius(n), k), b = (short)(0.5f + (128.0f + t));
            tot++; near += a != b;
            eq("circle", a, b, n, 1);
        }
    }
    for (n = 0; n <= 20; n++) eq("pop", sp_hfx_pop(n), (int)(1228.8f * n / 20.0f), n, 0);
    for (n = 0; n < 10; n++) eq("blend in", sp_hfx_blend(n), (int)(4.0f * (n / 10.0f)), n, 0);
    for (n = 0; n < 14; n++) { float f = 1.0f - n / 10.0f; if (f < 0) f = 0; eq("blend out", sp_hfx_blend_out(n), (int)(4.0f * f), n, 0); }
    for (n = 1; n < 8; n++) { float f = n / 7.0f; if (f > 1) f = 1; f = 1.0f - f; eq("rating in", sp_hfx_rating_in(n), (short)(148.0f + 256.0f * (f * (f * f))), n, 0); }
    for (n = 0; n < 5; n++) { float f = n / 5.0f; f = 1.0f - f; eq("rating out", sp_hfx_rating_out(n), (short)(138.0f - 256.0f * (f * (f * f))), n, 0); }
    for (n = 0; n < 6000000; n++) {
        uint64_t v = ((uint64_t)(uint32_t)rnd() << 32 | rnd()) >> (rnd() & 63);
        uint64_t q = v >> 32;
        if (n % 3 == 0) v = q * q; else if (n % 3 == 1) v = q * q - (q != 0);
        if (sp_isqrt64(v) != slow64(v)) { if (bad++ < 40) printf("FAIL sqrt %llu\n", (unsigned long long)v); }
    }
    printf("hudfx: %d failures, positions one pixel apart %d of %d\n", bad, near, tot);
    return bad != 0;
}

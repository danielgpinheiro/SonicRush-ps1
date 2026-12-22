/*
 * sp_hudfx.h - the HUD's float formulas (sp_hud.c) in integers, for the PlayStation build (SRUSH_PS1): the CPU has no
 * FPU. Every function is the whole formula of its call site; test/test_hudfx.c compares each with the float code over
 * its whole input range.
 */
#ifndef SP_HUDFX_H
#define SP_HUDFX_H
#include <stdint.h>

/* 9216.0f * n / 280.0f, n 1..279 */
static inline int32_t sp_hfx_start_speed(int32_t n) { return 9216 * n / 280; }
/* 12288.0f * (1.0f - n / 60.0f), n 0..60: the float product falls one short where 1 - n/60 rounds down */
static inline int32_t sp_hfx_fail_speed(int32_t n) {
    /* bit n: the float result is one less than 12288 * (60 - n) / 60 */
    static const uint32_t low[2] = {0x00100000u, 0x00800100u};
    return 12288 * (60 - n) / 60 - (int32_t)((low[n >> 5] >> (n & 31)) & 1u);
}
/* the emerald slide: x after k steps from c0 = target - 256, speed 34.133335f falling 512 / 225 a step */
static inline int32_t sp_hfx_slide_x(int32_t target, int32_t k) {
    return ((target - 256) * 225 + 7680 * k - 256 * k * (k - 1)) / 225;
}
/* course progress: v = segments + distance / segment length in Q12; n = first half, total = second half's end */
static inline int32_t sp_hfx_progress1(int32_t vq12, int32_t n) { return (vq12 - 8192) / (2 * (n - 5)); }
static inline int32_t sp_hfx_progress2(int32_t vq12, int32_t n, int32_t total) {
    return (vq12 - (n + 3) * 4096) / (2 * (total - n - 6)) + 0x800;
}
/* the emerald circle's radius as a numerator over 216000: 120 - 70 * (1 - f^3), f = 1 - min(n / 60, 1) */
#define SP_HFX_RDEN 216000
static inline int32_t sp_hfx_circle_radius(int32_t n) {
    int32_t m = n >= 60 ? 0 : 60 - n;
    return 50 * SP_HFX_RDEN + 70 * m * m * m;
}
/* 50 * min(n / 60, 1) over the same denominator */
static inline int32_t sp_hfx_circle_radius_clear(int32_t n) { return 50 * (SP_HFX_RDEN / 60) * (n > 60 ? 60 : n); }
/* 0.5 + (centre + radius * c / 4096), c = +-4096 Q12 */
static inline int32_t sp_hfx_circle_pos(int32_t centre, int32_t radius, int32_t c) {
    const int64_t den = (int64_t)SP_HFX_RDEN * 8192;
    return (int32_t)(((int64_t)(2 * centre + 1) * (den / 2) + (int64_t)radius * c * 2) / den);
}
/* 1228.8f * (end - t) / 20.0f, end - t 0..20 */
static inline int32_t sp_hfx_pop(int32_t left) { return 6144 * left / 100; }
/* (u32)(4.0f * n / 10.0f), n 0..10 */
static inline int32_t sp_hfx_blend(int32_t n) { return n <= 0 ? 0 : n >= 10 ? 4 : 4 * n / 10; }
static inline int32_t sp_hfx_blend_out(int32_t n) { return sp_hfx_blend(10 - n); }
/* 148.0f + 256.0f * f^3, f = 1 - min(n / 7, 1) */
static inline int32_t sp_hfx_rating_in(int32_t n) {
    int32_t m = n >= 7 ? 0 : 7 - n;
    return (148 * 343 + 256 * m * m * m) / 343;
}
/* 138.0f - 256.0f * f^3, f = 1 - min(n / 5, 1) */
static inline int32_t sp_hfx_rating_out(int32_t n) {
    int32_t m = n >= 5 ? 0 : 5 - n;
    return (138 * 125 - 256 * m * m * m) / 125;
}
#endif

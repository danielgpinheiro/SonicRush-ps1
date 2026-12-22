/* 2D GPU helpers shared by the overlays that draw DS-composed screens (MENUS.OVL, CUTSCENE.OVL): blocking VRAM
 * uploads, DS / DC colours to PS1 CLUT words, and the OT primitives (flat rectangles, master-brightness overlays,
 * textured quads split at texture-page edges). Moved unchanged from mn_ps1.cpp (P15); each overlay gets its own copy.
 * Include once per translation unit, after <psyqo/hardware/gpu.hh> and gpu_chain.hh. */
#pragma once
#include <stdint.h>
#include <string.h>

#include <psyqo/hardware/gpu.hh>

#include "gpu_chain.hh"

namespace {

inline uint16_t dsBgr555ToPs1(uint16_t c, int idx) {
    if (idx == 0) return 0x0000;
    /* DS BGR555 == PS1 BGR555! Set STP (0x8000) so black (0,0,0) stays opaque AND semi-trans blends! */
    return (uint16_t)(0x8000u | (c & 0x7FFFu));
}

inline uint16_t dcArgb1555ToPs1(uint16_t c, int idx) {
    if (idx == 0 || (c & 0x8000u) == 0) return 0x0000;
    const uint16_t r = (c >> 10) & 31u;
    const uint16_t g = (c >> 5) & 31u;
    const uint16_t b = c & 31u;
    return (uint16_t)(0x8000u | r | (g << 5) | (b << 10));
}

void vramUploadSync(const uint16_t *src, int x, int y, int w, int h) {
    if (!src || w <= 0 || h <= 0) return;
    /* Wait for any in-flight deferred DMA2 OT chain, then stream directly via GP0(A0h) CPU->VRAM.
     * Avoids psyqo DMA2 ISR + pumpCallbacks() stalls so per-frame palette updates run in < 0.03 ms (60 fps)! */
    sr::chainWait();
    psyqo::Hardware::GPU::Ctrl = 0x04000000u; /* DMA off */
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0xA0000000u;
    psyqo::Hardware::GPU::Data = (uint32_t)(x & 0x3FF) | ((uint32_t)(y & 0x1FF) << 16);
    psyqo::Hardware::GPU::Data = (uint32_t)(w & 0xFFFF) | ((uint32_t)(h & 0xFFFF) << 16);
    const uint32_t totalHalfwords = (uint32_t)w * (uint32_t)h;
    const uint32_t words = totalHalfwords >> 1;
    if ((((uintptr_t)src) & 3u) == 0) {
        const uint32_t *p32 = reinterpret_cast<const uint32_t *>(src);
        for (uint32_t i = 0; i < words; i++) {
            while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
            psyqo::Hardware::GPU::Data = p32[i];
        }
    } else {
        for (uint32_t i = 0; i < words; i++) {
            const uint32_t v = (uint32_t)src[i * 2] | ((uint32_t)src[i * 2 + 1] << 16);
            while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
            psyqo::Hardware::GPU::Data = v;
        }
    }
    if (totalHalfwords & 1u) {
        while ((psyqo::Hardware::GPU::Ctrl & (1u << 28)) == 0) {}
        psyqo::Hardware::GPU::Data = (uint32_t)src[totalHalfwords - 1u];
    }
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {}
    psyqo::Hardware::GPU::Data = 0x01000000u; /* GP0(01h): flush texture cache */
    psyqo::Hardware::GPU::Ctrl = 0x04000001u; /* Restore FIFO polling mode */
}

inline uint32_t packXY(int x, int y) {
    if (x < -1024) x = -1024; else if (x > 1023) x = 1023;
    if (y < -1024) y = -1024; else if (y > 1023) y = 1023;
    return ((uint32_t)(uint16_t)(int16_t)x) | ((uint32_t)(uint16_t)(int16_t)y << 16);
}

inline uint32_t makeTPage(int vx, int vy, int bppCode, int abr) {
    /* bppCode: 0 = 4bpp, 1 = 8bpp; abr: 0 = 50/50, 1 = add, 2 = sub, 3 = add/4 */
    return (uint32_t)((vx >> 6) & 0xF) | (vy >= 256 ? (1u << 4) : 0u) |
           ((uint32_t)(abr & 3) << 5) | ((uint32_t)(bppCode & 3) << 7);
}

inline uint32_t makeClut(int cx, int cy) {
    return ((uint32_t)(cy & 0x1FF) << 6) | ((uint32_t)(cx >> 4) & 0x3F);
}

void emitFlatRect(int ot, int x0, int y0, int x1, int y1, uint32_t argb) {
    if (x1 <= x0 || y1 <= y0) return;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > 320) x1 = 320; if (y1 > 240) y1 = 240;
    if (x1 <= x0 || y1 <= y0) return;
    const uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    const uint32_t r = (argb >> 16) & 0xFFu;
    const uint32_t g = (argb >> 8) & 0xFFu;
    const uint32_t b = argb & 0xFFu;
    const uint32_t bgr = r | (g << 8) | (b << 16);
    const bool semi = (a < 248u);
    uint32_t *p = sr::chainPrim(semi ? 4 : 3, ot);
    if (!p) return;
    if (semi) {
        p[0] = 0xE1000000u; /* DR_TPAGE: ABR=0 (50% blend) */
        p[1] = 0x62000000u | bgr;
        p[2] = packXY(x0, y0);
        p[3] = packXY(x1 - x0, y1 - y0);
    } else {
        p[0] = 0x60000000u | bgr;
        p[1] = packXY(x0, y0);
        p[2] = packXY(x1 - x0, y1 - y0);
    }
}

void emitBrightnessOverlay(int ot, int x0, int y0, int x1, int y1, int bright) {
    if (bright == 0) return;
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > 320) x1 = 320; if (y1 > 240) y1 = 240;
    if (x1 <= x0 || y1 <= y0) return;
    int mag = bright < 0 ? -bright : bright;
    if (mag > 16) mag = 16;
    const uint32_t c = (uint32_t)((mag * 255 + 8) / 16);
    const uint32_t bgr = c | (c << 8) | (c << 16);
    const int abr = (bright < 0) ? 2 : 1; /* 2 = B - F (fade to black), 1 = B + F (fade to white) */
    uint32_t *p = sr::chainPrim(4, ot);
    if (!p) return;
    p[0] = 0xE1000000u | ((uint32_t)abr << 5);
    p[1] = 0x62000000u | bgr;
    p[2] = packXY(x0, y0);
    p[3] = packXY(x1 - x0, y1 - y0);
}

/* One axis of a textured quad cut into pieces a PS1 primitive can carry: a piece never crosses a texture page (1 << shift
 * texels), and a piece that would end on texel 256 (its edge does not fit 8 bits) gives its last texel to a piece of
 * its own (squeezing the span to 255 instead dropped a texel in the middle of it, RV-90). s, len: screen Q8; a0, a1: texels Q8 (a1 < a0 = flipped); base: texel of a = 0. */
struct QuadSpan { int16_t p0, p1; uint8_t t0, t1; uint8_t page; };
int splitQuadAxis(QuadSpan *out, int max, int32_t s, int32_t len, int32_t a0, int32_t a1, int base, int shift) {
    const bool flip = a1 < a0;
    const int32_t lo = flip ? a1 : a0, hi = flip ? a0 : a1, span = hi - lo;
    const int size = 1 << shift;
    int n = 0;
    for (int32_t cur = lo; cur < hi && n < max;) {
        const int page = (base + ((cur + 128) >> 8)) >> shift;
        const int org = (page << shift) - base; /* texel of the page's first one */
        int32_t end = (int32_t)(org + size) << 8;
        if (end > hi) end = hi;
        int t0 = ((cur + 128) >> 8) - org, t1 = ((end + 128) >> 8) - org;
        if (t1 > 255 && t0 < 255) {
            end = (int32_t)(org + 255) << 8;
            t1 = 255;
        }
        if (flip && t0 == 0 && t1 > 1) { /* the same at the other end: a flipped piece's edge would be texel -1 */
            end = (int32_t)(org + 1) << 8;
            t1 = 1;
        }
        if (end <= cur) break;
        const int32_t q0 = flip ? hi - end : cur - lo, q1 = flip ? hi - cur : end - lo;
        const int32_t d0 = q0 ? (int32_t)(((int64_t)q0 * len) / span) : 0;
        const int32_t d1 = q1 != span ? (int32_t)(((int64_t)q1 * len) / span) : len;
        if (t1 > 255) t1 = 255;
        if (flip) { /* the first pixel shows the last texel of the span, end - 1 */
            const int f0 = t1 > t0 ? t1 - 1 : t0, f1 = t0 > 0 ? t0 - 1 : 0;
            t0 = f0;
            t1 = f1;
        }
        QuadSpan &o = out[n];
        o.p0 = (int16_t)((s + d0 + 128) >> 8);
        o.p1 = (int16_t)((s + d1 + 128) >> 8);
        o.t0 = (uint8_t)t0;
        o.t1 = (uint8_t)t1;
        o.page = (uint8_t)page;
        if (o.p1 > o.p0) n++;
        cur = end;
    }
    return n;
}

/* A textured quad over any texels (u0..u1, v0..v1, Q8) of a VRAM rectangle at (vx, vy), cut at the texture pages
 * (128 columns for 8bpp, 256 for 4bpp; 256 rows). */
void emitTexturedQuad(int ot, int32_t sx0, int32_t sy0, int32_t sw, int32_t sh,
                      int32_t u0q, int32_t v0q, int32_t u1q, int32_t v1q,
                      uint16_t vx, uint16_t vy, bool is8bpp, uint32_t clutAttr, uint32_t argb,
                      uint32_t rgb = 0x808080u) { /* rgb: the GPU's texture colour (0x80 = 1.0 a channel) */
    if (sw <= 0 || sh <= 0) return;
    const uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    const uint32_t cmd = (a < 248u ? 0x2E000000u : 0x2C000000u) | (rgb & 0xFFFFFFu);
    QuadSpan us[8], vs[4];
    const int nv = splitQuadAxis(vs, 4, sy0, sh, v0q, v1q, vy, 8);
    const int nu = nv ? splitQuadAxis(us, 8, sx0, sw, u0q, u1q, (vx & 63) * (is8bpp ? 2 : 4), is8bpp ? 7 : 8) : 0;
    for (int j = 0; j < nv; j++) {
        const QuadSpan &v = vs[j];
        const uint32_t v0 = (uint32_t)v.t0 << 8, v1 = (uint32_t)v.t1 << 8;
        for (int i = 0; i < nu; i++) {
            const QuadSpan &u = us[i];
            const uint32_t tpage = makeTPage((vx & ~63) + u.page * 64, v.page << 8, is8bpp ? 1 : 0, 0);
            uint32_t *p = sr::chainPrim(9, ot);
            if (!p) return;
            p[0] = cmd;
            p[1] = packXY(u.p0, v.p0); p[2] = (clutAttr << 16) | v0 | u.t0;
            p[3] = packXY(u.p1, v.p0); p[4] = (tpage << 16) | v0 | u.t1;
            p[5] = packXY(u.p0, v.p1); p[6] = v1 | u.t0;
            p[7] = packXY(u.p1, v.p1); p[8] = v1 | u.t1;
        }
    }
}

}  // namespace

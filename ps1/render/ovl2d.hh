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

/* Emit a textured quad spanning arbitrary texel coords (u0..u1, v0..v1) in Q8 on a VRAM rect (vx, vy),
 * automatically splitting at PS1 TPage boundaries (128px for 8bpp, 256px for 4bpp) so UV never wraps! */
void emitTexturedQuad(int ot, int32_t sx0, int32_t sy0, int32_t sw, int32_t sh,
                      int32_t u0q, int32_t v0q, int32_t u1q, int32_t v1q,
                      uint16_t vx, uint16_t vy, bool is8bpp, uint32_t clutAttr, uint32_t argb,
                      uint32_t rgb = 0x808080u) { /* rgb: the GPU's texture colour (0x80 = 1.0 a channel) */
    if (sw <= 0 || sh <= 0) return;
    const uint32_t a = (argb >> 24) & 0xFFu;
    if (a == 0) return;
    const bool semi = (a < 248u);
    const uint32_t cmd = (semi ? 0x2E000000u : 0x2C000000u) | (rgb & 0xFFFFFFu);
    const int bppCode = is8bpp ? 1 : 0;
    const int pagePx = is8bpp ? 128 : 256;
    const int basePageX = vx & ~63;
    const int uBasePx = (vx & 63) * (is8bpp ? 2 : 4);
    const int vBasePx = vy & 255;

    /* Handle HFLIP (u0 > u1) and VFLIP (v0 > v1) cleanly by tracking direction. */
    const bool hflip = (u1q < u0q);
    const int32_t uMinQ = hflip ? u1q : u0q;
    const int32_t uMaxQ = hflip ? u0q : u1q;
    const int32_t uSpanQ = uMaxQ - uMinQ;
    if (uSpanQ <= 0) return;

    int32_t curUQ = uMinQ;
    while (curUQ < uMaxQ) {
        const int absU = uBasePx + (curUQ >> 8);
        const int col = absU / pagePx;
        const int nextColPx = (col + 1) * pagePx;
        const int32_t limitUQ = (nextColPx - uBasePx) << 8;
        int32_t segEndUQ = uMaxQ < limitUQ ? uMaxQ : limitUQ;
        if (segEndUQ <= curUQ) break;

        /* Map [curUQ, segEndUQ] linearly to PS1 screen X [px0, px1] (Q8 -> integer px). */
        int32_t px0, px1;
        int locU0, locU1;
        if (!hflip) {
            px0 = (sx0 + (int32_t)(((int64_t)(curUQ - uMinQ) * sw) / uSpanQ) + 128) >> 8;
            px1 = (sx0 + (int32_t)(((int64_t)(segEndUQ - uMinQ) * sw) / uSpanQ) + 128) >> 8;
            locU0 = (uBasePx + ((curUQ + 128) >> 8)) - col * pagePx;
            locU1 = (uBasePx + ((segEndUQ + 128) >> 8)) - col * pagePx;
        } else {
            px0 = (sx0 + (int32_t)(((int64_t)(uMaxQ - segEndUQ) * sw) / uSpanQ) + 128) >> 8;
            px1 = (sx0 + (int32_t)(((int64_t)(uMaxQ - curUQ) * sw) / uSpanQ) + 128) >> 8;
            locU0 = (uBasePx + ((segEndUQ + 128) >> 8)) - col * pagePx;
            locU1 = (uBasePx + ((curUQ + 128) >> 8)) - col * pagePx;
        }
        const int py0 = (sy0 + 128) >> 8;
        const int py1 = (sy0 + sh + 128) >> 8;
        if (px1 > px0 && py1 > py0) {
            int locV0 = vBasePx + ((v0q + 128) >> 8);
            int locV1 = vBasePx + ((v1q + 128) >> 8);
            /* Clamp upper edge of 256px span to 255 so u8 never wraps to 0! */
            if (locU0 > 255) locU0 = 255; else if (locU0 < 0) locU0 = 0;
            if (locU1 > 255) locU1 = 255; else if (locU1 < 0) locU1 = 0;
            if (locV0 > 255) locV0 = 255; else if (locV0 < 0) locV0 = 0;
            if (locV1 > 255) locV1 = 255; else if (locV1 < 0) locV1 = 0;
            if (!hflip && locU1 > locU0 && locU1 == pagePx && pagePx == 256) locU1 = 255;
            if (hflip && locU0 > locU1 && locU0 == pagePx && pagePx == 256) locU0 = 255;

            const uint32_t tpage = makeTPage(basePageX + col * 64, vy, bppCode, 0);
            uint32_t *p = sr::chainPrim(9, ot);
            if (!p) return;
            p[0] = cmd;
            p[1] = packXY(px0, py0); p[2] = (clutAttr << 16) | ((uint32_t)locV0 << 8) | (uint32_t)locU0;
            p[3] = packXY(px1, py0); p[4] = (tpage << 16)    | ((uint32_t)locV0 << 8) | (uint32_t)locU1;
            p[5] = packXY(px0, py1); p[6] = ((uint32_t)locV1 << 8) | (uint32_t)locU0;
            p[7] = packXY(px1, py1); p[8] = ((uint32_t)locV1 << 8) | (uint32_t)locU1;
        }
        curUQ = segEndUQ;
    }
}

}  // namespace

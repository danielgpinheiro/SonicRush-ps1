/* P09 WP2: Sonic Rush Stage HUD, Tension Gauge, Title Card, Pause & Act Results. */
#include "game/hud.hh"

#include <psyqo/font.hh>
#include <psyqo/gpu.hh>
#include <psyqo/xprintf.h>
#include "gpu_chain.hh"

namespace sr {

namespace {

inline uint32_t xy(int x, int y) { return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x; }
inline uint32_t wh(int w, int h) { return ((uint32_t)(uint16_t)h << 16) | (uint32_t)(uint16_t)w; }

inline void tile(int z, int x, int y, int w, int h, uint32_t bgr, bool semi = false) {
    if (w <= 0 || h <= 0) return;
    uint32_t *p = chainPrim(3, z);
    if (!p) return;
    p[0] = (semi ? 0x62000000u : 0x60000000u) | (bgr & 0x00ffffffu);
    p[1] = xy(x, y);
    p[2] = wh(w, h);
}

}  // namespace

void hudEmitOT(const HudState &h) {
    /* 1. Top-left HUD strip backing (semi-transparent dark navy) */
    tile(12, 6, 6, 176, 30, 0x381808u, true);

    /* 2. Left-edge Vertical Tension Gauge (Sonic Rush signature!) */
    const int gx = 8, gy = 48, gw = 10, gh = 132;
    tile(12, gx - 2, gy - 2, gw + 4, gh + 4, 0x201010u, false);
    tile(11, gx, gy, gw, gh, 0x402010u, false);
    int ten = h.tension;
    if (ten < 0) ten = 0;
    if (ten > 300) ten = 300;
    const int fillH = (ten * gh) / 300;
    if (fillH > 0) {
        const uint32_t barCol = h.boosting ? 0x00F0FFu : (ten >= 150 ? 0xFFE030u : 0xF08020u);
        tile(10, gx, gy + (gh - fillH), gw, fillH, barCol, false);
    }

    /* 3. Title Card (first 90 frames of an act: slides in then clears on GO!) */
    if (h.tick < 90 && !h.paused) {
        int slide = 0;
        if (h.tick < 15) slide = (15 - (int)h.tick) * 20;
        else if (h.tick > 75) slide = ((int)h.tick - 75) * 22;
        tile(6, 40 - slide, 82, 240, 52, 0x903008u, false);
        tile(5, 40 - slide, 134, 240, 6, 0x00D8FFu, false);
    }

    /* 4. Pause Overlay */
    if (h.paused) {
        tile(4, 64, 78, 192, 76, 0x281010u, true);
        tile(3, 64, 78, 192, 4, 0x00D0FFu, false);
        tile(3, 64, 150, 192, 4, 0x00D0FFu, false);
    }

    /* 5. Act Clear Results Banner */
    if (h.goalReached) {
        tile(4, 44, 60, 232, 112, 0x481808u, true);
        tile(3, 44, 60, 232, 5, 0x00E0FFu, false);
        tile(3, 44, 167, 232, 5, 0x00E0FFu, false);
    }
}

void hudPrintText(const HudState &h, psyqo::GPU &gpu, psyqo::FontBase &font) {
    const unsigned secTotal = h.tick / 60u;
    const unsigned mins = secTotal / 60u;
    const unsigned secs = secTotal % 60u;
    const unsigned cs = ((h.tick % 60u) * 100u) / 60u;
    const psyqo::Color gold = {{.r = 255, .g = 240, .b = 96}};
    const psyqo::Color white = {{.r = 255, .g = 255, .b = 255}};
    const psyqo::Color red = {{.r = 255, .g = 72, .b = 72}};

    /* psyqo immediate font uses one glyph fragment per frame: emit one focused string per frame. */
    if (h.goalReached) {
        const uint32_t ringBonus = (uint32_t)(h.rings > 0 ? h.rings : 0) * 100u;
        const uint32_t timeBonus = (secTotal < 120u) ? (120u - secTotal) * 200u : 500u;
        const char rank = (h.score + ringBonus + timeBonus >= 25000u) ? 'S'
                        : (h.score + ringBonus + timeBonus >= 15000u) ? 'A' : 'B';
        font.printf(gpu, {{.x = 56, .y = 104}}, gold, "ACT %u CLEAR  RANK %c  +%u",
                    (unsigned)(h.act + 1), rank, (unsigned)(ringBonus + timeBonus));
        return;
    }
    if (h.paused) {
        font.printf(gpu, {{.x = 88, .y = 110}}, gold, "PAUSED - START");
        return;
    }
    if (h.tick < 90) {
        font.printf(gpu, {{.x = 64, .y = 100}}, gold, "LEAF STORM ACT %u %s",
                    (unsigned)(h.act + 1), h.tick >= 60 ? "GO!" : "");
        return;
    }
    const bool lowRing = (h.rings == 0) && ((h.tick >> 3) & 1u);
    font.printf(gpu, {{.x = 10, .y = 12}}, lowRing ? red : white, "SC %05u  %u:%02u:%02u  R %02d",
                (unsigned)h.score, mins, secs, cs, (int)h.rings);
}

}  // namespace sr

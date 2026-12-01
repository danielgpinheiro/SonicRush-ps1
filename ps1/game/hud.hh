/* P09 WP2: Sonic Rush Stage HUD, Tension Gauge, Title Card, Pause & Act Results. */
#pragma once
#include <stdint.h>

namespace psyqo {
class FontBase;
class GPU;
}

namespace sr {

struct HudState {
    uint32_t score;
    uint32_t tick;
    int32_t rings;
    int32_t tension;   /* 0..300 */
    int32_t lives;
    uint8_t act;       /* 0 = Act 1, 1 = Act 2 */
    uint8_t chara;     /* 0 = Sonic, 1 = Blaze */
    bool boosting;
    bool paused;
    bool goalReached;
    uint32_t goalTicks;
};

/* Emit HUD bars/banners into OT buckets 0..16 (before chainSubmit). */
void hudEmitOT(const HudState &h);

/* Print HUD text strings via psyqo::Font (after chainSubmit, before flip). */
void hudPrintText(const HudState &h, psyqo::GPU &gpu, psyqo::FontBase &font);

}  // namespace sr

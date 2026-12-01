/* P09 WP1: In-place Z11/Z12 RNGS + OBJS simulation and PS1 GPU rendering. */
#include "game/stage_objs.hh"

#include <stdint.h>
#include <string.h>
#include "gpu_chain.hh"

extern "C" {
#include "player/dcp_player.h"
}

namespace sr {

namespace {

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t xy(int x, int y) { return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint32_t)(uint16_t)(int16_t)x; }
inline uint32_t wh(int w, int h) { return ((uint32_t)(uint16_t)h << 16) | (uint32_t)(uint16_t)w; }

constexpr unsigned kMaxRings = 1024;
constexpr unsigned kMaxObjs = 512;
constexpr unsigned kBuckets = 64; /* 512 px per bucket -> 32,768 px max map width */

const uint8_t *s_rngs;
uint32_t s_numRings;
const uint8_t *s_objs;
uint32_t s_numObjs;

uint32_t s_ringTaken[kMaxRings / 32];
uint32_t s_objUsed[kMaxObjs / 32];
uint16_t s_ringOff[kBuckets + 1];
uint16_t s_ringIdx[kMaxRings];
uint16_t s_objOff[kBuckets + 1];
uint16_t s_objIdx[kMaxObjs];
uint32_t s_springCooldown;
StageObjsState s_st;

inline unsigned bucketOf(int32_t x) {
    if (x <= 0) return 0;
    const unsigned b = (unsigned)(x >> 9);
    return b < kBuckets ? b : (kBuckets - 1);
}

inline bool bitGet(const uint32_t *m, uint32_t i) { return (m[i >> 5] & (1u << (i & 31u))) != 0; }
inline void bitSet(uint32_t *m, uint32_t i) { m[i >> 5] |= (1u << (i & 31u)); }

inline void emitTile(int z, int x, int y, int w, int h, uint32_t bgr) {
    if (w <= 0 || h <= 0) return;
    uint32_t *p = chainPrim(3, z);
    if (!p) return;
    p[0] = 0x60000000u | (bgr & 0x00ffffffu);
    p[1] = xy(x, y);
    p[2] = wh(w, h);
}

}  // namespace

void stageObjsBind(const uint8_t *rngs, uint32_t rngsLen, const uint8_t *objs, uint32_t objsLen) {
    s_rngs = rngs;
    s_numRings = rngs ? (rngsLen / 4u) : 0u;
    if (s_numRings > kMaxRings) s_numRings = kMaxRings;
    s_objs = objs;
    s_numObjs = objs ? (objsLen / 12u) : 0u;
    if (s_numObjs > kMaxObjs) s_numObjs = kMaxObjs;

    /* Build 512px X-column buckets for O(visible) tick & draw (eliminates full-stage scan). */
    uint16_t cnt[kBuckets];
    memset(cnt, 0, sizeof(cnt));
    for (uint32_t i = 0; i < s_numRings; i++) cnt[bucketOf(le16(s_rngs + i * 4u))]++;
    uint16_t acc = 0;
    for (unsigned b = 0; b < kBuckets; b++) { s_ringOff[b] = acc; acc = (uint16_t)(acc + cnt[b]); cnt[b] = s_ringOff[b]; }
    s_ringOff[kBuckets] = acc;
    for (uint32_t i = 0; i < s_numRings; i++) {
        const unsigned b = bucketOf(le16(s_rngs + i * 4u));
        s_ringIdx[cnt[b]++] = (uint16_t)i;
    }

    memset(cnt, 0, sizeof(cnt));
    for (uint32_t i = 0; i < s_numObjs; i++) cnt[bucketOf(le16(s_objs + i * 12u))]++;
    acc = 0;
    for (unsigned b = 0; b < kBuckets; b++) { s_objOff[b] = acc; acc = (uint16_t)(acc + cnt[b]); cnt[b] = s_objOff[b]; }
    s_objOff[kBuckets] = acc;
    for (uint32_t i = 0; i < s_numObjs; i++) {
        const unsigned b = bucketOf(le16(s_objs + i * 12u));
        s_objIdx[cnt[b]++] = (uint16_t)i;
    }

    stageObjsReset();
}

void stageObjsReset() {
    memset(s_ringTaken, 0, sizeof(s_ringTaken));
    memset(s_objUsed, 0, sizeof(s_objUsed));
    s_springCooldown = 0;
    s_st.ringsCollected = 0;
    s_st.goalX = 0;
    s_st.goalY = 0;
    s_st.goalReached = false;
    if (s_objs) {
        for (uint32_t i = 0; i < s_numObjs; i++) {
            const uint8_t *o = s_objs + i * 12u;
            if (le16(o + 4) == 0x71u) {
                s_st.goalX = le16(o + 0);
                s_st.goalY = le16(o + 2);
                break;
            }
        }
    }
}

void stageObjsTick(DcPlayer *p, uint32_t tick) {
    (void)tick;
    if (!p) return;
    if (s_springCooldown) s_springCooldown--;
    const int32_t px = p->x >> 8;
    const int32_t py = p->y >> 8;

    /* 1. Collectible gold rings (only scan X-buckets overlapping player) */
    if (s_rngs) {
        const unsigned b0 = bucketOf(px - 24), b1 = bucketOf(px + 24);
        const uint32_t end = s_ringOff[b1 + 1];
        for (uint32_t k = s_ringOff[b0]; k < end; k++) {
            const uint32_t i = s_ringIdx[k];
            if (bitGet(s_ringTaken, i)) continue;
            const uint8_t *r = s_rngs + i * 4u;
            const int32_t rx = le16(r + 0);
            const int32_t ry = le16(r + 2);
            const int32_t dx = px - rx, dy = py - ry;
            if (dx >= -18 && dx <= 18 && dy >= -22 && dy <= 22) {
                bitSet(s_ringTaken, i);
                p->rings++;
                if (p->tension < 300) {
                    p->tension += 12;
                    if (p->tension > 300) p->tension = 300;
                }
                s_st.ringsCollected++;
                s_st.score += 100;
            }
        }
    }

    /* 2. Stage objects: springs, dash pads, item boxes, Goal Ring */
    if (s_objs) {
        const unsigned b0 = bucketOf(px - 40), b1 = bucketOf(px + 40);
        const uint32_t end = s_objOff[b1 + 1];
        for (uint32_t k = s_objOff[b0]; k < end; k++) {
            const uint32_t i = s_objIdx[k];
            const uint8_t *o = s_objs + i * 12u;
            const int32_t ox = le16(o + 0);
            const int32_t oy = le16(o + 2);
            const uint16_t typ = le16(o + 4);
            const int32_t dx = px - ox, dy = py - oy;
            if (dx < -36 || dx > 36 || dy < -40 || dy > 40) continue;

            if (typ == 0x71u) {
                /* Goal Ring */
                if (!s_st.goalReached && dx >= -28 && dx <= 28 && dy >= -36 && dy <= 36) {
                    s_st.goalReached = true;
                    s_st.score += 1000;
                }
            } else if (typ <= 0x05u && s_springCooldown == 0) {
                /* Springs (0x00 up, 0x01 down, 0x02 left, 0x03 right, 0x04/0x05 diag) */
                if (dx >= -20 && dx <= 20 && dy >= -24 && dy <= 24) {
                    s_springCooldown = 10;
                    p->move_flags |= DCP_MF_AIR;
                    p->move_flags &= ~DCP_MF_GROUND;
                    if (typ == 0x00u) { p->vel_y = -0x0A00; }
                    else if (typ == 0x01u) { p->vel_y = 0x0800; }
                    else if (typ == 0x02u) { p->vel_x = -0x0A00; p->gnd_vel = -0x0A00; }
                    else if (typ == 0x03u) { p->vel_x = 0x0A00; p->gnd_vel = 0x0A00; }
                    else { p->vel_y = -0x0880; p->vel_x = (typ == 0x04u) ? 0x0700 : -0x0700; }
                    s_st.score += 50;
                }
            } else if (typ >= 0x06u && typ <= 0x0Au) {
                /* Dash panels */
                if (dx >= -20 && dx <= 20 && dy >= -18 && dy <= 18) {
                    const int16_t spd = (typ == 0x07u) ? -0x0C00 : 0x0C00;
                    p->gnd_vel = spd;
                    p->vel_x = spd;
                }
            } else if (typ >= 0x0Bu && typ <= 0x13u && !bitGet(s_objUsed, i)) {
                /* Item boxes (rings / tension / shield) */
                if (dx >= -20 && dx <= 20 && dy >= -24 && dy <= 24) {
                    bitSet(s_objUsed, i);
                    p->rings += 10;
                    if (p->tension < 300) {
                        p->tension += 50;
                        if (p->tension > 300) p->tension = 300;
                    }
                    s_st.score += 200;
                }
            }
        }
    }
}

void stageObjsDraw(int32_t camX, int32_t camY, uint32_t tick) {
    /* 1. Draw spinning gold rings (only scan X-buckets overlapping camera). */
    if (s_rngs) {
        const unsigned phase = (tick >> 2) & 3u;
        const int rw = (phase == 0) ? 10 : ((phase == 2) ? 4 : 8);
        const int rxOff = rw >> 1;
        const unsigned b0 = bucketOf(camX - 16), b1 = bucketOf(camX + 336);
        const uint32_t end = s_ringOff[b1 + 1];
        for (uint32_t k = s_ringOff[b0]; k < end; k++) {
            const uint32_t i = s_ringIdx[k];
            if (bitGet(s_ringTaken, i)) continue;
            const uint8_t *r = s_rngs + i * 4u;
            const int sx = (int)le16(r + 0) - camX;
            const int sy = (int)le16(r + 2) - camY;
            if (sx < -16 || sx > 336 || sy < -16 || sy > 256) continue;
            /* Outer gold ring + dark inner hole for crisp readable silhouette */
            emitTile(104, sx - rxOff, sy - 6, rw, 12, 0x00D0FFu);       /* gold (BGR) */
            if (rw >= 8) emitTile(103, sx - rxOff + 2, sy - 4, rw - 4, 8, 0x0060B0u);
        }
    }

    /* 2. Draw visible springs, dash pads, item boxes, and Goal Ring. */
    if (s_objs) {
        const unsigned b0 = bucketOf(camX - 32), b1 = bucketOf(camX + 352);
        const uint32_t end = s_objOff[b1 + 1];
        for (uint32_t k = s_objOff[b0]; k < end; k++) {
            const uint32_t i = s_objIdx[k];
            if (bitGet(s_objUsed, i)) continue;
            const uint8_t *o = s_objs + i * 12u;
            const int sx = (int)le16(o + 0) - camX;
            const int sy = (int)le16(o + 2) - camY;
            if (sx < -32 || sx > 352 || sy < -32 || sy > 272) continue;
            const uint16_t typ = le16(o + 4);
            if (typ == 0x71u) {
                /* Goal Ring: giant pulsing cyan/gold ring */
                const uint32_t col = ((tick >> 3) & 1u) ? 0x00E0FFu : 0xFFE040u;
                emitTile(100, sx - 18, sy - 24, 36, 48, col);
                emitTile(99,  sx - 12, sy - 18, 24, 36, 0x201010u);
            } else if (typ <= 0x05u) {
                /* Spring: red bumper + silver coil */
                emitTile(102, sx - 12, sy - 8, 24, 8, 0x1818E8u);   /* red cap */
                emitTile(102, sx - 6,  sy,     12, 8, 0xC8C8C8u);   /* silver coil */
            } else if (typ >= 0x06u && typ <= 0x0Au) {
                /* Dash panel: glowing orange/yellow chevrons */
                const uint32_t col = ((tick >> 2) & 1u) ? 0x00A8FFu : 0x00E8FFu;
                emitTile(102, sx - 14, sy - 4, 28, 6, col);
                emitTile(102, sx - 14, sy + 2, 28, 3, 0x303030u);
            } else if (typ >= 0x0Bu && typ <= 0x13u) {
                /* Item box: blue CRT casing + bright screen */
                emitTile(102, sx - 10, sy - 12, 20, 20, 0xD05010u);
                emitTile(101, sx - 7,  sy - 9,  14, 12, 0x40E0FFu);
            }
        }
    }
}

const StageObjsState &stageObjsState() { return s_st; }

}  // namespace sr

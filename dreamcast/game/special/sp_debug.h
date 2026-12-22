/*
 * sp_debug.h - tests only: a player that needs no controller and a checksum of the game's state. The host replay
 * (test/sp_replay.c) and the console (SRDEBUG special=stage,quota,1) run the same code and must print the same sums.
 */
#ifndef SP_DEBUG_H
#define SP_DEBUG_H
#include <string.h>
#include "sp_internal.h"

static int s_dbg_frame, s_dbg_gap;

static int sp_debug_stick(s16 a) {
    int m = a < 0 ? -a : a, v, best = 0, bd = 1 << 30;
    if (m < 8)
        return 0;
    if (m >= 0x3a00)
        best = 127;
    else
        for (v = 41; v < 124; v += 2) {
            int d = sp_stick_to_angle(v) - m;
            d = d < 0 ? -d : d;
            if (d < bd) {
                bd = d;
                best = v;
            }
        }
    return a < 0 ? -best : best;
}

/* START at the prompt; then the nearest Trick Spring, else the nearest ring; an attack every 97 frames; the buttons of
 * a Trick Spring every sixth frame, each fifth sequence left alone */
static void sp_debug_input(InputState *in) {
    const SpWork *g = gSpecialStageWork;
    SpObj *p = g->unk18, *o, *ring = NULL, *spring = NULL;
    static const u32 bits[10] = {IN_JUMP, IN_TRICK, IN_BOOST, IN_ALT, IN_L, IN_R, IN_UP, IN_RIGHT, IN_DOWN, IN_LEFT};
    memset(in, 0, sizeof(*in));
    if (g->taskC == 0) {
        if (g->timer == 0x5c && ++s_dbg_gap > 30)
            in->held = in->pressed = IN_START;
        return;
    }
    if (p->unk228 == 0xa && p->unk128) {
        if (++s_dbg_gap % 6 == 0 && p->unk14C >= 0 && p->unk14C < 10 && s_dbg_frame / 1000 % 5 != 4) {
            in->held = in->pressed = bits[p->unk14C];
            in->dpad = in->held & (IN_UP | IN_DOWN | IN_LEFT | IN_RIGHT);
            in->lt = in->held & IN_L ? 255 : 0;
            in->rt = in->held & IN_R ? 255 : 0;
        }
        return;
    }
    for (o = (*g->unk1C)->head.next; o != &(*g->unk1C)->tail; o = o->next) {
        if ((o->unk60 & 9) || o->pos.z > -0x6000 || o->pos.z < -0x60000 || !o->unk78)
            continue;
        if ((o->unk68 == 0 || o->unk68 == 1) && (!ring || o->pos.z > ring->pos.z))
            ring = o;
        if (o->unk68 == 3 && (!spring || o->pos.z > spring->pos.z))
            spring = o;
    }
    if (spring)
        ring = spring;
    if (ring)
        in->ax = sp_debug_stick((s16)ring->unk16);
    if (s_dbg_frame % 97 == 0)
        in->held = in->pressed = IN_JUMP;
}

static u32 sp_debug_mix(u32 h, const void *p, u32 n) {
    const u8 *b = (const u8 *)p;
    while (n--)
        h = (h ^ *b++) * 16777619u;
    return h;
}
/* players, gimmicks and effects, the pipe and the camera */
static u32 sp_debug_crc(void) {
    const SpWork *g = gSpecialStageWork;
    const SpObj *p = g->unk18, *o;
    u32 h = 2166136261u;
    int k;
    h = sp_debug_mix(h, &g->timer, sizeof(g->timer));
    h = sp_debug_mix(h, &p->unk10, 0x54 - 0x10 + 8);   /* angles, place, speeds */
    h = sp_debug_mix(h, &p->unk148, 4);
    h = sp_debug_mix(h, &p->unk228, 4);
    h = sp_debug_mix(h, &g_sp_view, sizeof(g_sp_view));
    if (gSpecialStageMap)
        h = sp_debug_mix(h, &gSpecialStageMap->unk0, 4);
    /* in the ending the emerald and its sparks follow the hand bone, posed in floats on the host */
    for (k = p->unk228 >= 24 ? 2 : 0; k < 2; k++) {
        const SpObjList *l = k ? data_ov001_0231f5b8->task : *g->unk1C;
        for (o = l->head.next; o != &l->tail; o = o->next) {
            h = sp_debug_mix(h, &o->unk10, 0x54 - 0x10 + 8);
            h = sp_debug_mix(h, &o->unk60, 2);
            h = sp_debug_mix(h, &o->unk68, 2);
        }
    }
    return h;
}
#endif

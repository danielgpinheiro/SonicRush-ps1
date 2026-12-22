/*
 * Map binding for the player probes. The probes themselves are the stage
 * package reference queries (tools/dreamcast/stages/level_format.h).
 */
#include "dcp_collision.h"
#include "dcp_player.h"

DcpCollision g_dcp_col;

/* binding a stage map also sets the stage bounds the player module reads:
 * data_ov000_0236abd8.unk10 = map height in px (StageLoader_OnMapArchiveLoaded: blocks << 6), the
 * pit-death line of Player_In, and gStageMapCollision.unk1C / unk24 = 0 / width (the defaults of
 * Player_UpdateGimmickStageBounds) */
void dcp_bind_map(const rlvl_map_t *m) {
    g_dcp_col.map = m;
    if (m != NULL) {
        g_dcp_world.death_y = m->bottom;
        g_dcp_world.map_left = 0;
        g_dcp_world.map_right = m->right;
    }
}

/* rlvl_probe_distance_long away from the map's edges, where neither the clamp nor the solid edge decides anything:
 * the tiles' masks are read directly and only the tile that decides is turned into an angle and an attribute.
 * Nearer to an edge, or for the arena, the reference itself (tests/ps1/test_probe.py compares the two). */
#define PROBE_REACH 32   /* px: more than the two tiles looked at on either side */
static u32 probe_tile(const rlvl_map_t *m, const uint16_t *lay, s32 x, s32 y) {
    u32 blk = lay[(u32)m->hdr->width_blocks * ((u32)y >> 6) + ((u32)x >> 6)];
    return m->blocks[(blk << 6) + ((u32)y & 0x38) + (((u32)x >> 3) & 7)];
}
/* the mask of the pixel's column (vertical) or row, as rlvl_tile_height / rlvl_tile_width */
static s32 probe_mask(const rlvl_map_t *m, u32 tile, u32 sub, int vertical, u32 flags) {
    const u32 id = RLVL_TILE_CHAR(tile), across = vertical ? RLVL_TILE_HFLIP : RLVL_TILE_VFLIP;
    s32 h = (vertical ? m->height : m->width)[(id << 3) + (tile & across ? 7 - sub : sub)];
    if (h == 0) return 0;
    if ((flags & RLVL_Q_SKIP_TOP) && (m->attr[id] & 1)) return 0;
    if (h != 8 && (tile & (vertical ? RLVL_TILE_VFLIP : RLVL_TILE_HFLIP))) h = h > 0 ? h - 8 : h + 8;
    return h;
}
s32 dcp_probe_long(s32 x, s32 y, u32 flags, u32 dir, u8 *angle, u8 *attr) {
    const rlvl_map_t *m = g_dcp_col.map;
    const int vertical = (dir & 2) != 0, back = (dir & 1) != 0;
    const uint16_t *lay;
    s32 h, step, a, sub, ofs = 0;
    u32 t, hit, cross;
    if ((flags & RLVL_Q_ARENA) || x < m->left + PROBE_REACH || x >= m->right - PROBE_REACH ||
        y < m->top + PROBE_REACH || y >= m->bottom - PROBE_REACH)
        return rlvl_probe_distance_long(m, x, y, flags, dir, angle, attr);
    lay = m->layer[flags & 1];
    step = back ? -8 : 8;
    a = vertical ? y : x;
    sub = a & 7;
    cross = (u32)(vertical ? x : y) & 7;
#define TILE(o) (vertical ? probe_tile(m, lay, x, y + (o)) : probe_tile(m, lay, x + (o), y))
    t = TILE(0);
    h = probe_mask(m, t, cross, vertical, flags);
    hit = t;
    if (h == 0) {                    /* free: up to two tiles on */
        ofs = 8;
        t = TILE(step);
        h = probe_mask(m, t, cross, vertical, flags);
        if (h == 0) {
            ofs = 16;
            t = TILE(2 * step);
            h = probe_mask(m, t, cross, vertical, flags);
            if (h == 0) return (back ? sub + 1 : 8 - sub) + 16;
        }
        hit = t;
    } else if (h == 8) {             /* inside: up to two tiles back */
        ofs = -8;
        t = TILE(-step);
        h = probe_mask(m, t, cross, vertical, flags);
        if (h == 8) {
            hit = t;
            ofs = -16;
            t = TILE(-2 * step);
            h = probe_mask(m, t, cross, vertical, flags);
        }
        if (h != 0) hit = t;
    }
#undef TILE
    if (angle) {
        u8 v = m->angle[RLVL_TILE_CHAR(hit)];
        if (hit & RLVL_TILE_HFLIP) v = (u8)-v;
        if (hit & RLVL_TILE_VFLIP) v = (u8)(0x80 - v);
        *angle = v;
    }
    if (attr) *attr = m->attr[RLVL_TILE_CHAR(hit)];
    if (h == 0) return (back ? sub : 7 - sub) + ofs;       /* (the way back out of a full tile) */
    if (h == 8) return (back ? sub - 8 : -(sub + 1)) + ofs;
    return rlvl__calc(h, step, sub) + ofs;
}

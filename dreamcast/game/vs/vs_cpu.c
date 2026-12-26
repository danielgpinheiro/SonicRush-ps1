/*
 * Battle Play "Vs CPU" (native): the computer's pad. See vs_cpu.h and vs_route.h.
 *
 * Every frame: where am I on my line (the frame to play next, found around the expected one, so
 * standing still or a loop keeps the place)? On the line: play its pad. Off it: the nearest point of
 * any line with the least time left to the goal and play from there; nothing
 * near: steer back to a line point ahead with a player's moves. No progress for 3 s: recovery moves.
 */
#include <stdlib.h>
#include <string.h>
#include "vs_cpu.h"
#include "vs_route.h"
#include "../player/dcp_collision.h"

#define VSC_BUTTONS (VSC_A | VSC_B | VSC_X | VSC_Y | VSC_R | VSC_L)
#define NEAR_PX 40          /* on the line within this distance */
#define ON_PX 10            /* on a packed line's expected frame within this distance (more than its error) */
#ifdef __mips__
#define VSC_HOT __attribute__((optimize("O2")))   /* the overlay is built for size: the searches' loops are not */
#else
#define VSC_HOT
#endif
#define JOIN_BLOCKS 48      /* blocks of the lines sorted by their least cost in one search */
#define JOIN_PX 64          /* another line's point this near can be taken */
#define WIN_BACK 90         /* local search window (frames) around the expected one */
#define WIN_AHEAD 240
#define NFAIL 32            /* places where a line failed, remembered */
#define FAIL_PX 320         /* a failed line is not taken within this distance of the place */
#define FAIL_T 1800         /* for 30 s (a gimmick comes back, a platform cycles; then it is tried again) */

/* the rival's path this race: a ring of position knots (every RV_STEP frames and wherever its way bends) and
 * of pad changes; RV_N of each reach minutes back */
#define RV_N 1024           /* a power of two */
#define RV_STEP 8
#define RV_BEND 4           /* px a frame of change of speed */
#define RV_MAX 65000
typedef struct RvKnot { u16 f, x, y; } RvKnot;
typedef struct RvRun { u16 f, pad; } RvRun;
typedef struct RvPath { RvKnot k[RV_N]; RvRun r[RV_N]; } RvPath;
#if defined(SRUSH_PS1) && defined(__mips__)
/* PS1: player 2's, in the block the race shares with the boss renderer (ps1/overlay.ld); free() leaves it alone */
static RvPath s_rv __attribute__((section(".bss.stagework"), aligned(4)));
#endif

/* where a path was read last (the readers go by frames near each other) */
typedef struct Cur {
    int l;                   /* line (-1: none) */
    int sg, i0, i1;          /* knot, its point, the next knot's */
    s32 x0, y0, sx, sy;      /* position there, slope (Q12) */
    int rl, rn, r0, r1;      /* run (of line rl), its points r0 .. r1 - 1 */
    u16 pad;
} Cur;

typedef struct Cpu {
    const VsRouteLine *ln;   /* a vs_route.h file as made by the route tool */
    const VsRoutePoint *pt;
    const VsrpLine *pl;      /* or the packed one */
    const VsrpKBlock *kb; const u16 *rb; const u32 *kn; const u8 *rn; const u16 *pv;
    int xbits;
    Cur *q;                  /* the reader's place on the lines, */
    Cur *qr;                 /* and on the rival's path */
    int nl, n;               /* lines, points */
    u32 seed, rng;
    int skill;
    u32 t;
    int cl, k;               /* current line, its frame to play next */
    int best_rem;            /* least frames to the goal reached so far */
    u32 best_t;              /* frame best_rem last fell */
    u16 prev;                /* last held pad */
    int jump_hold, jump_cool;
    int rec, rec_t, rec_n;   /* stuck recovery: step, frames left, count */
    int wait;                /* frames waited at a gimmick's boarding place */
    int ban, ban_until;      /* a line that failed here: not taken for a while (-1) */
    int tl, tk;              /* off the line: the point steered to (line, frame; tl -1: none) */
    u32 attack_t;            /* last boost attack on the rival */
    int incomplete;          /* the stage's line 0 does not reach the goal (partial) */
    int ru_l, ru_k, ru_n, ru_at;  /* run-up: line, point to go back to, tries at this place, the place (point) */
    int delay;               /* reaction at GO: frames without keys (variation; the line waits, time shifts) */
    RvPath *rv;              /* the rival's path this race (position after each frame, its pad) */
    int rvn, rvcap;          /* frames recorded */
    int rvk, rvr;            /* knots, runs made (the ring holds the last RV_N) */
    s32 rvx, rvy;            /* the rival's position before its first recorded frame */
    s32 rlx, rly, rldx, rldy; /* its last position and step */
    int ridx;                /* the rival's place on line 0 (-1) */
    int rw_l, rw_b, rw_t;    /* a ride missed (the line rides from point rw_b of line rw_l, we are not on it): wait
                                at its boarding place for it to come back (rw_l -1: none) */
    struct { s16 l; s16 x, y; u32 until; } fail[NFAIL];   /* lines that failed at a place (stuck there), for a while */
    int nfail;
    int stuck_n;             /* stuck detections since the last progress */
    int deaths;              /* this race */
    s32 death_x, death_y;    /* where it last died */
    int was_dead;
    u32 lost_until;          /* following the rival's path until then (the lines fail here) */
    VsCpuStats st;
} Cpu;
static Cpu C[2];

static u32 hash(u32 a) { a ^= a >> 16; a *= 0x7feb352du; a ^= a >> 15; a *= 0x846ca68bu; a ^= a >> 16; return a; }
static u32 rnd(Cpu *c) { c->rng = c->rng * 1103515245u + 12345u; return (c->rng >> 16) & 0x7fff; }

static Cur s_cur[2][2];

static void free_path(Cpu *c) { free(c->rv); c->rv = NULL; }

/* ------------------------------------------------------------------ the lines */
static int l_count(const Cpu *c, int l) { return c->pl ? (int)c->pl[l].count : (int)c->ln[l].count; }
static s32 l_rest(const Cpu *c, int l) { return c->pl ? (s32)c->pl[l].rest : (s32)c->ln[l].rest; }
static s32 l_t0(const Cpu *c, int l) { return (s32)(c->pl ? c->pl[l].t0 : c->ln[l].t0); }
static const u8 s_dt[32] = VSRP_DT;
static s32 kn_x(const Cpu *c, u32 k) { return (s32)(k & ((1u << c->xbits) - 1)) << 1; }
static s32 kn_y(const Cpu *c, u32 k) { return (s32)((k & 0x7ffffff) >> c->xbits) << 1; }

/* the segment from knot sg (at point i0) of packed line l */
static void cur_segment(const Cpu *c, int l, int sg, int i0) {
    const u32 *k = &c->kn[c->pl[l].k0 + (u32)sg];
    Cur *q = c->q;
    q->l = l; q->sg = sg; q->i0 = i0;
    q->x0 = kn_x(c, k[0]); q->y0 = kn_y(c, k[0]);
    if (sg + 1 < c->pl[l].nk) {
        int dt = s_dt[k[0] >> 27];
        q->i1 = i0 + dt;
        q->sx = ((kn_x(c, k[1]) - q->x0) * 4096) / dt;
        q->sy = ((kn_y(c, k[1]) - q->y0) * 4096) / dt;
    } else { q->i1 = i0; q->sx = q->sy = 0; }
}
static void cur_seek(const Cpu *c, int l, int i) {
    Cur *q = c->q;
    const VsrpLine *n = &c->pl[l];
    if (q->l == l) {
        if (i >= q->i0 && i <= q->i1) return;
        if (i > q->i1 && i <= q->i1 + 8 && q->sg + 2 < n->nk) {
            do cur_segment(c, l, q->sg + 1, q->i1); while (i > q->i1 && q->sg + 2 < n->nk);
            return;
        }
        if (i < q->i0 && i >= q->i0 - 8 && q->sg > 0) {
            do {
                int sg = q->sg - 1;
                cur_segment(c, l, sg, q->i0 - s_dt[c->kn[n->k0 + (u32)sg] >> 27]);
            } while (i < q->i0 && q->sg > 0);
            return;
        }
    }
    {
        int lo = 0, hi = (n->nk + VSRP_KB - 1) / VSRP_KB - 1, sg, at;
        while (lo < hi) {
            int m = (lo + hi + 1) >> 1;
            if (c->kb[n->kb + m].at <= i) lo = m; else hi = m - 1;
        }
        sg = lo * VSRP_KB; at = c->kb[n->kb + lo].at;
        while (sg + 2 < n->nk) {
            int e = at + s_dt[c->kn[n->k0 + (u32)sg] >> 27];
            if (i <= e) break;
            at = e; sg++;
        }
        cur_segment(c, l, sg, at);
    }
}
/* the position after frame i of line l */
VSC_HOT static void P_pos(const Cpu *c, int l, int i, s32 *x, s32 *y) {
    if (c->pl) {
        const Cur *q = c->q;
        cur_seek(c, l, i);
        *x = q->x0 + ((q->sx * (i - q->i0)) >> 12);
        *y = q->y0 + ((q->sy * (i - q->i0)) >> 12);
    } else {
        const VsRoutePoint *p = &c->pt[c->ln[l].first + (u32)i];
        *x = p->x; *y = p->y;
    }
}
static s32 P_x(const Cpu *c, int l, int i) { s32 x, y; P_pos(c, l, i, &x, &y); return x; }
/* the pad held in frame i of line l */
static u16 P_pad(const Cpu *c, int l, int i) {
    if (c->pl) {
        const VsrpLine *n = &c->pl[l];
        const u8 *r = &c->rn[n->r0 * 2u];
        Cur *q = c->q;
        if (q->rl != l || i < q->r0 || i >= q->r1) {
            int k, at;
            if (q->rl == l && i >= q->r1 && i < q->r1 + 64) { k = q->rn; at = q->r0; }
            else if (q->rl == l && i < q->r0 && i >= q->r0 - 64) {
                k = q->rn; at = q->r0;
                while (at > i && k > 0) { k--; at -= r[k * 2 + 1]; }
            } else {
                int lo = 0, hi = (n->nr + VSRP_RB - 1) / VSRP_RB - 1;
                while (lo < hi) {
                    int m = (lo + hi + 1) >> 1;
                    if (c->rb[n->rb + m] <= i) lo = m; else hi = m - 1;
                }
                k = lo * VSRP_RB; at = c->rb[n->rb + lo];
            }
            while (k + 1 < n->nr && at + r[k * 2 + 1] <= i) { at += r[k * 2 + 1]; k++; }
            q->rl = l; q->rn = k; q->r0 = at; q->r1 = at + r[k * 2 + 1];
            q->pad = c->pv[r[k * 2]];
        }
        return q->pad;
    }
    return c->pt[c->ln[l].first + (u32)i].pad;
}

/* ------------------------------------------------------------------ the rival's path */
static void rv_knot(Cpu *c, int f, s32 x, s32 y) {
    RvKnot *k = &c->rv->k[c->rvk++ & (RV_N - 1)];
    k->f = (u16)f; k->x = (u16)x; k->y = (u16)y;
}
static void rv_add(Cpu *c, s32 x, s32 y, u16 pad) {
    int n = c->rvn;
    if (n == 0) { rv_knot(c, 0, x, y); c->rldx = c->rldy = 0; }
    else {
        s32 dx = x - c->rlx, dy = y - c->rly;
        int last = c->rv->k[(c->rvk - 1) & (RV_N - 1)].f;
        /* (the knot goes to the point before a bend) */
        if (last < n - 1 && (n - 1 - last >= RV_STEP || DCP_ABS(dx - c->rldx) > RV_BEND || DCP_ABS(dy - c->rldy) > RV_BEND))
            rv_knot(c, n - 1, c->rlx, c->rly);
        c->rldx = dx; c->rldy = dy;
    }
    c->rlx = x; c->rly = y;
    if (c->rvr == 0 || c->rv->r[(c->rvr - 1) & (RV_N - 1)].pad != pad) {
        RvRun *r = &c->rv->r[c->rvr++ & (RV_N - 1)];
        r->f = (u16)n; r->pad = pad;
    }
    c->rvn++;
    c->qr->l = c->qr->rl = -1;   /* (its last segment and run grow) */
}
/* the oldest frame still held */
static int rv_lo(const Cpu *c) {
    int a = c->rvk > RV_N ? c->rv->k[c->rvk & (RV_N - 1)].f : 0;
    int b = c->rvr > RV_N ? c->rv->r[c->rvr & (RV_N - 1)].f : 0;
    return a > b ? a : b;
}
static void rv_segment(const Cpu *c, int sg) {
    const RvKnot *k = &c->rv->k[sg & (RV_N - 1)], *e = &c->rv->k[(sg + 1) & (RV_N - 1)];
    Cur *q = c->qr;
    s32 x1, y1;
    int dt;
    q->l = 0; q->sg = sg; q->i0 = k->f; q->x0 = k->x; q->y0 = k->y;
    if (sg + 1 < c->rvk) { q->i1 = e->f; x1 = e->x; y1 = e->y; }
    else { q->i1 = c->rvn - 1; x1 = c->rlx; y1 = c->rly; }
    dt = q->i1 - q->i0;
    if (dt > 0) { q->sx = ((x1 - q->x0) * 4096) / dt; q->sy = ((y1 - q->y0) * 4096) / dt; }
    else q->sx = q->sy = 0;
}
/* the rival's position after its frame i */
static void rv_pos(const Cpu *c, int i, s32 *x, s32 *y) {
    Cur *q = c->qr;
    if (q->l != 0 || i < q->i0 || i > q->i1) {
        if (q->l == 0 && i > q->i1 && i <= q->i1 + RV_STEP) {
            while (i > q->i1 && q->sg + 1 < c->rvk) rv_segment(c, q->sg + 1);
        } else {
            int lo = c->rvk > RV_N ? c->rvk - RV_N : 0, hi = c->rvk - 1;
            while (lo < hi) {
                int m = (lo + hi + 1) >> 1;
                if (c->rv->k[m & (RV_N - 1)].f <= i) lo = m; else hi = m - 1;
            }
            rv_segment(c, lo);
        }
    }
    *x = q->x0 + ((q->sx * (i - q->i0)) >> 12);
    *y = q->y0 + ((q->sy * (i - q->i0)) >> 12);
}
static s32 rv_x(const Cpu *c, int i) { s32 x, y; rv_pos(c, i, &x, &y); return x; }
static u16 rv_pad(const Cpu *c, int i) {
    int lo = c->rvr > RV_N ? c->rvr - RV_N : 0, hi = c->rvr - 1;
    while (lo < hi) {
        int m = (lo + hi + 1) >> 1;
        if (c->rv->r[m & (RV_N - 1)].f <= i) lo = m; else hi = m - 1;
    }
    return c->rv->r[lo & (RV_N - 1)].pad;
}

int vs_cpu_begin(int who, const void *route, u32 route_size, u32 seed, int skill) {
    Cpu *c = &C[who & 1];
    const VsRouteHeader *h = (const VsRouteHeader *)route;
    free_path(c);
    memset(c, 0, sizeof *c);
    c->seed = seed;
    c->rng = seed ? seed : 1;
    c->skill = skill;
    c->ridx = -1;
    c->ban = -1;
    c->rw_l = -1;
    c->q = &s_cur[who & 1][0]; c->qr = &s_cur[who & 1][1];
    c->q->l = c->q->rl = c->qr->l = c->qr->rl = -1;
    c->delay = 0;   /* (a reaction delay at GO would shift the objects' timing against the line: none) */
    c->tl = -1;
    c->best_rem = 0x7fffffff;
    if (h != NULL && route_size >= sizeof *h && !memcmp(h->magic, "VSRT", 4) && h->version == VS_ROUTE_VERSION &&
        h->nlines > 0 && h->nlines <= VS_ROUTE_MAX_LINES && h->points > 1 && h->points <= 0x400000 &&
        route_size >= sizeof *h + h->nlines * sizeof(VsRouteLine) + h->points * sizeof(VsRoutePoint)) {
        int i, ok = 1;
        c->ln = (const VsRouteLine *)(h + 1);
        c->pt = (const VsRoutePoint *)(c->ln + h->nlines);
        c->nl = h->nlines; c->n = (int)h->points;
        for (i = 0; i < c->nl; i++)
            if (c->ln[i].count == 0 || c->ln[i].first + c->ln[i].count > h->points) ok = 0;
        if (!ok) { c->ln = NULL; c->pt = NULL; c->nl = c->n = 0; }
    } else if (h != NULL && route_size >= sizeof(VsrpHeader) && !memcmp(h->magic, "VSRP", 4)) {
        const VsrpHeader *v = (const VsrpHeader *)route;
        if (v->version == VSRP_VERSION && v->nlines > 0 && v->nlines <= VSRP_MAX_LINES &&
            route_size >= sizeof *v + v->nlines * sizeof(VsrpLine) + v->nkb * sizeof(VsrpKBlock) + v->nrb * 2u +
                          v->nknots * 4u + v->nruns * 2u + v->npads * 2u) {
            int i;
            c->pl = (const VsrpLine *)(v + 1);
            c->kb = (const VsrpKBlock *)(c->pl + v->nlines);
            c->kn = (const u32 *)(c->kb + v->nkb);
            c->rb = (const u16 *)(c->kn + v->nknots);
            c->pv = c->rb + v->nrb;
            c->rn = (const u8 *)(c->pv + v->npads);
            c->nl = v->nlines; c->xbits = v->xbits;
            for (i = 0; i < c->nl; i++) c->n += c->pl[i].count;
        }
    }
    c->incomplete = c->nl && ((c->pl ? ((const VsrpHeader *)route)->flags : h->flags) & VSR_INCOMPLETE);
    c->rvcap = RV_MAX;
#if defined(SRUSH_PS1) && defined(__mips__)
    c->rv = who & 1 ? &s_rv : (RvPath *)malloc(sizeof(RvPath));
#else
    c->rv = (RvPath *)malloc(sizeof(RvPath));
#endif
    if (!c->rv) c->rvcap = 0;
    c->st.line_len = c->nl ? l_count(c, 0) : 0;
    return c->nl ? 0 : -1;
}
void vs_cpu_end(int who) { free_path(&C[who & 1]); }
const VsCpuStats *vs_cpu_stats(int who) { return &C[who & 1].st; }

/* ------------------------------------------------------------------ senses */
static u32 layer(const DcPlayer *p) { return (p->obj_flags & 1) | RLVL_Q_SKIP_TOP; }
static s32 wall_dist(const DcPlayer *p, s32 x, s32 y, int dir) {
    return dcp_probe_long(x, y, layer(p), dir > 0 ? RLVL_DIR_RIGHT : RLVL_DIR_LEFT, NULL, NULL);
}
/* frames to the goal from frame k of line l */
static s32 left(const Cpu *c, int l, int k) { return (s32)l_count(c, l) - k + l_rest(c, l); }
/* the position before frame k of line l (k = 0: the line's start) */
static void before(const Cpu *c, int l, int k, s32 *x, s32 *y) {
    if (k > 0) P_pos(c, l, k - 1, x, y);
    else if (c->pl) { *x = c->pl[l].sx; *y = c->pl[l].sy; }
    else { *x = c->ln[l].sx; *y = c->ln[l].sy; }
}
static s32 sq(s32 dx, s32 dy) {
    if (dx < -4000 || dx > 4000 || dy < -4000 || dy > 4000) return 0x7fffffff;
    return dx * dx + dy * dy;
}
/* packed line l at the position before frame i (> 0): no position of its segment is nearer than this (squared) */
VSC_HOT static s32 seg_floor(const Cpu *c, int l, int i, s32 x, s32 y) {
    const Cur *q = c->q;
    s32 xa, xb, ya, yb, dt;
    cur_seek(c, l, i - 1);
    dt = q->i1 - q->i0;
    xa = q->x0; xb = xa + ((q->sx * dt) >> 12);
    ya = q->y0; yb = ya + ((q->sy * dt) >> 12);
    if (xa > xb) { s32 t = xa; xa = xb; xb = t; }
    if (ya > yb) { s32 t = ya; ya = yb; yb = t; }
    return sq(x < xa - 1 ? xa - 1 - x : x > xb + 1 ? x - xb - 1 : 0, y < ya - 1 ? ya - 1 - y : y > yb + 1 ? y - yb - 1 : 0);
}
/* on line l: the frame to play next from (x, y), around the expected one (time goes on: a cost per
 * frame away from it, so standing still or a loop does not lose the place) */
VSC_HOT static int track(const Cpu *c, int l, int expect, s32 x, s32 y, s32 *dist2) {
    int i, sg = -1, lo = expect - WIN_BACK, hi = expect + WIN_AHEAD, best = -1, cnt = l_count(c, l);
    s32 bc = 0x7fffffff, bd = 0x7fffffff;
    if (lo < 0) lo = 0;
    if (hi > cnt - 1) hi = cnt - 1;
    if (c->pl && expect >= lo && expect <= hi) {
        /* a packed line is a few px off the way it was run: as long as the expected frame fits, it is that one
         * (a neighbour that looks nearer would shift the pads in time) */
        s32 px, py, d;
        before(c, l, expect, &px, &py);
        d = sq(px - x, py - y);
        if (d <= ON_PX * ON_PX) { *dist2 = d; return expect; }
    }
    /* outwards from the expected frame, as far as the frames alone cost less than the best (of equal costs the
     * earliest frame) */
    for (i = expect > hi ? hi : expect; i >= lo && 8 * (expect - i) <= bc; i--) {
        s32 px, py, d, cost;
        if (c->pl && i > 0) {   /* a segment too far away as a whole is passed over */
            cur_seek(c, l, i - 1);
            if (c->q->i0 != sg) {
                sg = c->q->i0;
                d = seg_floor(c, l, i, x, y);
                if (d == 0x7fffffff || d + 8 * (expect - i) > bc) { i = c->q->i0 + 1; continue; }
            }
        }
        before(c, l, i, &px, &py);
        d = sq(px - x, py - y);
        if (d == 0x7fffffff) continue;
        cost = d + 8 * (expect - i);
        if (cost <= bc) { bc = cost; bd = d; best = i; }
    }
    sg = -1;
    for (i = expect + 1 < lo ? lo : expect + 1; i <= hi && 8 * (i - expect) < bc; i++) {
        s32 px, py, d, cost;
        if (c->pl && i > 0) {
            cur_seek(c, l, i - 1);
            if (c->q->i0 != sg) {
                sg = c->q->i0;
                d = seg_floor(c, l, i, x, y);
                if (d == 0x7fffffff || d + 8 * (i - expect) >= bc) { i = c->q->i1 + 1; continue; }
            }
        }
        before(c, l, i, &px, &py);
        d = sq(px - x, py - y);
        if (d == 0x7fffffff) continue;
        cost = d + 8 * (i - expect);
        if (cost < bc) { bc = cost; bd = d; best = i; }
    }
    *dist2 = bd;
    return best;
}
/* line l failed near (x, y) (the CPU got stuck on it there): not taken here for a while */
static int failed_here(const Cpu *c, int l, s32 x, s32 y) {
    int i;
    for (i = 0; i < c->nfail; i++)
        if (c->fail[i].l == l && c->t < c->fail[i].until && DCP_ABS(c->fail[i].x - x) < FAIL_PX && DCP_ABS(c->fail[i].y - y) < FAIL_PX)
            return 1;
    return 0;
}
static void add_fail(Cpu *c, int l, s32 x, s32 y) {
    int i, o = 0;
    for (i = 0; i < c->nfail; i++) if (c->fail[i].until < c->fail[o].until) o = i;   /* the oldest goes */
    i = c->nfail < NFAIL ? c->nfail++ : o;
    c->fail[i].l = (s16)l; c->fail[i].x = (s16)x; c->fail[i].y = (s16)y; c->fail[i].until = c->t + FAIL_T;
}
/* integer square root (values below 2^22) */
static s32 isqrt(s32 v) {
    s32 r = 0, b = 1 << 20;
    while (b > v) b >>= 2;
    for (; b != 0; b >>= 2) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
    }
    return r;
}
/* any line: the point within r px with the least time left to the goal (distance counted as time, about 4 px a
 * frame); *line / *k: the frame to play next */
typedef struct Join { s32 x, y, r, now, best, d2; int l, i, a; } Join;
static s32 time_apart(s32 dt) { return (dt > 1200 ? 1200 : dt) / 4; }
/* a packed line in one search: its points, the frames to the goal from its frame 0, the search's time on its clock */
typedef struct JoinLine { s32 cnt, rem, v; } JoinLine;
/* no point of the line from a0 to a1 inside the box is nearer than this and costs less (-1: none is within reach) */
static inline __attribute__((always_inline)) s32 join_floor(const Join *j, const JoinLine *n, int a0, int a1, s32 x0, s32 x1, s32 y0, s32 y1) {
    s32 dx = x0 > j->x ? x0 - j->x : x1 < j->x ? j->x - x1 : 0, dy = y0 > j->y ? y0 - j->y : y1 < j->y ? j->y - y1 : 0;
    s32 v = n->v, dt;
    int i0 = a0 + 1 < n->cnt ? a0 + 1 : n->cnt - 1, i1 = a1 + 1 < n->cnt ? a1 + 1 : n->cnt - 1;
    if (dx != 0 && dy != 0 && dx * dx + dy * dy > j->r * j->r) return -1;   /* (both are at most r here) */
    dt = v < i0 ? i0 - v : v > i1 ? v - i1 : 0;
    return n->rem - i1 + (dx > dy ? dx : dy) / 4 + time_apart(dt);
}
/* (the points come in any order: of equal costs the first line's earliest point is the one) */
VSC_HOT static void join_point(const Cpu *c, Join *j, int l, int a, s32 px, s32 py) {
    s32 d, cost, dt;
    int i, cnt = l_count(c, l);
    i = a + 1;                                                 /* the point is the position before frame i */
    if (i >= cnt) i = cnt - 1;
    /* + the time apart: the line's pads were found in the world as it was at its own time (objects
     * move on the race clock), a line made at about this time fits the world as it is now */
    dt = j->now - (l_t0(c, l) + i);
    if (dt < 0) dt = -dt;
    cost = left(c, l, i) + time_apart(dt);
    if (cost > j->best) return;
    d = sq(px - j->x, py - j->y);
    if (d > j->r * j->r) return;
    cost += isqrt(d) / 4;
    if (cost < j->best || (cost == j->best && (l < j->l || (l == j->l && a < j->a)))) {
        j->best = cost; j->l = l; j->i = i; j->a = a; j->d2 = d;
    }
}
/* one block of a packed line (its points as join_point takes them, what is the same for a line or a search kept) */
VSC_HOT static void join_block(const Cpu *c, Join *j, int l, int b) {
    const VsrpLine *n = &c->pl[l];
    const u32 *kn = &c->kn[n->k0 + (u32)(b * VSRP_KB)];
    const s32 x = j->x, y = j->y, r = j->r, rr = r * r, xl = x - r, xr = x + r, yl = y - r, yr = y + r;
    const JoinLine ln = { n->count, (s32)n->count + n->rest, j->now - (s32)n->t0 };
    int sg, last = n->nk - 1 - b * VSRP_KB, end = last < VSRP_KB ? last : VSRP_KB, at = c->kb[n->kb + b].at;
    s32 xb = kn_x(c, kn[0]), yb = kn_y(c, kn[0]);
    if (last == 0) join_point(c, j, l, at, xb, yb);
    for (sg = 0; sg < end; sg++) {
        int dt = s_dt[*kn++ >> 27], e = at + dt, a = at;
        s32 xa = xb, ya = yb, x0, x1, y0, y1, least;
        xb = kn_x(c, kn[0]); yb = kn_y(c, kn[0]);
        x0 = xa; x1 = xb; y0 = ya; y1 = yb;
        if (x0 > x1) { x0 = xb; x1 = xa; }
        if (y0 > y1) { y0 = yb; y1 = ya; }
        at = e;
        if (x0 > xr || x1 < xl || y0 > yr || y1 < yl) continue;
        least = join_floor(j, &ln, a, e, x0, x1, y0, y1);
        if (least < 0 || least > j->best) continue;
        if (sg + 1 == last) join_point(c, j, l, e, xb, yb);
        {
            const s32 sx = ((xb - xa) * 4096) / dt, sy = ((yb - ya) * 4096) / dt;
            s32 ox = sx * dt, oy = sy * dt;
            int first = a;
            /* from the last point back: it has the least time left, so the others are mostly passed over */
            for (a = e - 1; a >= first; a--) {
                s32 dx, dy, d, cost, t;
                int i;
                ox -= sx; oy -= sy;
                dx = xa + (ox >> 12) - x; dy = ya + (oy >> 12) - y;
                if ((u32)(dx + r) > (u32)(2 * r) || (u32)(dy + r) > (u32)(2 * r)) continue;
                d = dx * dx + dy * dy;
                if (d > rr) continue;
                i = a + 1 < ln.cnt ? a + 1 : ln.cnt - 1;
                t = ln.v - i;
                cost = ln.rem - i + time_apart(t < 0 ? -t : t);
                if (dx < 0) dx = -dx;
                if (dy < 0) dy = -dy;
                if (cost + (dx > dy ? dx : dy) / 4 > j->best) continue;
                cost += isqrt(d) / 4;
                if (cost < j->best || (cost == j->best && (l < j->l || (l == j->l && a < j->a)))) {
                    j->best = cost; j->l = l; j->i = i; j->a = a; j->d2 = d;
                }
            }
        }
    }
}
VSC_HOT static int join(const Cpu *c, s32 x, s32 y, s32 r, int not_line, int *line, int *k, s32 *dist2) {
    Join j;
    int l, a, nb = 0;
    struct { s32 least; s16 l, b; } blk[JOIN_BLOCKS];   /* the blocks within reach, the cheapest first */
    j.x = x; j.y = y; j.r = r; j.now = (s32)g_dcp_world.frame; j.best = 0x7fffffff; j.l = -1; j.i = j.a = 0; j.d2 = 0;
    for (l = 0; l < c->nl; l++) {
        if (l == not_line || failed_here(c, l, x, y)) continue;
        if (!c->pl) {
            for (a = 0; a < l_count(c, l); a++) {
                s32 px, py;
                P_pos(c, l, a, &px, &py);
                if (DCP_ABS(px - x) <= r && DCP_ABS(py - y) <= r) join_point(c, &j, l, a, px, py);
            }
        } else {
            const VsrpLine *n = &c->pl[l];
            const VsrpKBlock *kb = &c->kb[n->kb];
            const JoinLine ln = { n->count, (s32)n->count + n->rest, j.now - (s32)n->t0 };
            const s32 xl = x - r, xr = x + r, yl = y - r, yr = y + r;
            int b, q, nkb = (n->nk + VSRP_KB - 1) / VSRP_KB;
            for (b = 0; b < nkb; b++, kb++) {
                s32 least;
                if (kb->x0 > xr || kb->x1 < xl || kb->y0 > yr || kb->y1 < yl) continue;
                least = join_floor(&j, &ln, kb->at, b + 1 < nkb ? kb[1].at : (int)n->count, kb->x0, kb->x1, kb->y0, kb->y1);
                if (least < 0) continue;
                if (nb == JOIN_BLOCKS) {   /* full: the dearest is looked at now */
                    if (least >= blk[nb - 1].least) { join_block(c, &j, l, b); continue; }
                    nb--;
                    join_block(c, &j, blk[nb].l, blk[nb].b);
                }
                for (q = nb++; q > 0 && blk[q - 1].least > least; q--) blk[q] = blk[q - 1];
                blk[q].least = least; blk[q].l = (s16)l; blk[q].b = (s16)b;
            }
        }
    }
    for (a = 0; a < nb && blk[a].least <= j.best; a++) join_block(c, &j, blk[a].l, blk[a].b);
    *line = j.l;
    if (j.l < 0) return 0;
    *k = j.i; *dist2 = j.d2;
    return 1;
}
/* the rival's path: the position before its frame k */
static void rv_before(const Cpu *c, int k, s32 *x, s32 *y) {
    if (k <= 0) { *x = c->rvx; *y = c->rvy; }
    else rv_pos(c, k - 1, x, y);
}
/* on the rival's path: the frame to play next around the expected one (as track) */
static int rv_track(const Cpu *c, int expect, s32 x, s32 y, s32 *dist2) {
    int i, lo = expect - WIN_BACK, hi = expect + WIN_AHEAD, best = -1, old = rv_lo(c);
    s32 bc = 0x7fffffff, bd = 0x7fffffff;
    if (old > 0) old++;
    if (lo < old) lo = old;
    if (hi > c->rvn - 1) hi = c->rvn - 1;
    for (i = expect > hi ? hi : expect; i >= lo && 8 * (expect - i) <= bc; i--) {
        s32 px, py, d, cost;
        rv_before(c, i, &px, &py);
        d = sq(px - x, py - y);
        if (d == 0x7fffffff) continue;
        cost = d + 8 * (expect - i);
        if (cost <= bc) { bc = cost; bd = d; best = i; }
    }
    for (i = expect + 1 < lo ? lo : expect + 1; i <= hi && 8 * (i - expect) < bc; i++) {
        s32 px, py, d, cost;
        rv_before(c, i, &px, &py);
        d = sq(px - x, py - y);
        if (d == 0x7fffffff) continue;
        cost = d + 8 * (i - expect);
        if (cost < bc) { bc = cost; bd = d; best = i; }
    }
    *dist2 = bd;
    return best;
}
/* the rival's path: the furthest point it has been to within r px (the most progress), at least 2 s
 * behind the rival (so there is a way on to follow) */
static int rv_join(const Cpu *c, s32 x, s32 y, s32 r, s32 *dist2) {
    int sg, i, end = c->rvn - 120, old = c->rvk > RV_N ? c->rvk - RV_N : 0, lo = rv_lo(c);
    if (end < lo) return -1;
    for (sg = c->rvk - 2; sg >= old; sg--) {
        const RvKnot *a = &c->rv->k[sg & (RV_N - 1)], *b = &c->rv->k[(sg + 1) & (RV_N - 1)];
        if (a->f > end) continue;
        if ((a->x > x + r && b->x > x + r) || (a->x < x - r && b->x < x - r) ||
            (a->y > y + r && b->y > y + r) || (a->y < y - r && b->y < y - r)) continue;
        for (i = b->f < end ? b->f : end; i >= a->f && i >= lo; i--) {
            s32 px, py, d;
            rv_pos(c, i, &px, &py);
            d = sq(px - x, py - y);
            if (d <= r * r) { *dist2 = d; return i + 1; }
        }
    }
    return -1;
}

/* drop the line's boost on this stretch? (skill; never just before one of the line's jumps) */
static int skip_boost(Cpu *c, int k, int behind) {
    int s = k, i, cnt = l_count(c, c->cl);
    u32 pct;
    if (c->skill >= VSC_HARD || behind) return 0;
    while (s > 0 && (P_pad(c, c->cl, s - 1) & VSC_X)) s--;
    for (i = k; i < k + 60 && i < cnt; i++)
        if ((P_pad(c, c->cl, i) & VSC_A) && !(P_pad(c, c->cl, i > 0 ? i - 1 : 0) & VSC_A)) return 0;
    pct = hash(((u32)s + ((u32)c->cl << 16)) * 2654435761u ^ c->seed) % 100;
    return c->skill == VSC_EASY && (int)pct < 50;
}

/* ------------------------------------------------------------------ steering back to a line */
static u16 steer(Cpu *c, const DcPlayer *p, s32 tx, s32 ty) {
    s32 x = p->x >> 8, y = p->y >> 8;
    int dir = tx >= x ? 1 : -1, grounded = (p->move_flags & DCP_MF_GROUND) != 0;
    u16 h = dir > 0 ? VSC_RIGHT : VSC_LEFT;
    if (c->jump_cool > 0) c->jump_cool--;
    if (c->jump_hold > 0) { c->jump_hold--; return h | VSC_A; }
    if (grounded && c->jump_cool == 0) {
        int jump = ty < y - 40;                                                     /* the line is above */
        if (wall_dist(p, x + dir * 8, y - 4, dir) < 14 + DCP_ABS(p->gnd_vel) / 64) jump = 1;   /* a wall */
        if (jump) { c->jump_hold = 20; c->jump_cool = 30; return h | VSC_A; }
    }
    if (!grounded && p->vel_y > 0 && DCP_ABS(tx - x) > 48 && ty < y + 16 && !(c->prev & VSC_R) && !(rnd(c) & 7))
        h |= VSC_R;                                                                 /* the air action */
    return h;
}

/* the line crouches near frame k (a spin dash or a roll: a boost there would spoil it) */
static int crouch_near(const Cpu *c, int k) {
    int i;
    if (c->cl < 0 || k < 0) return 0;
    for (i = k - 12; i <= k + 12; i++)
        if (i >= 0 && i < l_count(c, c->cl) && (P_pad(c, c->cl, i) & VSC_DOWN)) return 1;
    return 0;
}

/* confusion (the rival's item turns the D-pad): like a player, after a moment, press the key that
 * now gives the wanted direction */
static u16 unconfuse(const DcPlayer *p, u16 h) {
    static const u16 keys[4] = { VSC_RIGHT, VSC_LEFT, VSC_UP, VSC_DOWN };
    u16 out = h & (u16)~0xf0, want = h & 0xf0;
    int i;
    if (p->confuse == 0 || 127 - (p->confuse & 0x7f) < 40)
        return h;
    for (i = 0; i < 4; i++) {
        u16 m = keys[i] == VSC_RIGHT ? p->map_right : keys[i] == VSC_LEFT ? p->map_left : keys[i] == VSC_UP ? p->map_up : p->map_down;
        if (want & m) out |= keys[i];
    }
    return out;
}

/* ------------------------------------------------------------------ the pad */
void vs_cpu_pad(int who, const DcPlayer *self, const DcPlayer *rival, u16 *held, u16 *pressed, u16 *released) {
    Cpu *c = &C[who & 1];
    const DcPlayer *p = self;
    s32 x = p->x >> 8, y = p->y >> 8, dist2 = 0x7fffffff;
    u16 h = 0;
    int on = 0, behind = 0, k = -1, riding = p->gimmick != NULL;
    c->t++;
    if (c->st.best_x < x) c->st.best_x = x;
    if (p->pf & DCP_PF_DEAD) {
        /* dead: after the respawn the progress counts anew (the start or a checkpoint is behind the best
         * place reached; without this the CPU takes itself for stuck 3 s after every respawn) */
        c->best_rem = 0x7fffffff; c->best_t = c->t;
        c->rec = 0; c->ru_n = 0; c->rw_l = -1; c->jump_hold = 0; c->tl = -1;
        c->stuck_n = 0;
        if (!c->was_dead) {
            /* died again near where it died before: the lines lead into it in this race (the world moved on);
             * after the respawn the rival's way is followed for 30 s. Else the lines first */
            int again = c->deaths > 0 && sq(x - c->death_x, y - c->death_y) < 640 * 640;
            c->deaths++; c->death_x = x; c->death_y = y;
            c->lost_until = again && c->rvn > 240 ? c->t + 1800 : 0;
            if (again && c->rvn > 240) c->st.follow++;
        }
        c->was_dead = 1;
        goto out;
    }
    c->was_dead = 0;
    if (c->delay > 0) { c->delay--; c->best_t = c->t; goto out; }   /* reacting to GO */
    /* the rival's path (what a player sees of it on the split screen) */
    if (rival != NULL && c->rvcap > 0 && !(rival->pf & DCP_PF_DEAD)) {
        if (c->rvn == 0) { c->rvx = rival->x >> 8; c->rvy = rival->y >> 8; }
        if (c->rvn < c->rvcap) {
            rv_add(c, rival->x >> 8, rival->y >> 8, rival->held & (u16)~VSR_RIDE);
        }
    }
    if (c->nl > 0 || c->rvn > 0) {
        int ban = (int)c->t < c->ban_until ? c->ban : -1;
        /* lost: the lines failed here twice running (an item, a knock-back, a death, an enemy, the world
         * not as the line knew it). The rival's path is a way on that works in this race: it is followed
         * (its pads replayed from the nearest place it passed, with the player's own moves) until the CPU
         * is back on a line past the trouble */
        int lost = c->t < c->lost_until && c->rvn > 0;
        if (c->nl == 0 && c->cl >= 0) c->cl = -1;   /* no lines: only the rival's path */
        if (c->cl == -2 && !lost && c->nl > 0 && (c->t & 7) == 0) {
            /* on the rival's path, not lost any more: a line here (on it, not one that failed here) is taken */
            int l2, k2;
            s32 d2;
            if (join(c, x, y, NEAR_PX, ban, &l2, &k2, &d2) && !failed_here(c, l2, x, y)) {
                c->cl = l2; c->k = k2; c->best_rem = 0x7fffffff; c->best_t = c->t;
            }
        }
        if (c->cl == -2) k = rv_track(c, c->k, x, y, &dist2);
        else if (c->nl > 0 && c->cl != ban && !failed_here(c, c->cl, x, y)) k = track(c, c->cl, c->k, x, y, &dist2);
        /* the end of a branch (it joins an earlier line there), off the line, or a banned line: another line */
        if (k < 0 || dist2 > NEAR_PX * NEAR_PX ||
            (c->cl >= 0 && k >= l_count(c, c->cl) - 1 && (l_rest(c, c->cl) > 0))) {
            int l2 = -1, k2 = 0, at_end = c->cl >= 0 && k >= 0 && k >= l_count(c, c->cl) - 1;
            s32 d2 = 0x7fffffff, dr = 0x7fffffff;
            int excl = at_end ? c->cl : ban, kr = -1;
            int got = c->nl > 0 && join(c, x, y, JOIN_PX, excl, &l2, &k2, &d2);
            /* partial lines (no way to the goal was found): the rival's path when it is near */
            if (c->rvn > 0 && (c->nl == 0 || c->incomplete || lost)) kr = rv_join(c, x, y, JOIN_PX, &dr);
            if (kr >= 0 && (!got || (c->incomplete && l2 == 0) || lost)) {
                if (c->cl != -2) { c->st.relocate++; c->best_rem = 0x7fffffff; c->best_t = c->t; }
                c->cl = -2; k = kr; dist2 = dr;
            } else if (got && (k < 0 || d2 < dist2 || excl == c->cl)) {
                if (l2 != c->cl || k2 < k - 120 || k2 > k + 240) c->st.relocate++;
                c->cl = l2; k = k2; dist2 = d2;
            }
        }
        if (c->rec == 4) {
            on = 0;   /* (going back for a run-up: the line is not played) */
        } else if (k >= 0 && c->cl >= 0) {
            int rem = (int)left(c, c->cl, k);
            c->k = k + 1 < l_count(c, c->cl) ? k + 1 : k;
            if (dist2 <= NEAR_PX * NEAR_PX && rem < c->best_rem - 4) { c->best_rem = rem; c->best_t = c->t; c->stuck_n = 0; }
            if (c->cl == 0) c->st.idx = k;
        } else if (k >= 0 && c->cl == -2) {
            c->k = k + 1 < c->rvn ? k + 1 : k;
            /* progress on the rival's path: further along it */
            if (dist2 <= NEAR_PX * NEAR_PX && -k < c->best_rem - 4) { c->best_rem = -k; c->best_t = c->t; }
        }
        on = c->rec != 4 && k >= 0 && dist2 <= NEAR_PX * NEAR_PX;
        if (rival != NULL && c->nl > 0 && (c->t & 7) == 0) {   /* the rival's place on line 0 (lines only) */
            s32 rd;
            int r = track(c, 0, c->ridx < 0 ? 0 : c->ridx, rival->x >> 8, rival->y >> 8, &rd);
            if (r >= 0 && rd < 96 * 96) c->ridx = r;
        }
        behind = c->cl == 0 && c->ridx > k + 120;   /* it is a race: no easing off behind */
    }
    /* stuck: no progress for 3 s (not while carried or waiting for a ride) -> recovery moves */
    if (c->rec == 0 && c->t - c->best_t > (riding ? 600u : 180u) && c->wait == 0) {   /* (a ride that goes nowhere: 10 s) */
        if (++c->stuck_n >= 2 && c->rvn > 240 && c->cl != -2) { c->lost_until = c->t + 600; c->st.follow++; }
        if (on && c->cl >= 0) {
            /* stuck on the line: too slow for what comes (a slope, a jump): back to an earlier point of the
             * line for a run-up, further back each try; after three tries here the line is left for a while */
            int l3 = -1, k3 = 0;
            s32 d3 = 0;
            if (c->ru_n > 0 && (k - c->ru_at > 60 || c->ru_at - k > 300)) c->ru_n = 0;
            if (c->ru_n == 0 && join(c, x, y, JOIN_PX, c->cl, &l3, &k3, &d3) && l3 != c->cl) {
                /* another line from here (a branch the route tool made for this world: the gimmick gone, the
                 * platform elsewhere): that one first, this one is not taken here for a while */
                add_fail(c, c->cl, x, y);
            } else if (c->ru_n < 2) {
                c->ru_at = c->ru_n == 0 ? k : c->ru_at;
                c->ru_l = c->cl;
                c->ru_k = c->ru_at - 90 * (c->ru_n + 1);
                if (c->ru_k < 0) c->ru_k = 0;
                c->ru_n++;
                c->rec = 4; c->rec_t = 300;
            } else {
                add_fail(c, c->cl, x, y); c->ru_n = 0;   /* the line fails here (the world is not as it was) */
            }
        } else if (c->tl >= 0) { add_fail(c, c->tl, x, y); c->tl = -1; }   /* out of reach from here */
        if (c->rec == 0) {
            c->rec = 1 + (c->rec_n % 4);
            if (c->rec == 4) c->rec = 5;   /* (4: the run-up) */
            c->rec_n++;
            c->rec_t = c->rec == 2 ? 30 + (int)(rnd(c) % 30) : c->rec == 5 ? 120 + (int)(rnd(c) % 180) : 36;
        }
        c->best_t = c->t;
        c->st.recover++;
    }
    if (on && c->rec == 0 && c->cl >= 0 && !riding && (P_pad(c, c->cl, k) & VSR_RIDE) && c->rw_l < 0) {
        /* the line rides here (ship, crane, rope, rocket...) and we are not on board: the ride went without
         * us (we came late or early). Further on the line runs into the air: wait at the boarding place */
        int b = k;
        while (b > 0 && (P_pad(c, c->cl, b - 1) & VSR_RIDE)) b--;
        if (k - b >= 6 && b > 0) { c->rw_l = c->cl; c->rw_b = b; c->rw_t = 0; }
    }
    if (c->rw_l >= 0) {
        if (riding || c->rw_t > 600 || (p->pf & DCP_PF_DEAD)) {
            if (!riding && c->rw_t > 600) add_fail(c, c->rw_l, x, y);   /* it does not come back (10 s): another way */
            if (riding) { c->cl = c->rw_l; c->k = c->rw_b; }
            c->rw_l = -1;
        } else {
            s32 bx, by;
            before(c, c->rw_l, c->rw_b, &bx, &by);
            c->rw_t++;
            c->best_t = c->t;
            c->st.off_line++;
            if (sq(bx - x, by - y) > 20 * 20 && c->rw_t < 300) h = steer(c, p, bx, by);
            else h = (c->rw_t % 180) < 4 ? VSC_A : 0;   /* at the boarding place: wait, a hop now and then */
            goto rival_check;
        }
    }
    if (on && c->rec == 0 && c->cl == -2 && rival != NULL && rival->chara != p->chara) {
        /* on the rival's path, the rival the other character (its moves are not ours: Blaze's hover,
         * Sonic's air dash): after it with our own moves, to its place 0.5 s further on */
        s32 tx, ty;
        int a = k + 30 < c->rvn ? k + 30 : c->rvn - 1;
        rv_before(c, a, &tx, &ty);
        c->st.on_line++;
        c->wait = 0; c->tl = -1;
        h = steer(c, p, tx, ty);
    } else if (on && c->rec == 0) {
        /* on the line: the pad the line used from here */
        u16 pad = c->cl == -2 ? rv_pad(c, k) : P_pad(c, c->cl, k);
        u16 pad0 = c->cl == -2 ? rv_pad(c, k > 0 ? k - 1 : 0) : P_pad(c, c->cl, k > 0 ? k - 1 : 0);
        u16 want = pad & (u16)~VSR_RIDE, edge = (u16)(want & ~pad0);
        c->st.on_line++;
        c->wait = 0; c->jump_hold = 0; c->tl = -1;
        if (k == 0) edge = want;
        /* a press we already hold: let go for a frame (buttons only: a direction let go every other frame
         * while the line waits for a press that does not take, e.g. a boost without tension, stalls the run) */
        if (edge & c->prev & VSC_BUTTONS) want &= (u16)~(edge & c->prev & VSC_BUTTONS);
        /* the line holds A from before here and we do not (we joined it, or let go): pressing it now would
         * jump where the line did not (its press was long ago, the jump done or not taken). Not pressed
         * until the line lets go and presses again; a press of the last 3 frames is still made (late) */
        if (c->cl >= 0 && k > 0 && (want & pad0 & VSC_A) && !(c->prev & VSC_A)) {
            int j = k - 1;
            while (j > 0 && k - j <= 4 && (P_pad(c, c->cl, j - 1) & VSC_A)) j--;
            if (k - j > 3) want &= (u16)~VSC_A;
        }
        if (c->cl >= 0 && (want & VSC_X) && skip_boost(c, k, behind)) want &= (u16)~VSC_X;
        h = want;
    } else if (c->rec) {
        u16 fw = VSC_RIGHT, bk = VSC_LEFT;
        if (k >= 0 && c->cl >= 0) {
            int a = k + 30 < l_count(c, c->cl) ? k + 30 : l_count(c, c->cl) - 1;
            if (P_x(c, c->cl, a) < x) { fw = VSC_LEFT; bk = VSC_RIGHT; }
        } else if (k >= 0 && c->cl == -2) {
            int a = k + 30 < c->rvn ? k + 30 : c->rvn - 1;
            if (rv_x(c, a) < x) { fw = VSC_LEFT; bk = VSC_RIGHT; }
        }
        switch (c->rec) {
        case 4: {                                                                /* run-up: back to an earlier point */
            s32 tx, ty;
            before(c, c->ru_l, c->ru_k, &tx, &ty);
            if (sq(tx - x, ty - y) <= NEAR_PX * NEAR_PX) {
                c->cl = c->ru_l; c->k = c->ru_k; c->rec_t = 1; c->best_t = c->t; c->best_rem = 0x7fffffff;
                h = 0;
            } else {
                h = steer(c, p, tx, ty);
            }
            break;
        }
        case 1: h = fw | (c->rec_t > 8 ? VSC_A : 0); break;                      /* big jump on */
        case 5: h = 0; c->best_t = c->t; break;                                  /* wait (a ride, a platform, a door
                                                                                    comes back) */
        case 2: h = c->rec_t > 10 ? bk : (u16)(fw | VSC_A); break;               /* back off, run and jump */
        default:                                                                 /* spin dash */
            h = VSC_DOWN | ((c->rec_t > 10 && (c->rec_t % 3) == 0) ? VSC_A : 0);
            if (c->rec_t <= 10) h = fw;
            break;
        }
        if (--c->rec_t <= 0) c->rec = 0;
    } else if (c->nl > 0 && k >= 0 && c->cl >= 0 && !(c->t < c->lost_until && c->rvn > 0)) {
        /* off the line (lost: to the rival's path, below). A ride ahead (ship, cargo...) that left without us: wait at its boarding place */
        int b = k;
        c->st.off_line++;
        while (b > 0 && (P_pad(c, c->cl, b - 1) & VSR_RIDE)) b--;
        if (!riding && (P_pad(c, c->cl, k) & VSR_RIDE) && b > 0 && c->wait < 3600) {
            s32 bx, by;
            before(c, c->cl, b, &bx, &by);
            if (sq(bx - x, by - y) < 96 * 96) {
                c->wait++;
                c->best_t = c->t;
                h = (c->wait % 240) < 4 ? VSC_A : 0;   /* a hop now and then */
                goto rival_check;
            }
        }
        c->wait = 0;
        /* back to the line point near with the least time left (every 8 frames, 320 px, then 1024) */
        if ((c->t & 7) == 0 || c->tl < 0) {
            int l2, k2;
            s32 d2;
            int ban = (int)c->t < c->ban_until ? c->ban : -1;
            if (join(c, x, y, 320, ban, &l2, &k2, &d2) || ((c->t & 31) == 0 && join(c, x, y, 1024, ban, &l2, &k2, &d2))) {
                int rem = (int)left(c, l2, k2) + isqrt(d2) / 4;
                c->tl = l2; c->tk = k2;
                if (rem < c->best_rem - 8) { c->best_rem = rem; c->best_t = c->t; }
            }
        }
        if (c->tl >= 0) {
            s32 tx, ty;
            before(c, c->tl, c->tk, &tx, &ty);
            h = steer(c, p, tx, ty);
        } else {
            int a = k + 40 < l_count(c, c->cl) ? k + 40 : l_count(c, c->cl) - 1;
            s32 tx, ty;
            P_pos(c, c->cl, a, &tx, &ty);
            h = steer(c, p, tx, ty);
        }
    } else {
        /* no line near: the furthest place of the rival's path within reach, else straight on */
        s32 dr;
        int kr = c->rvn > 0 && (c->nl == 0 || c->incomplete || c->t < c->lost_until) ? rv_join(c, x, y, 1024, &dr) : -1;
        c->st.off_line++;
        if (kr >= 0) {
            s32 tx, ty;
            int a = kr + 20 < c->rvn ? kr + 20 : c->rvn - 1;
            rv_before(c, a, &tx, &ty);
            h = steer(c, p, tx, ty);
            if (-kr < c->best_rem - 8) { c->best_rem = -kr; c->best_t = c->t; }
        } else {
            h = steer(c, p, x + 64, y);
        }
    }
rival_check:
    /* the rival right in front at the same height, both on the ground: boost into it (knock-back) */
    if (rival != NULL && on && !(h & VSC_A) && (p->move_flags & DCP_MF_GROUND) && (rival->move_flags & DCP_MF_GROUND) &&
        p->tension > 0x600 && (c->attack_t == 0 || c->t - c->attack_t > 240) && DCP_ABS((rival->y >> 8) - y) < 24 &&
        DCP_ABS(p->gnd_vel) >= 0x600 && !crouch_near(c, k)) {   /* (running: not from a stand, a spin dash or a roll) */
        s32 dx = (rival->x >> 8) - x;
        if (((h & VSC_RIGHT) && dx > 8 && dx < 56) || ((h & VSC_LEFT) && dx < -8 && dx > -56)) {
            if (!(h & VSC_X)) { c->st.rival_attacks++; c->attack_t = c->t; }
            h |= VSC_X;
        }
    }
    h = unconfuse(p, h);
    c->st.line = c->cl; c->st.k = k;
    c->st.rem = (on && c->cl >= 0 && c->cl < c->nl) ? (int)left(c, c->cl, k) : -1;
    if (!on && c->tl >= 0) before(c, c->tl, c->tk, &c->st.tx, &c->st.ty); else { c->st.tx = c->st.ty = -1; }
out:
    if ((h & VSC_X) && !(c->prev & VSC_X)) c->st.boosts++;
    if ((h & VSC_A) && !(c->prev & VSC_A)) c->st.jumps++;
    *held = h;
    *pressed = h & ~c->prev;
    *released = c->prev & ~h;
    c->prev = h;
}

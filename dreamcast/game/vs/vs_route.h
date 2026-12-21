/* Vs CPU racing lines (/cd/vs/zNA_C.rte; made at disc build time by vs/route/vs_route from the owner's
 * converted stages): one stage, one character. Line 0 runs from the start to the goal ring; the
 * others are branches the route tool found from places where the CPU, tested with the race's upsets
 * (items, knock-backs, missed jumps, no boost, a rival), lost the lines, and from places the search
 * reached that no line passes; a branch ends where it joins an earlier line in the same state (place,
 * way, speed), or at the goal ring. A point is the position after one frame and the pad held in that
 * frame. Little-endian. */
#ifndef SRDC_VS_ROUTE_H
#define SRDC_VS_ROUTE_H
#include "../player/dcp_types.h"

#define VS_ROUTE_VERSION 5
#define VS_ROUTE_MAX_LINES 160
#define VSR_RIDE 0x8000          /* pad bit 15 (no DS key): carried by a gimmick at this point (ship, cargo,
                                    hand, rail...) */
#define VSR_INCOMPLETE 1         /* header flags: line 0 does not reach the goal (no way was found) */
typedef struct VsRouteHeader {
    char magic[4];       /* "VSRT" */
    u16 version;
    u8 zone, act, chara; /* 0-based zone / act, 0 Sonic 1 Blaze */
    u8 flags;            /* VSR_INCOMPLETE */
    u16 nlines;
    u32 points;          /* all lines */
    u32 key;             /* generation key: the inputs (stage, objects, player data) and the simulation and
                            tool sources it was made from; vs_route -check reuses a file with the same key */
    u32 tool;            /* the search tool / follower build that made it (vs_route -check keeps a file made by
                            another tool build when the key matches; only partial ones are searched again) */
} VsRouteHeader;         /* 24 bytes */
typedef struct VsRouteLine {
    u32 first;           /* index of the line's first point */
    u32 count;           /* points */
    u32 rest;            /* frames to the goal after the last point (0: the last point reaches the goal;
                            a branch ends where it joins an earlier line, rest = that line's time left) */
    u16 sx, sy;          /* the position before the first point */
    u32 t0;              /* the race clock (frames) at the line's start: the world its pads were found in (the
                            objects move on the race clock); point i was reached at t0 + i + 1 */
} VsRouteLine;           /* 20 bytes; nlines of them follow the header */
typedef struct VsRoutePoint {
    u16 x, y;            /* px */
    u16 pad;             /* DS pad bits held this frame (vs_cpu.h VSC_*) | VSR_RIDE */
} VsRoutePoint;          /* 6 bytes */

/* The same lines packed for the PS1 (tools/ps1/pack_vsroute.py; magic "VSRP"): positions as knots with straight
 * lines between them (error at most a few px), pads as runs of a small table of values. Everything is 4-byte
 * aligned; in file order: header, lines, knot blocks, run blocks, knots, runs, pad values. */
#define VSRP_VERSION 1
#define VSRP_KB 16               /* knots per block */
#define VSRP_RB 32               /* runs per block */
#define VSRP_MAX_LINES 160
#define VSRP_DT { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, \
                  18, 20, 24, 28, 32, 36, 40, 48, 56, 64, 80, 96, 128, 160, 200, 255 }
typedef struct VsrpHeader {
    char magic[4];
    u16 version;
    u8 zone, act, chara, flags;  /* as VsRouteHeader */
    u16 nlines, npads, nkb, nrb; /* lines, pad values, knot blocks, run blocks */
    u16 xbits;                   /* a knot's bits for x (14 or 15) */
    u32 nknots, nruns;
} VsrpHeader;                    /* 28 bytes */
typedef struct VsrpLine {
    u32 t0;
    u32 k0, r0;                  /* first knot, first run */
    u16 count, rest, sx, sy;     /* as VsRouteLine */
    u16 kb, rb;                  /* first knot block, first run block */
    u16 nk, nr;                  /* knots (the first at point 0, the last at point count - 1), runs */
} VsrpLine;                      /* 28 bytes */
typedef struct VsrpKBlock {
    u16 at, x0, y0, x1, y1, pad_; /* the first knot's point; the box of the block's knots and the one after it */
} VsrpKBlock;                    /* 12 bytes */
/* knot: x / 2 (xbits) | y / 2 << xbits (27 bits in all) | step to the next knot (VSRP_DT index) << 27
 * run: pad value index (low byte), points (high byte); run block: the first run's point (u16) */
#endif

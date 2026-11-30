/* P01: the host oracle's per-tick trace, written by the route tool's replay path.
 *
 * The format is text, one line per tick, so a diff shows the first tick that diverged and the file is
 * readable without a parser:
 *
 *   # SRT1 <scenario> <stage> <chara> <rom-sha1>
 *   <tick> <rand> <x> <y> <vx> <vy> <gvel> <anim> <rings> <tension> <angle> <grav> <type> <pf> <pf2>
 *         <cam_x> <cam_y> <cam_flags> <objects> <tasks> <crc8>
 *
 * `crc8` is a CRC-32 accumulated over the rows since the last multiple of 8 ticks and reset there, so a
 * reader can check a block without the whole file. All values are what the simulation's own code sees:
 * `rand` is `g_dcp_world.rand_seed` (the player module's LCG state), the player fields come from the
 * traced `DcPlayer`, the camera from the module that follows that player, `objects` from the object
 * module's live model count. Nothing is derived or smoothed here: the fields are the state a twin must
 * reproduce (docs/ps1/oracle-fields.md).
 *
 * Usage from a tool:
 *   #include "../../../tools/ps1/oracle_trace.h"   (from dreamcast/game/vs/route/ or similar)
 *   SrTrace tr; sr_trace_open(&tr, path, scenario, stage, chara);
 *   ... per frame: sr_trace_row(&tr, tick, player, cam_x, cam_y, cam_flags, objects);
 *   sr_trace_close(&tr);
 */
#ifndef SONICRUSH_ORACLE_TRACE_H
#define SONICRUSH_ORACLE_TRACE_H

#include <stdio.h>
#include <stdint.h>
#include <string.h>

typedef struct SrTrace {
    FILE *f;
    uint32_t crc;
    int rows_in_block;
    uint32_t ticks;
    char scenario[64];
} SrTrace;

static uint32_t sr_trace_crc32(uint32_t crc, const void *data, size_t n) {
    static uint32_t table[256];
    static int ready;
    const uint8_t *p = (const uint8_t *)data;
    size_t i;
    if (!ready) {
        uint32_t k, v;
        int j;
        for (k = 0; k < 256; k++) {
            v = k;
            for (j = 0; j < 8; j++) v = (v & 1) ? 0xedb88320u ^ (v >> 1) : v >> 1;
            table[k] = v;
        }
        ready = 1;
    }
    crc = ~crc;
    for (i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static int sr_trace_open(SrTrace *t, const char *path, const char *scenario, const char *stage,
                         const char *chara, const char *rom_sha1) {
    memset(t, 0, sizeof *t);
    snprintf(t->scenario, sizeof t->scenario, "%s", scenario);
    if (path == NULL)
        return 0;
    t->f = fopen(path, "w");
    if (t->f == NULL)
        return -1;
    fprintf(t->f, "# SRT2 %s %s %s %s\n", scenario, stage, chara, rom_sha1);
    return 0;
}

/* one tick; the player is the DcPlayer the scenario follows (see dcp_player.h) */
#define sr_trace_row(t, tick, pl, cam_x_, cam_y_, cam_flags_, objects_, tasks_, rand_)                    \
    do {                                                                                              \
        char line_[256];                                                                              \
        int n_ = snprintf(line_, sizeof line_,                                                        \
                          "%u %u %d %d %d %d %d %d %d %d %u %u %u %u %u %d %d %u %u %u",                 \
                          (unsigned)(tick), (unsigned)(rand_), (pl)->x, (pl)->y, (pl)->vel_x,             \
                          (pl)->vel_y, (pl)->gnd_vel, (pl)->anim, (pl)->rings, (pl)->tension,             \
                          (unsigned)(pl)->angle, (unsigned)(pl)->grav_rot, (unsigned)(pl)->type,          \
                          (unsigned)(pl)->pf, (unsigned)(pl)->pf2, (cam_x_), (cam_y_),                     \
                          (unsigned)(cam_flags_), (unsigned)(objects_), (unsigned)(tasks_));               \
        (t)->crc = sr_trace_crc32((t)->crc, line_, (size_t)n_);                                       \
        (t)->rows_in_block++;                                                                         \
        fprintf((t)->f, "%s %08x\n", line_, (unsigned)(t)->crc);                                      \
        if ((t)->rows_in_block == 8) {                                                                \
            (t)->crc = 0;                                                                             \
            (t)->rows_in_block = 0;                                                                   \
        }                                                                                             \
        (t)->ticks++;                                                                                 \
    } while (0)

static void sr_trace_close(SrTrace *t) {
    if (t->f != NULL) {
        fclose(t->f);
        t->f = NULL;
    }
}

#endif

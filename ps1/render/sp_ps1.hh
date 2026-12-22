/* P13: the seven Special Stages (SPECIAL.OVL): the Dreamcast port's dreamcast/game/special modules behind a PS1
 * backend, sp_ps1.cpp (heap, SP.PAK, 2D) and sp3d_ps1.cpp (half-pipe, models, 3D sprites). The resident core loads the
 * overlay, gives it the merged Pack + Pool arena as its heap and runs one stage to its end
 * (docs/ports/sonic-rush/execution/p13-special-stages.md). */
#pragma once

#include <stdint.h>

extern "C" {
#include "engine/input.h"
#include "special/special.h"
}

namespace sr {

struct SpecialStats {
    uint32_t heapUsed, heapPeak, heapFails;
    uint32_t cmdsMax, sprites2dMax;
};

struct SpecialPs1Ops {
    /* flags: the emeralds owned; legend: the controller card at the intro prompt. false = data missing */
    bool (*start)(uint8_t *heapBase, uint32_t heapBytes, int stage, uint32_t flags, int language, int legend, int quota);
    int (*runFrame)(const InputState *in); /* 0 running, 1 cleared, 2 failed */
    void (*draw)();
    void (*result)(SpecialResult *out);
    void (*shutdown)();
    void (*getStats)(SpecialStats *out);
};

extern const SpecialPs1Ops *g_ps1SpecialOps;
void ps1SpecialRegister(const SpecialPs1Ops *ops);

}  // namespace sr

extern "C" void special_ovl_register(void);

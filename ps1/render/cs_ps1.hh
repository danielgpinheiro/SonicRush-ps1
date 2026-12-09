/* P15: the story cutscenes (CUTSCENE.OVL): the Dreamcast port's dreamcast/game/cutscene modules behind a PS1
 * backend (ps1/render/cs_ps1.cpp). The resident core loads the overlay, gives it the merged Pack + Pool arena as its
 * heap and runs one cutscene to its end (docs/ports/sonic-rush/execution/p15-cutscenes.md D15-1). */
#pragma once

#include <stdint.h>

extern "C" {
#include "cutscene/cutscene.h"
#include "engine/input.h"
}

namespace sr {

struct CutsceneStats {
    uint32_t heapUsed, heapPeak, heapFails;
    uint32_t vramRects, vramFails, clutFails;
    uint32_t quads, quadsMax;
    uint32_t frames;
};

struct CutscenePs1Ops {
    /* heap: the arena bytes the cutscene allocates from; csLba / csSize: CS.PAK; returnBank: the sound bank to put
     * back when the cutscene loaded its own (cutscene_set_return_bank). false = data missing (the caller goes on as
     * if the cutscene had ended at once, as the original's missing-data path). */
    bool (*start)(uint8_t *heapBase, uint32_t heapBytes, const CsStory *story, int kind, int id, int character,
                  const char *returnBank);
    int (*runFrame)(const InputState *in); /* 1 when done */
    void (*draw)();
    void (*shutdown)();
    const CsResult *(*result)();
    void (*getStats)(CutsceneStats *out);
};

extern const CutscenePs1Ops *g_ps1CutsceneOps;
void ps1CutsceneRegister(const CutscenePs1Ops *ops);

}  // namespace sr

extern "C" void cutscene_ovl_register(void);

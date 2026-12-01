/* P09 WP1: Leaf Storm stage objects (rings, springs, dash pads, item boxes, Goal Ring) from Z11/Z12.PAK. */
#pragma once
#include <stdint.h>

extern "C" {
struct DcPlayer;
}

namespace sr {

struct StageObjsState {
    uint32_t score;
    uint32_t ringsCollected;
    int32_t goalX, goalY;
    bool goalReached;
};

/* Bind RNGS and OBJS sections directly from the loaded stage RPAK (in-place, zero malloc). */
void stageObjsBind(const uint8_t *rngs, uint32_t rngsLen, const uint8_t *objs, uint32_t objsLen);

/* Reset collected/broken state for a fresh act start or respawn. */
void stageObjsReset();

/* Step collisions between player and nearby rings, springs, dash pads, item boxes, and Goal Ring. */
void stageObjsTick(DcPlayer *p, uint32_t tick);

/* Emit PS1 GPU primitives for all visible rings and stage objects into OT band 96..112. */
void stageObjsDraw(int32_t camX, int32_t camY, uint32_t tick);

const StageObjsState &stageObjsState();

}  // namespace sr

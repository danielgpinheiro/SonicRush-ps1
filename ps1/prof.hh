/* The debug builds' sampling profiler (prof.cpp, SRDEBUG prof=1). */
#pragma once
#include <stdint.h>
namespace sr {
void profStart(); /* begin counting; needs 64 KiB free in the Pack or Pool arena */
void profTable(uint8_t *p); /* the 64 KiB, where the arenas have none (the menus) */
void profStop();  /* print the counts */
}

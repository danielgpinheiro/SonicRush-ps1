/* The debug builds' sampling profiler (prof.cpp, SRDEBUG prof=1). */
#pragma once
namespace sr {
void profStart(); /* begin counting; needs 64 KiB free in the Pack or Pool arena */
void profStop();  /* print the counts */
}

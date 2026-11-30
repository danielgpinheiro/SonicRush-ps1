/*
 * Frame counters: one fixed block of words in RAM (g_srPerf) that the headless runner reads through the linker map
 * and a PERF=1 build also prints on screen. Lines are horizontal-blank periods of root counter 1 (63.56 us on NTSC,
 * 263 a field), which psyqo already runs as its time base: this file only reads it.
 *
 * PERF_SPLIT=1 (P03 WP2) adds the section timers: cpu_sim (fiber logic), cpu_2d, cpu_3d and gpu_tail (the GPU still
 * drawing the previous chain when the frame began), each in lines.
 */
#pragma once

#include <stdint.h>

namespace sr {

enum PerfWord : unsigned {
    kPfFrames,     /* frames drawn */
    kPfVsyncs,     /* vertical blanks between the last two flips (1 = 60 fps) */
    kPfSlow,       /* frames that took more than 1 vertical blank */
    kPfBuildLines, /* lines from frame() start to the chain being queued */
    kPfBuildMost,
    kPfGpuTail,      /* lines the GPU still needed for the previous chain after the flip */
    kPfGpuTailMost,
    kPfPrims,        /* primitives queued this frame */
    kPfChainWords,   /* words of primitive data queued this frame */
    kPfStackFree,    /* bytes of the main stack never written */
    kPfStackGuard,   /* 1 = the stack's guard words are overwritten */
    kPfHeapUsed,     /* bytes between the heap's start and its end */
    kPfCdKicks,      /* lost CD-ROM / DMA interrupt edges re-raised by the guard */
    kPfFiberResumes, /* the fiber's resume count (P03 WP1) */
    kPfCpuSim,       /* PERF_SPLIT: lines in the fiber (simulation) this frame */
    kPfCpu2d,        /* PERF_SPLIT: lines drawing 2D primitives */
    kPfCpu3d,        /* PERF_SPLIT: lines drawing the GTE test scene */
    kPfCount
};

/* Root counter 1. A single read can return a wrong value on hardware: read until two agree (psyqo does too). */
static inline uint16_t lines() {
    volatile uint16_t *const c = reinterpret_cast<volatile uint16_t *>(0xbf801110u);
    uint16_t a, b;
    do {
        a = *c;
        b = *c;
    } while (a != b);
    return a;
}

void perfMemory(); /* stack, heap and guard words into the block */

}  // namespace sr

extern volatile uint32_t g_srPerf[sr::kPfCount];

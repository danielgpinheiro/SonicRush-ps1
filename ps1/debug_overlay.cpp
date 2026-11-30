/* P03 WP4: see debug_overlay.h. */
#include "debug_overlay.h"

#if SR_DEBUG_OVERLAY

#include <psyqo/font.hh>
#include <psyqo/gpu.hh>
#include <psyqo/hardware/gpu.hh>
#include <psyqo/xprintf.h>

#include "gpu_chain.hh"
#include "srush.hh"
#include "platform/arena.hh"
#include "platform/perf.hh"

volatile uint32_t g_srDbgVisible = 0;

namespace {

void rect(uint32_t colour, int x, int y, int w, int h) {
    psyqo::Hardware::GPU::Data = 0x60000000u | (colour & 0xffffff);
    psyqo::Hardware::GPU::Data = ((uint32_t)(y & 0x3ff) << 16) | (uint32_t)(x & 0x3ff);
    psyqo::Hardware::GPU::Data = ((uint32_t)(h & 0x1ff) << 16) | (uint32_t)(w & 0x3ff);
}

}  // namespace

namespace sr {

void debugOverlayToggle() { g_srDbgVisible = g_srDbgVisible ? 0u : 1u; }

void debugOverlayFrame(psyqo::GPU &gpu, psyqo::FontBase &font) {
    if (!g_srDbgVisible) return;
    while ((psyqo::Hardware::GPU::Ctrl & (1u << 26)) == 0) {
    }
    rect(0x101018, 208, 8, 104, 16);
    rect(0x404050, 208, 8, 104, 1);
    rect(0x404050, 208, 23, 104, 1);
    /* fps, heap KiB, stack KiB, SPU KiB (0 until P10) as the frame's single string */
    char line[40];
    const unsigned arenaK = (g_srArena[sr::kArOverlay][sr::kAsUsed] + g_srArena[sr::kArPack][sr::kAsUsed] +
                             g_srArena[sr::kArPool][sr::kAsUsed]) >> 10;
    snprintf(line, sizeof(line), "%u %u %u %u", (unsigned)(g_srPerf[kPfVsyncs] ? 60 / g_srPerf[kPfVsyncs] : 0),
             arenaK, (unsigned)(g_srPerf[kPfStackFree] >> 10), 0u);
    const psyqo::Color white = {{.r = 0xe0, .g = 0xe0, .b = 0xe0}};
    font.printf(gpu, {{.x = 216, .y = 10}}, white, "%s", line);
    static uint32_t last;
    if (g_srFrame - last >= 60) {
        last = g_srFrame;
        printf("[PERF] f %u vs %u build %u gpu %u chain %u\n", (unsigned)g_srFrame, (unsigned)g_srPerf[kPfVsyncs],
               (unsigned)g_srPerf[kPfBuildLines], (unsigned)g_srPerf[kPfGpuTail], (unsigned)g_srChainWords);
    }
}

}  // namespace sr

#endif

/*
 * Sonic Rush -> PlayStation, shared boot state (P03).
 *
 * Everything the P03 harness reads lives in RAM words: printf from frame() is lost under psyqo, so only the boot
 * coroutine writes to the TTY. The headless runner watches these through the linker map (tools/ps1/headless.sh).
 */
#pragma once

#include <stdint.h>

#include "srbuild.h"

namespace sr {

/* Boot tests: one bit each in g_srPass / g_srFail, one cell each on screen. */
enum Test : unsigned {
    kTestArena, /* the three arenas allocate, refuse and reset */
    kTestGpu,   /* PS1DetectGpu ran; the flip-rect readback matches the reported GPU (type 0: not tested) */
    kTestCd,    /* the CD-ROM reset and the ISO parser initialized */
    kTestFtb,   /* FILES.TBL read: magic, size, CRC, SRUSH.EXE and TEST.OVL listed */
    kTestOvl,   /* TEST.OVL read through FILES.TBL, I-cache flushed, entry returns the expected word */
    kTestStack, /* the .bss stack's guard words survived and the low-water mark moved */
    kTestFiber, /* the fiber resumed at least once and its 0x5AFE57AC guard words survived */
    kTestPak,   /* P04: Z11.PAK read through FILES.TBL, CRC-checked, uploaded to VRAM and read back byte-exact */
    kTestCount
};

}  // namespace sr

extern volatile uint32_t g_srFrame, g_srBootDone, g_srPass, g_srFail, g_srPad, g_srPad2;
extern volatile uint32_t g_srDirSeeks, g_srOvlSeeks, g_srLogicTicks;
extern volatile uint32_t g_srFtbFiles, g_srOvlBytes, g_srOvlResult;
extern volatile uint32_t g_srPakBytes, g_srPakSections, g_srPakCrc, g_srPakVramCrc, g_srPakClutCrc;
extern volatile uint32_t g_srPakBgCrc, g_srPakMismatch;
extern const char g_srStamp[]; /* mkdisc.sh finds this string in the EXE */

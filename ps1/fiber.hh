/*
 * The cooperative fiber (P03 WP1): the game code's own stack as a coroutine of psyqo's frame loop (the WL4 / TMC
 * design, ports/WL4-ps1/port/ps1/wl4_fiber.*, adapted to an explicit 12 KiB array with a 0x5AFE57AC canary).
 *
 * psyqo owns the frame: the scene's frame() resumes the fiber, which runs until it yields and switches back; frame()
 * then draws and returns, psyqo flips and waits. Both sides switch only from a call, so saving the o32 callee-saved
 * state is enough (ps1/fiber_switch.S).
 */
#pragma once
#include <stdint.h>

#include "memplan.h"

namespace sr {

constexpr uint32_t kFiberStackBytes = SR_FIBER_STACK_BYTES;

enum FiberState : uint32_t { kFiberIdle, kFiberRunning, kFiberYielded, kFiberDone };

void fiberStart(int (*entry)(int, char **), int argc, char **argv); /* first resume runs entry(argc, argv) */
FiberState fiberResume();             /* run the fiber to its next yield; returns why it came back */
FiberState fiberState();
uint32_t fiberStackFree();            /* bytes of the fiber stack never written (paint scan) */
bool fiberGuardBroken();              /* the bottom guard words were overwritten */
int fiberExitStatus();                /* entry's return value once kFiberDone */

}  // namespace sr

extern volatile uint32_t g_srFiber[4]; /* resumes, yields, stack bytes free, guard broken */

/* fiber side of the switch (fiber.cpp): back to psyqo's frame loop until the next fiberResume() */
extern "C" void sr_fiberYield(void);

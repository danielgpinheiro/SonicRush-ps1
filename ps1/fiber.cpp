/*
 * The cooperative fiber (P03 WP1): see fiber.hh.
 */
#include "fiber.hh"

#include "platform/perf.hh"

extern "C" void sr_fiberSwap(uint32_t *save, const uint32_t *load); /* fiber_switch.S */

volatile uint32_t g_srFiber[4];

namespace {

constexpr uint32_t kPaint = 0x5AFE57ACu;
constexpr unsigned kGuardWords = 8;

alignas(8) uint32_t s_stack[sr::kFiberStackBytes / 4];
uint32_t s_psyqo[12], s_fiber[12];
int (*s_entry)(int, char **);
int s_argc;
char **s_argv;
int s_exit;
sr::FiberState s_state = sr::kFiberIdle;

[[noreturn]] void fiberEntry() {
    s_exit = s_entry(s_argc, s_argv);
    s_state = sr::kFiberDone;
    g_srFiber[3] = sr::kFiberDone;
    sr_fiberSwap(s_fiber, s_psyqo);
    for (;;) {
    }
}

void back(sr::FiberState why) {
    s_state = why;
    sr_fiberSwap(s_fiber, s_psyqo);
    s_state = sr::kFiberRunning;
}

}  // namespace

void sr::fiberStart(int (*entry)(int, char **), int argc, char **argv) {
    s_entry = entry;
    s_argc = argc;
    s_argv = argv;
    for (auto &w : s_stack) w = kPaint;
    s_fiber[0] = (uint32_t)(uintptr_t)&fiberEntry;                        /* ra */
    s_fiber[1] = (uint32_t)(uintptr_t)(s_stack + sizeof(s_stack) / 4 - 4); /* sp: o32 argument space */
    uint32_t gp;
    __asm__ volatile("move %0, $gp" : "=r"(gp));
    s_fiber[11] = gp; /* the program's gp */
    s_state = kFiberYielded;
    g_srFiber[2] = fiberStackFree();
}

sr::FiberState sr::fiberResume() {
    if (s_state == kFiberDone || s_state == kFiberIdle) return s_state;
    g_srFiber[0]++;
    s_state = kFiberRunning;
    sr_fiberSwap(s_psyqo, s_fiber);
    static unsigned scan;
    if ((++scan & 15) == 0) g_srFiber[2] = fiberStackFree();
    return s_state;
}

sr::FiberState sr::fiberState() { return s_state; }

uint32_t sr::fiberStackFree() {
    unsigned n = 0;
    while (n < sizeof(s_stack) / 4 && s_stack[n] == kPaint) ++n;
    return n * 4;
}

bool sr::fiberGuardBroken() {
    for (unsigned i = 0; i < kGuardWords; i++)
        if (s_stack[i] != kPaint) return true;
    return false;
}

int sr::fiberExitStatus() { return s_exit; }

/* the fiber side of the switch: the scene's frame() resumes it, the fiber comes back here */
extern "C" void sr_fiberYield(void) {
    g_srFiber[1]++;
    back(sr::kFiberYielded);
}

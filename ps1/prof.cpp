/* Debug builds: a sampling profiler (SRDEBUG prof=1). Timer 2 interrupts about 3,800 times a second and counts the
 * interrupted address in 64-byte steps over the 2 MiB; tools/ps1/prof.py names the functions from the log. The table
 * takes 64 KiB past the 2 MiB when the emulator has them (Console/Enable8MBRAM=true), or of an arena's free room. */
#include <stdint.h>
#include <psyqo/xprintf.h>

#include "common/hardware/counters.h"
#include "common/hardware/irq.h"
#include "common/hardware/hwregs.h"
#include "common/kernel/events.h"
#include "common/syscalls/syscalls.h"
#include "platform/arena.hh"
#include "psyqo/kernel.hh"
#include "prof.hh"

extern "C" void __wrap_memcpy();
extern "C" void __wrap_memset();

namespace sr {
static uint16_t *s_hist;
static volatile bool s_on;
static uint32_t s_total, s_leaf;
static bool s_hooked;

static void sample() {
    if (!s_on) return;
    /* the BIOS kernel saved the interrupted thread: process list (0x108) -> current thread block -> EPC */
    const uint32_t tcb = **reinterpret_cast<uint32_t *volatile *>(0x80000108u);
    const uint32_t epc = *reinterpret_cast<const volatile uint32_t *>(tcb + 0x88);
    /* memcpy / memset are leaves: their time goes to the caller (r31 of the saved registers) */
    const uint32_t cpy = reinterpret_cast<uint32_t>(&__wrap_memcpy), set = reinterpret_cast<uint32_t>(&__wrap_memset);
    const bool leaf = epc - cpy < 0xecu || epc - set < 0x60u;
    s_hist[((leaf ? *reinterpret_cast<const volatile uint32_t *>(tcb + 0x84) : epc) & 0x1fffff) >> 6]++;
    if (leaf) s_leaf++;
    s_total++;
}

static uint8_t *s_given;
void profTable(uint8_t *p) { s_given = p; }
void profStart() {
    s_hist = reinterpret_cast<uint16_t *>(s_given);
    if (!s_hist) { /* the emulator with 8 MiB (Console/Enable8MBRAM): the table past the console's own memory */
        volatile uint32_t *hi = reinterpret_cast<volatile uint32_t *>(0xa0600000u), *lo = reinterpret_cast<volatile uint32_t *>(0xa0000000u);
        const uint32_t keep = *lo;
        *hi = ~keep;
        if (*lo == keep && *hi == ~keep) s_hist = reinterpret_cast<uint16_t *>(0x80600000u);
        *lo = keep;
    }
    for (const ArenaKind k : {kArPack, kArPool})
        if (!s_hist && g_arena[k].room() > 65536u + 64u) s_hist = reinterpret_cast<uint16_t *>(g_arena[k].alloc(65536, 64));
    if (!s_hist) { printf("SRUSH prof: no room\n"); return; }
    for (unsigned i = 0; i < 32768; i++) s_hist[i] = 0;
    s_total = s_leaf = 0;
    if (!s_hooked) {
        s_hooked = true;
        const uint32_t ev = psyqo::Kernel::openEvent(0xf2000002, 2, EVENT_MODE_CALLBACK, []() { sample(); });
        syscall_enableEvent(ev);
        syscall_setTimerAutoAck(2, 1);
    }
    COUNTERS[2].target = 1117;
    COUNTERS[2].mode = 0x258; /* sysclk / 8, reset and interrupt at the target, repeat */
    HW_U32(0x1f801074) |= IRQ_TIMER2;
    s_on = true;
}

void profStop() {
    if (!s_on) return;
    s_on = false;
    HW_U32(0x1f801074) &= ~IRQ_TIMER2;
    printf("SRUSH prof: %u samples, %u in memcpy / memset (given to their callers)\n", (unsigned)s_total, (unsigned)s_leaf);
    unsigned n = 0;
    for (unsigned i = 0; i < 32768; i++) {
        if (!s_hist[i]) continue;
        printf("%s%x:%u", n % 12 ? " " : "PROF ", i, (unsigned)s_hist[i]);
        if (++n % 12 == 0) printf("\n");
    }
    printf("\nSRUSH prof: end\n");
}
}  // namespace sr

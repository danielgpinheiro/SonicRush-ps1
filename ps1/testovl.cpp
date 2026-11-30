/*
 * P03 WP3: the synthetic overlay (TEST.OVL). Linked at __sru_overlay_slot (overlay.ld), left out of SRUSH.EXE,
 * mastered on the disc and read back through FILES.TBL. Called only through a function pointer: resident code has
 * no relocation into it (tools/ps1/ovlgraph.py --check).
 *
 * Unity-build note: this is the only translation unit with a .testovl section, so the objcopy'd Overlay.testovl is
 * exactly this function.
 */
#include <stdint.h>

extern "C" __attribute__((section(".testovl"), used, noinline)) uint32_t sru_testOvlEntry(uint32_t x) {
    return x ^ 0x5AFE57ACu;
}

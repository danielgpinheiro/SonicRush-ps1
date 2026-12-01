/* P08/P09: Real Sonic Rush C99 gameplay core on PS1 (in-place .PAK binding + 60 Hz player sim + trace CRC). */
#pragma once
#include <stdint.h>

namespace psyqo {
class CDRomDevice;
}

namespace sr {

/* Load CORE.PAK (Z11.PAK + TRIG.BIN + PHYS.BIN) into PackArena, bind rlvl_map_t in-place,
 * run vcache self-test, and spawn Sonic at Z11's start (0x72) marker. */
bool coreStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd);

/* Step 1 tick (60 Hz) of real Sonic Rush player physics + collision + camera.
 * padButtons is the PS1 pad bitmask (or 0 in scripted parity mode). */
void coreTick(uint32_t padButtons);

/* Draw the live z11 stage at the live camera + 3D Sonic at player position (when graphics enabled). */
bool coreDraw();

extern volatile uint32_t g_srCoreOk, g_srCoreVcacheOk, g_srCoreTick, g_srCoreCrc;
extern volatile int32_t g_srCoreX, g_srCoreY, g_srCoreVx, g_srCoreVy;
extern volatile uint32_t g_srCoreSimLines, g_srCoreSimMax;

}  // namespace sr

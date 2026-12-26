/* P08/P09: Real Sonic Rush C99 gameplay core on PS1 (in-place .PAK binding + 60 Hz player sim + trace CRC). */
#pragma once
#include <stdint.h>

namespace psyqo {
class CDRomDevice;
class FontBase;
class GPU;
}

namespace sr {

/* Load TRIG.BIN, PHYS.BIN, Z11.PAK (and optional M06.PAK) into PackArena/PoolArena, bind rlvl_map_t in-place,
 * run vcache self-test, and spawn Sonic at Z11's start (0x72) marker. */
bool coreStart(const uint8_t *ftb, uint32_t files, psyqo::CDRomDevice *cd);

/* Step 1 tick (60 Hz) of real Sonic Rush player physics + collision + stage objects + camera. */
void coreTick(uint32_t padButtons, uint32_t pad2Buttons = 0);
extern uint32_t g_srPadDirect; /* pad 1 without the stick as d-pad, and the stick's x (the Special Stage) */
extern int g_srStickX;

/* Draw the live z11/z12 stage + rings/springs/objects + 3D Sonic + HUD bars. */
bool coreDraw();

void coreDebugCrc(); /* debug builds, SRDEBUG crc=N: the finished list's checksum on the TTY */

/* True during a split-screen battle: the frame is drawn and handed to the GPU before its two ticks, so that the GPU
 * works beside them out of one list arena twice the usual size */
bool coreDrawsFirst();
/* True when a 3D boss fight or a split-screen battle is actively rendering and should lock to 30 fps draw / 60 Hz logic (Gate G2). */
bool coreIsBoss30Hz();
unsigned coreSceneKind(); /* 0 loading, 1 act, 2 boss, 3 battle, 4 menus, 5 cutscene, 6 Special Stage */

/* Print HUD text strings (after chainSubmit, before flip). */
void corePrintHud(psyqo::GPU &gpu, psyqo::FontBase &font);

extern volatile uint32_t g_srCoreOk, g_srCoreVcacheOk, g_srCoreTick, g_srCoreCrc;
extern volatile int32_t g_srCoreX, g_srCoreY, g_srCoreVx, g_srCoreVy;
extern volatile uint32_t g_srCoreSimLines, g_srCoreSimMax;

}  // namespace sr

/* P17 Battle Play: the race of DC main.c's run_vs_stage (two players, two cameras, split screen, Vs CPU).
 * Everything lives at the end of ZONES.OVL (after __sru_vs_start, ps1/overlay.ld): only a race loads that part, so
 * core.cpp calls these only between startStageInternal() for a race and vsPs1End(). */
#pragma once
#include <stdint.h>

extern "C" {
#include "engine/input.h"
#include "menus/menus.h"
#include "player/dcp_player.h"
}
#include "render/stage.hh"

namespace sr {

/* the split screen: view 0 lines 0..111, the bar 112..127, view 1 lines 128..239 */
constexpr int kVsViewH = 112, kVsView1Y = 128;

enum { VS_PS1_RUN = 0, VS_PS1_OVER, VS_PS1_RESTART };

/* while the packs load, before the heap may spill into the arenas: the racing lines and the second view's tables */
bool vsPs1Load(const MenuRequest &r);
/* right after the spill begins: what else of the overlay slot a race may use */
void vsPs1HeapRoom();
/* after ui_init: every sheet a battle draws is there */
bool vsPs1UiOk();
/* the stage, player 1, objects, UI, sound and camera 1 are ready: player 2, camera 2, the rules, the CPU */
void vsPs1Start(DcPlayer *p1, const uint8_t *level);
/* one 60 Hz frame of the race: each pad's InputState (edges included) and DS keys */
int vsPs1Tick(const InputState in[2], const uint16_t held[2], const uint16_t pressed[2], const uint16_t released[2]);
void vsPs1Draw(const StagePack &stage, int fbY);
void vsPs1End(VsRaceResult *out);

extern uint32_t g_srVsRaces; /* races run since the boot (resident: the CPU's seed) */
extern int g_srVsProf; /* SRDEBUG prof=1 | 2 */
extern uint32_t g_srVsLog, g_srVsItem; /* SRDEBUG vslog=N: the race's state every N ticks (tools/ps1/vs_parity.py) */

}  // namespace sr

/* P15 build stage only: the cutscene modules whose PS1 adapters are not in yet (Ending / StaffRoll need their integer
 * twins, step 5). Each entry point says so on the console and
 * ends at once, so a DemoScript goes on to its next op. This file is removed when P15 closes (the brief's exit
 * check: no module of dreamcast/game/cutscene left out of CUTSCENE.OVL). */
#include <psyqo/xprintf.h>

#include "cutscene/cs_internal.h"

void Ending_Create(void) { printf("cutscene: Ending not on the PS1 yet (P15 step 5)\n"); }
void ExtraEnding_Create(void) { printf("cutscene: ExtraEnding not on the PS1 yet (P15 step 5)\n"); }
void StaffRoll_Create(s32 mode) { printf("cutscene: StaffRoll %d not on the PS1 yet (P15 step 5)\n", (int)mode); }
void PostStaffRoll_Start(void) { printf("cutscene: PostStaffRoll not on the PS1 yet (P15 step 5)\n"); }
BOOL Ending_IsActive(void) { return FALSE; }
void Ending_RunFrame(void) {}
void Ending_Draw(void) {}
void Ending_Kill(void) {}

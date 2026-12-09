/* P15 build stage only: the cutscene modules whose PS1 adapters are not in yet (PlayerDemo + TransformDemo need the
 * 3D path, step 4; Ending / StaffRoll need their integer twins, step 5). Each entry point says so on the console and
 * ends at once, so a DemoScript goes on to its next op. This file is removed when P15 closes (the brief's exit
 * check: no module of dreamcast/game/cutscene left out of CUTSCENE.OVL). */
#include <psyqo/xprintf.h>

#include "cutscene/cs_internal.h"

s16 gPlayerDemoId, gTransformDemoId;

void PlayerDemo_Start(void) { printf("cutscene: PlayerDemo %d not on the PS1 yet (P15 step 4)\n", gPlayerDemoId); }
BOOL PlayerDemo_IsActive(void) { return FALSE; }
void PlayerDemo_RunFrame(void) {}
void PlayerDemo_Draw(void) {}
void PlayerDemo_Kill(void) {}
u32 *PlayerDemo_Flags(void) { return NULL; }
void PlayerDemo_StopBGMForTalk(int seq) { (void)seq; }

void TransformDemo_Start(void) {
    printf("cutscene: TransformDemo %d not on the PS1 yet (P15 step 4)\n", gTransformDemoId);
}
BOOL TransformDemo_IsActive(void) { return FALSE; }
void TransformDemo_RunFrame(void) {}
void TransformDemo_Draw(void) {}
void TransformDemo_Kill(void) {}

void Ending_Create(void) { printf("cutscene: Ending not on the PS1 yet (P15 step 5)\n"); }
void ExtraEnding_Create(void) { printf("cutscene: ExtraEnding not on the PS1 yet (P15 step 5)\n"); }
void StaffRoll_Create(s32 mode) { printf("cutscene: StaffRoll %d not on the PS1 yet (P15 step 5)\n", (int)mode); }
void PostStaffRoll_Start(void) { printf("cutscene: PostStaffRoll not on the PS1 yet (P15 step 5)\n"); }
BOOL Ending_IsActive(void) { return FALSE; }
void Ending_RunFrame(void) {}
void Ending_Draw(void) {}
void Ending_Kill(void) {}

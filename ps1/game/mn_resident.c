/* Menu state that must survive MENUS.OVL reloads (review RV-39): defined here, in resident .bss, not in the overlay
 * (dreamcast/game/menus/mn_story.c declares it under __mips__). */
#include "menus/mn_internal.h"

MnGameState gGameState;
int g_mn_state_booted;

/* P11: Minimal PS1 glue helpers (all Zone 1..7 objects now live in SRUSH.EXE + ZONES.OVL!). */
#include <stdint.h>
#include "objects/obj_internal.h"
#include "ui/ui_internal.h"

/* 3D gimmick stand-in sprite suppression flag (read by ps1_spr.cpp) */
int g_ps1ModelSprites = 0;
void objects_set_model_sprites(int on) { g_ps1ModelSprites = on; }

/* UI BG helpers (title card / results BGs): solid backdrop when tcbg/cldm BG not loaded */

/* Water tint hook (PS1 reads zonefx_water_row() directly in stage.cpp & ps1_spr.cpp) */
void objects_set_water_tint(float y, uint32_t argb) { (void)y; (void)argb; }
void zfx_water_sprite_free(void) {}

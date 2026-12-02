/* P09: Stubs for Zone 2-7 object create functions (moved to ZONE2..7.OVL in P11)
 * and host-only UI BG helpers not needed in Leaf Storm (z11/z12). */
#include <stdint.h>
#include "objects/obj_internal.h"
#include "ui/ui_internal.h"

#define ZONE_STUB(fn) Obj *fn(ObjParam *a, s32 b, s32 c) { (void)a; (void)b; (void)c; return NULL; }

/* Water Palace (Zone 2) */
ZONE_STUB(Kuragen_Create)
ZONE_STUB(WaterRunTrigger_Create)
ZONE_STUB(MapObj7D_Create)
ZONE_STUB(Mine_Create)
ZONE_STUB(MapObj80_Create)
ZONE_STUB(LandUnrest_Create)
ZONE_STUB(Wheel2D_Create)
ZONE_STUB(LaunchZone_Create)
ZONE_STUB(BubbleSpawner_Create)
ZONE_STUB(WaterJet_Create)
ZONE_STUB(KuragenBomb_Create)
ZONE_STUB(Bubble_Create)
/* Mirage Road (Zone 3) */
ZONE_STUB(GmkRail_Create)
ZONE_STUB(Cargo_Create)
ZONE_STUB(Hand2d_Create)
ZONE_STUB(GmkTable_Create)
ZONE_STUB(MapObj8C_CreateByType)
ZONE_STUB(SandSlider_Create)
ZONE_STUB(Rock_Create)
ZONE_STUB(EggBishop_Create)
/* Night Carnival (Zone 4) */
ZONE_STUB(CraneSlide_Create)
ZONE_STUB(Shooter_Create)
ZONE_STUB(SwingSky_Create)
ZONE_STUB(Switch_Create)
ZONE_STUB(NeonRoute_Create)
/* Altitude Limit (Zone 5) */
ZONE_STUB(Glider_Create)
ZONE_STUB(NeedleG_Create)
ZONE_STUB(Parachute_Create)
ZONE_STUB(Saucer_Create)
ZONE_STUB(MapObj13_Create)
ZONE_STUB(DecCloudSpawner_Create)
/* Huge Crisis (Zone 6) */
ZONE_STUB(Piston_Create)
ZONE_STUB(Valve_Create)
ZONE_STUB(GmkPipe_Create)
ZONE_STUB(JetCatapult_Create)
ZONE_STUB(Crane_Create)
ZONE_STUB(CranePartED_Create)
ZONE_STUB(CranePartEE_Create)
ZONE_STUB(Steam_Create)
/* Dead Line (Zone 7) */
ZONE_STUB(Rocket_Create)
ZONE_STUB(GmkAir_Create)
ZONE_STUB(Cannon_Create)
ZONE_STUB(Swing_Create)
ZONE_STUB(Duct_Create)
ZONE_STUB(MapObj9C_Create)
/* Zone 2-7 decorations (enemy shots are already in obj_enemy2.c / obj_flapper.c) */
ZONE_STUB(DecArrow_Create)
ZONE_STUB(DecGroup41_Create)
ZONE_STUB(DecGroup45_Create)
ZONE_STUB(DecGroup4D_Create)
ZONE_STUB(DecGroup67_Create)
ZONE_STUB(DecGroup95_Create)
ZONE_STUB(DecGroupAF_Create)

/* Water Palace / Mirage / Carnival / Crisis / Altitude / Dead Line player gimmicks (P11) */
void obj_pwater_reset(void) {}
void obj_pmirage_reset(void) {}
void obj_pcarnival_reset(void) {}
void obj_paltitude_reset(void) {}
void obj_pcrisis_reset(void) {}
void obj_pdeadline_reset(void) {}
void mirage_reset(void) {}
void carnival_reset(void) {}
void altitude_reset(void) {}
void crisis_reset(void) {}
void dec_shared_reset(void) {}

void EffAirBubble_Spawn(DcPlayer *a, s32 x, s32 y, s32 c) { (void)a; (void)x; (void)y; (void)c; }
Obj *EffZakoBomb_Create(DcPlayer *arg, s16 x, s16 y) { (void)arg; (void)x; (void)y; return NULL; }
void EffSand_Create(DcPlayer *arg, s16 x, s16 y) { (void)arg; (void)x; (void)y; }
void EffShadow_Create(DcPlayer *arg) { (void)arg; }
void EffEntrance_Create(Obj *par, s32 dx, s32 dy) { (void)par; (void)dx; (void)dy; }
void Player_Action_GliderSequenceStart(DcPlayer *w, Obj *o) { (void)w; (void)o; }
void Player_Action_GliderSequenceEnd(DcPlayer *w, Obj *o) { (void)w; (void)o; }
void Player_Action_MapObj40(DcPlayer *w) { (void)w; }
void Player_State_Rocket(DcPlayer *w) { (void)w; }
void Player_UpdateUnderwater(DcPlayer *w) { (void)w; }
void objects_set_model_sprites(int on) { (void)on; }

static s16 s_switch_timers[8];
s16 *obj_switch_timers(void) { return s_switch_timers; }

/* Player_In gimmick-alive check (from obj_pwater.c, used by all zones) */
void obj_player_check_gimmick(DcPlayer *w) {
    Obj *o = (Obj *)w->gimmick;
    if (!o) return;
    if (o < &g_obj.pool[0] || o >= &g_obj.pool[OBJ_MAX]) return;
    if (!o->used || (o->h.obj_flags & 4)) w->gimmick = NULL;
}

/* UI BG helpers (title card / results BGs): solid backdrop when tcbg/cldm BG not loaded */
void ui_tcbg_load(void) {}
void ui_tcbg_free(void) {}
void ui_tcbg_draw(s32 sx, s32 sy) { (void)sx; (void)sy; }
void ui_cdbg_load(void) {}
void ui_cdbg_free(void) {}
void ui_cdbg_prefetch(void) {}
void ui_cdbg_draw(s32 unk4, s32 unk8, int win_on, int win_x2) { (void)unk4; (void)unk8; (void)win_on; (void)win_x2; }
int SaveData_GetTimeRank(int zone, int act, uint32_t time, int cur_zone, int cur_act) {
    (void)zone; (void)act; (void)time; (void)cur_zone; (void)cur_act; return 0;
}

/* Extra-zone / boss / water hooks unused in Leaf Storm */
void objects_set_water_tint(float y, uint32_t argb) { (void)y; (void)argb; }
void zfx_water_sprite_free(void) {}

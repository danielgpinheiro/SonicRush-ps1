/* P12: Per-boss overlay registration stubs (placed into each .boss<N>ovl section via ps1/overlay.ld).
 * Each overlay registers its BossPs1Ops vtable into resident boss_core.c with zero cross-overlay refs. */
#include "boss/boss_internal.h"
#include "boss/boss_final.h"
#include "boss/boss_extra.h"

#define OVL_SEC(name) __attribute__((section(name), used))

static const BossPs1Ops s_ops_b1 OVL_SEC(".boss1ovl.ro") = {
    1, boss1_load, boss1_unload, NULL, Boss1_Create, NULL, boss1_update, NULL,
    boss1_draw, boss1_destroy, NULL, boss1_state_name, boss1_hammer_pos, boss1_hammer_box_armed, NULL
};
void OVL_SEC(".boss1ovl.reg") boss1_ovl_register(void) { boss_ps1_register(&s_ops_b1); }

static const BossPs1Ops s_ops_b2 OVL_SEC(".boss2ovl.ro") = {
    2, boss2_load, boss2_unload, NULL, Boss2_Create, NULL, boss2_update, NULL,
    boss2_draw, boss2_destroy, NULL, boss2_state_name, boss2_body_pos, boss2_box_armed, NULL
};
void OVL_SEC(".boss2ovl.reg") boss2_ovl_register(void) { boss_ps1_register(&s_ops_b2); }

static const BossPs1Ops s_ops_b3 OVL_SEC(".boss3ovl.ro") = {
    3, boss3_load, boss3_unload, NULL, Boss3_Create, NULL, boss3_update, boss3_zone_script,
    boss3_draw, boss3_destroy, NULL, boss3_state_name, boss3_body_pos, boss3_box_armed, NULL
};
void OVL_SEC(".boss3ovl.reg") boss3_ovl_register(void) { boss_ps1_register(&s_ops_b3); }

static const BossPs1Ops s_ops_b4 OVL_SEC(".boss4ovl.ro") = {
    4, boss4_load, boss4_unload, NULL, Boss4_Create, NULL, boss4_update, NULL,
    boss4_draw, boss4_destroy, NULL, boss4_state_name, boss4_body_pos, boss4_box_armed, NULL
};
void OVL_SEC(".boss4ovl.reg") boss4_ovl_register(void) { boss_ps1_register(&s_ops_b4); }

static const BossPs1Ops s_ops_b6 OVL_SEC(".boss6ovl.ro") = {
    6, boss6_load, boss6_unload, NULL, Boss6_Create, NULL, boss6_update, NULL,
    boss6_draw, boss6_destroy, NULL, boss6_state_name, boss6_body_pos, boss6_box_armed, NULL
};
void OVL_SEC(".boss6ovl.reg") boss6_ovl_register(void) { boss_ps1_register(&s_ops_b6); }

static const BossPs1Ops s_ops_b7 OVL_SEC(".boss7ovl.ro") = {
    7, boss7_load, boss7_unload, NULL, Boss7_Create, NULL, boss7_update, NULL,
    boss7_draw, boss7_destroy, boss7_defeated, boss7_state_name, boss7_body_pos, boss7_box_armed, NULL
};
void OVL_SEC(".boss7ovl.reg") boss7_ovl_register(void) { boss_ps1_register(&s_ops_b7); }

static const BossPs1Ops s_ops_bf OVL_SEC(".bossfovl.ro") = {
    0xf, bossf_load, bossf_unload, bossf_init, BossF_Create, bossf_update_pre, bossf_update, bossf_zone_script,
    bossf_draw, bossf_destroy, NULL, bossf_state_name, bossf_body_pos, bossf_box_armed, bossf_set_map_width,
    bossf_blend
};
void OVL_SEC(".bossfovl.reg") bossf_ovl_register(void) { boss_ps1_register(&s_ops_bf); }

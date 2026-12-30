/*
 * P03/P11: the overlay slot (nugget's OVERLAYSCRIPT, read before ps-exe.ld).
 *
 * Two sibling overlays share the fixed top-of-RAM slot at 0x801C0000:
 *   .testovl   P03 boot self-test overlay (TEST.OVL), executed once during boot.
 *   .zonesovl  P11 Zones 2..7 object + player-gimmick code/data/bss (ZONES.OVL),
 *              loaded by coreStart() right after TEST.OVL finishes (~110 KiB),
 *              leaving the remaining ~146 KiB of OverlaySlot for resident
 *              Z*SPR.PAK + Z*GMK.PAK + transient VRAM/SPU upload scratch.
 *
 * __heap_base starts the heap at __bss_end; heapcap.ld stops it at __sru_overlay_slot.
 */
__sru_overlay_slot = 0x801C0000;
/* The shared region under it: the work arrays of the 2D stage renderer, or the 3D boss runtime (BOSSRT.OVL) in boss
 * acts, 3D cutscenes and Special Stages, which draw no 2D stage (platform/arena.cpp lowSlotBoss / lowSlotStage). */
__sru_low_slot = __sru_overlay_slot - 50K;

__heap_base = __bss_end;

SECTIONS {
    OVERLAY __sru_low_slot : NOCROSSREFS {
        .bossrtovl {
            __sru_bossrtovl_start = .;
            /* A pose calls sr::mtx43Mul (hot.ld: 908-ce0 of the 4 KiB instruction cache) for every joint. This slot's address is
             * fixed: three routines of the sky first, and the loop begins behind that range. Then what samples an animation. */
            *boss_ps1.o(.text._ZN12_GLOBAL__N_1L10skyClipTri*)
            *boss_ps1.o(.text._ZN12_GLOBAL__N_1L6faceFTE*)
            *boss_ps1.o(.text._ZN12_GLOBAL__N_1L7skyVertE*)
            *boss_ps1.o(.text._ZN12_GLOBAL__N_1L13poseHierarchy*)
            *(.text._ZN2sr6gteVecEPKlPl)
            *boss_ps1.o(.text._ZN12_GLOBAL__N_1L10sampleDani* .text._ZZN12_GLOBAL__N_1L10sampleDani* .text._ZN12_GLOBAL__N_1L7isqrt32*)
            *boss_ps1.o(.text* .rodata* .data* .sdata*)
            *limb_win.o(.text*)
            . = ALIGN(4);
            __sru_bossrtovl_end = .;
        }
        .stagework {
            __sru_stagework_start = .;
            *(.bss.stagework)
            . = ALIGN(4);
            __sru_stagework_end = .;
        }
    }
    OVERLAY __sru_overlay_slot : NOCROSSREFS {
        .testovl {
            __sru_testovl_start = .;
            KEEP(*(.testovl))
            *(.testovl.start) /* the debug build reads its options once, at the start */
            /* The texts of the SDK's assertions (function names with their arguments, 8 KiB) are there while the program
             * starts and gone afterwards: a crash later still stops with its registers, without the sentence. */
            *libpsyqo.a:cdrom-device*.o(.rodata*.str*)
            *libpsyqo.a:gpu.o(.rodata*.str*)
            *libpsyqo.a:spu.o(.rodata*.str*)
            *libpsyqo.a:kernel.o(.rodata*.str*)
            *libpsyqo.a:font.o(.rodata*.str*)
            . = ALIGN(4);
            __sru_testovl_end = .;
        }
        .zonesovl {
            __sru_zonesovl_start = .;
            *obj_water.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pwater.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_mirage.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pmirage.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            /* the little that every act calls of the zone modules below (their resets, the switch timers) */
            *obj_carnival.o(.text.carnival_reset .text.obj_switch_timers .bss.s_switch_timers)
            *obj_altitude.o(.text.altitude_reset .bss.s_mo13_part)
            *obj_crisis.o(.text.crisis_reset)
            . = ALIGN(8);
            __sru_zo_zone45 = .; /* zones 4 and 5 (and zone 7's swing sign): a race elsewhere uses the room (vs_ps1.cpp) */
            *obj_carnival.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pcarnival.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_crisis.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pcrisis.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(8);
            __sru_zo_zone67 = .; /* zones 6 and 7: likewise */
            *obj_altitude.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_paltitude.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_deadline.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *obj_pdeadline.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(8);
            __sru_zo_end = .;
            /* P17: Battle Play, read only for a race (core.cpp) */
            . = ALIGN(2048);
            __sru_vs_start = .;
            *vs_ps1.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *vs_cpu.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *vs/vs.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_zonesovl_end = .;
        }
        .boss1ovl {
            __sru_boss1ovl_start = .;
            KEEP(*boss_ovl.o(.boss1ovl.reg .boss1ovl.ro))
            *boss1.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss5.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss1ovl_end = .;
        }
        .boss2ovl {
            __sru_boss2ovl_start = .;
            KEEP(*boss_ovl.o(.boss2ovl.reg .boss2ovl.ro))
            *boss2.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss2ovl_end = .;
        }
        .boss3ovl {
            __sru_boss3ovl_start = .;
            KEEP(*boss_ovl.o(.boss3ovl.reg .boss3ovl.ro))
            *boss3.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss3ovl_end = .;
        }
        .boss4ovl {
            __sru_boss4ovl_start = .;
            KEEP(*boss_ovl.o(.boss4ovl.reg .boss4ovl.ro))
            *boss4.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss4ovl_end = .;
        }
        .boss6ovl {
            __sru_boss6ovl_start = .;
            KEEP(*boss_ovl.o(.boss6ovl.reg .boss6ovl.ro))
            *boss6.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss6ovl_end = .;
        }
        .boss7ovl {
            __sru_boss7ovl_start = .;
            KEEP(*boss_ovl.o(.boss7ovl.reg .boss7ovl.ro))
            /* code first, then what the fight changes: a talk in the fight borrows the code's place (core.cpp, bossTalk) */
            *boss7.o(.text* .rodata*)
            __sru_boss7_vars = .;
            *boss7.o(.data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_boss7ovl_end = .;
        }
        .bossfovl {
            __sru_bossfovl_start = .;
            KEEP(*boss_ovl.o(.bossfovl.reg .bossfovl.ro))
            *boss_final.o(.text* .rodata*)
            __sru_bossf_vars = .;
            *boss_final.o(.data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_bossfovl_end = .;
        }
        .bossexovl {
            __sru_bossexovl_start = .;
            *boss_extra.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss_extra_hand.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss_extra_obj.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss_extra_player.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss_extra_stage.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *boss_extra_weapon.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *bossex_ps1.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_bossexovl_end = .;
        }
        .menusovl {
            __sru_menusovl_start = .;
            *pm1.o(.text.menusovl)
            *limb_hot.o(.text.menusovl)
            *mn_ps1.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *card_ovl.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_core.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_main.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_story.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_title.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_titlemenu.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_zonemap.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_actsel.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_psel.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_options.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_timeattack.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_tryagain.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_records.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_navi.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_msgbox.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_titledemo.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_vs.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_timeselect.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *mn_results.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_menusovl_end = .;
        }
        .cutsceneovl {
            __sru_cutsceneovl_start = .;
            /* The part a talk needs, first and by itself: a talk in a boss fight reads only this (core.cpp, bossTalk) */
            *cs_ps1.o(.text* .rodata* .data* .sdata*)
            *vfs.o(.text* .rodata* .data* .sdata*)
            *cs_core.o(.text* .rodata* .data* .sdata*)
            *cs_main.o(.text* .rodata* .data* .sdata*)
            *cs_script.o(.text* .rodata* .data* .sdata*)
            *cs_talk.o(.text* .rodata* .data* .sdata*)
            *cs_sound.o(.text* .rodata* .data* .sdata*)
            . = ALIGN(4);
            __sru_cstalk_bss = .;
            *cs_ps1.o(.bss* .sbss* COMMON)
            *vfs.o(.bss* .sbss* COMMON)
            *cs_core.o(.bss* .sbss* COMMON)
            *cs_main.o(.bss* .sbss* COMMON)
            *cs_script.o(.bss* .sbss* COMMON)
            *cs_talk.o(.bss* .sbss* COMMON)
            *cs_sound.o(.bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_cstalk_end = .;
            *cs_ending.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *cs_player.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *cs_trans.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            *cs3d_ps1.o(.text* .rodata* .data* .sdata* .bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_cutsceneovl_end = .;
        }
        .specialovl {
            __sru_specialovl_start = .;
            /* What runs together for each ring and object lies together: 3 KiB a loop, inside the 4 KiB instruction cache.
             * In the files' order these pushed one another out for every object. */
            *(.text.SpecialStageObjList_Draw .text.sp_mult_run .text.sp_view_on_screen .text.sp_draw_billboard .text._ZN*newCmd*)
            *(.text.spRing)
            *(.text.SpecialStageObjList_Update .text.SpecialStage_UpdateObject* .text.SpecialStageGimmick_Unk_ov001_0230f0f4)
            *sp_model.o(.text.Model_Animate)
            *sp_sprite.o(.text.*AnimatorSprite_ProcessAnimation)
            *(.text.SpecialStage_TestCollision .text.SpecialStage_CheckGimmickCollisions)
            *sp_ps1.o(.text* .rodata* .data* .sdata*)
            /* the half-pipe: cutEdge's loop falls where sp3d_pipe has code that seldom runs */
            *sp3d_ps1.o(.text._ZN12_GLOBAL__N_1L7cutEdge*)
            *sp3d_ps1.o(.text._ZN12_GLOBAL__N_1L7viewVec* .text._ZN12_GLOBAL__N_1L5mul43*)
            *sp3d_ps1.o(.text._Z16sp3d_anim_frames* .text._Z16sp3d_joint_world* .text._Z10sp3d_begin*)
            *sp3d_ps1.o(.text._Z9sp3d_pipe*)
            *sp3d_ps1.o(.text* .rodata* .data* .sdata*)
            /* sp_math between the two: sp3d_model's loop over the limbs and spLimbDraw then use different cache lines */
            *sp_math.o(.text* .rodata* .data* .sdata*)
            *sp_limb.o(.text*)
            *sp_data.o(.text* .rodata* .data* .sdata*)
            *sp_sprite.o(.text* .rodata* .data* .sdata*)
            *sp_model.o(.text* .rodata* .data* .sdata*)
            *sp_map.o(.text* .rodata* .data* .sdata*)
            *sp_gimmick.o(.text* .rodata* .data* .sdata*)
            *sp_player.o(.text* .rodata* .data* .sdata*)
            *sp_camera.o(.text* .rodata* .data* .sdata*)
            *sp_hud.o(.text* .rodata* .data* .sdata*)
            *sp_core.o(.text* .rodata* .data* .sdata*)
            *sp_input.o(.text* .rodata* .data* .sdata*)
            *sp_audio.o(.text* .rodata* .data* .sdata*)
            *sp_ps1.o(.bss* .sbss* COMMON)
            *sp3d_ps1.o(.bss* .sbss* COMMON)
            *sp_math.o(.bss* .sbss* COMMON)
            *sp_data.o(.bss* .sbss* COMMON)
            *sp_sprite.o(.bss* .sbss* COMMON)
            *sp_model.o(.bss* .sbss* COMMON)
            *sp_map.o(.bss* .sbss* COMMON)
            *sp_gimmick.o(.bss* .sbss* COMMON)
            *sp_player.o(.bss* .sbss* COMMON)
            *sp_camera.o(.bss* .sbss* COMMON)
            *sp_hud.o(.bss* .sbss* COMMON)
            *sp_core.o(.bss* .sbss* COMMON)
            *sp_input.o(.bss* .sbss* COMMON)
            *sp_audio.o(.bss* .sbss* COMMON)
            . = ALIGN(4);
            __sru_specialovl_end = .;
        }
    }
}

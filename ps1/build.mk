# P03 per-kind build, run by ps1/Makefile from build/ps1/<KIND>/ (never directly).
# Sources are found through VPATH; objects land in this directory.

ifndef ROOT
$(error ps1/build.mk is run by ps1/Makefile)
endif

VPATH = $(ROOT)/ps1:$(ROOT)/dreamcast/game

TARGET = srush
TYPE = ps-exe

SRCS = \
main.cpp \
demo.cpp \
testovl.cpp \
libc.cpp \
fiber.cpp \
fiber_switch.S \
gpu_chain.cpp \
gpu_detect.cpp \
irq_guard.cpp \
platform/arena.cpp \
platform/cdread.cpp \
platform/pad.cpp \
platform/perf.cpp \
platform/stack.cpp \
render/loading.cpp \
render/disc_error.cpp \
render/stage.cpp \
render/bac.cpp \
render/bench.cpp

ifeq ($(MODEL_BENCH),1)
SRCS += render/pm1.cpp render/limb_hot.S render/limb_win.S render/clip.S
ifneq ($(CORE),1)
SRCS += render/modelbench.cpp
endif
endif

ifeq ($(CORE),1)
SRCS += platform/vcache.cpp game/core.cpp \
        player/dcp_math.c player/dcp_probe.c player/dcp_object.c player/dcp_player.c player/dcp_states.c
ifeq ($(MODEL_BENCH),1)
SRCS += game/vs_ps1.cpp vs/vs.c vs/vs_cpu.c render/ps1_spr.cpp game/dc_stubs.c game/mn_resident.c \
        camera/camera.c zonefx/zonefx.c \
        objects/obj_manager.c objects/obj_anim.c objects/obj_colmap.c objects/obj_rect.c \
        objects/obj_ring.c objects/obj_shared.c objects/obj_gimmicks.c objects/obj_leafstorm.c \
        objects/obj_water.c objects/obj_pwater.c objects/obj_mirage.c objects/obj_pmirage.c \
        objects/obj_carnival.c objects/obj_pcarnival.c objects/obj_crisis.c objects/obj_pcrisis.c \
        objects/obj_altitude.c objects/obj_paltitude.c objects/obj_deadline.c objects/obj_pdeadline.c \
        objects/obj_enemy.c objects/obj_enemy2.c objects/obj_flapper.c objects/obj_fx.c \
        objects/obj_peffect.c objects/obj_effects2.c objects/obj_decor.c objects/obj_palanim.c \
        objects/obj_player.c objects/obj_pgimmick.c objects/obj_vs.c \
        demo/demo.c ui/ui_state.c ui/ui_data.c ui/ui_draw.c ui/ui_bg.c ui/ui_hud.c ui/ui_titlecard.c \
        ui/ui_pause.c ui/ui_results.c ui/ui_gameover.c ui/ui_tahud.c ui/ui_enemyroom.c ui/ui_navi.c \
        render/boss_ps1.cpp render/boss_ovl.c \
        boss/boss_core.c boss/boss_camera.c boss/boss_effect.c \
        boss/boss1.c boss/boss5.c boss/boss2.c boss/boss3.c boss/boss4.c \
        boss/boss6.c boss/boss7.c boss/boss_final.c \
        boss/boss_extra.c boss/boss_extra_hand.c boss/boss_extra_obj.c \
        boss/boss_extra_player.c boss/boss_extra_stage.c boss/boss_extra_weapon.c \
        render/bossex_ps1.cpp \
        save/save.c \
        render/mn_ps1.cpp save/card_ovl.cpp \
        menus/mn_core.c menus/mn_main.c menus/mn_story.c menus/mn_title.c menus/mn_titlemenu.c \
        menus/mn_zonemap.c menus/mn_actsel.c menus/mn_psel.c menus/mn_options.c \
        menus/mn_timeattack.c menus/mn_tryagain.c menus/mn_records.c menus/mn_navi.c \
        menus/mn_msgbox.c menus/mn_titledemo.c menus/mn_vs.c menus/mn_timeselect.c menus/mn_results.c \
        render/cs_ps1.cpp platform/vfs.cpp \
        cutscene/cs_core.c cutscene/cs_main.c cutscene/cs_script.c cutscene/cs_talk.c cutscene/cs_sound.c cutscene/cs_player.c cutscene/cs_trans.c cutscene/cs_ending.c render/cs3d_ps1.cpp \
        render/sp_ps1.cpp render/sp3d_ps1.cpp render/sp_limb.S special/sp_math.c special/sp_data.c special/sp_sprite.c special/sp_model.c special/sp_map.c special/sp_gimmick.c special/sp_player.c special/sp_camera.c special/sp_hud.c special/sp_core.c special/sp_input.c special/sp_audio.c
endif
CPPFLAGS += '-DSR_COLD=__attribute__((optimize("Os")))'
CPPFLAGS += -DSRUSH_PS1 -I$(ROOT)/ps1 -I$(ROOT)/dreamcast/game -I$(ROOT)/../SonicRush_nugget/common/psxlibc
LDFLAGS += -lgcc
endif

# P03/P11: .testovl and .zonesovl live at the top-of-RAM overlay slot and are stripped from SRUSH.EXE
OVERLAYSCRIPT := $(ROOT)/ps1/overlay.ld
EXTRA_LDSCRIPT := $(ROOT)/ps1/heapcap.ld
ifeq ($(CORE),1)
ifeq ($(MODEL_BENCH),1)
OVERLAYSECTION := .testovl .bossrtovl .zonesovl .boss1ovl .boss2ovl .boss3ovl .boss4ovl .boss6ovl .boss7ovl .bossfovl .bossexovl .menusovl .cutsceneovl .specialovl
else
OVERLAYSECTION := .testovl
endif
else
OVERLAYSECTION := .testovl
endif
EXTRA_DEPS += $(OVERLAYSCRIPT) $(EXTRA_LDSCRIPT) $(ROOT)/ps1/hot.ld srbuild.h

CPPFLAGS += -I$(ROOT)/ps1 -I. -I$(ROOT)/../psxzam/include
# the P03 brief's wraps: the BIOS memcpy is 160 clk/byte (ps1/libc.cpp)
LDFLAGS += -Wl,--wrap=memcpy -Wl,--wrap=memset -Wl,--defsym,RAM_SIZE=2M
LDFLAGS += -Wl,--section-ordering-file=$(ROOT)/ps1/hot.ld

# libc.cpp's loops must not be rewritten into memcpy/memset calls (they would call the wrappers again)
libc.o: CXXFLAGS += -fno-tree-loop-distribute-patterns

ifeq ($(AUDIO),1)
SRCS += audio/spu.cpp audio/snd_out_ps1.cpp audio/xa_music.cpp audio/audio_ps1.cpp \
        sound/snd_bank.c sound/snd_drv.c sound/snd_nns.c sound/sound.c sound/sound_hooks.c sound/bgm.c
endif

ifeq ($(DEBUG_OVERLAY),1)
SRCS += debug_overlay.cpp prof.cpp
LDFLAGS += -Wl,--wrap=libc_malloc,--wrap=libc_free,--wrap=libc_realloc
endif

ifeq ($(PAK),1)
SRCS += pakprobe.cpp
endif

include $(ROOT)/../SonicRush_nugget/psyqo/psyqo.mk

# the SDK's rules follow the headers of C and C++ files, not what a .S file includes (REG-169)
render/limb_win.o: $(ROOT)/ps1/render/limb_hot.S

# Tiny hot inner-loop units compiled at -O2 (placed AFTER psyqo.mk so -O2 overrides -Os without bloating .text)
# ZONES.OVL is read in parts (overlay.ld: the battle part only for a race, a zone's part freed in a race elsewhere): each
# file keeps its own strings, or the linker merges them all into one part (REG-144: the 3D objects lost their names)
ZONES_OVL_OBJS := $(addsuffix .o,$(addprefix objects/obj_,water pwater mirage pmirage carnival pcarnival crisis pcrisis altitude paltitude deadline pdeadline)) game/vs_ps1.o vs/vs.o vs/vs_cpu.o
$(ZONES_OVL_OBJS): CPPFLAGS += -fno-merge-constants
$(ZONES_OVL_OBJS): $(ROOT)/ps1/build.mk

render/pm1.o render/stage.o objects/obj_colmap.o ui/ui_data.o player/dcp_probe.o player/dcp_object.o player/dcp_math.o objects/obj_manager.o ui/ui_draw.o objects/obj_rect.o objects/obj_ring.o render/ps1_spr.o gpu_chain.o render/sp3d_ps1.o render/sp_ps1.o special/sp_math.o special/sp_map.o special/sp_gimmick.o special/sp_player.o special/sp_camera.o special/sp_core.o special/sp_model.o special/sp_sprite.o: CPPFLAGS += -O2


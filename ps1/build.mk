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
render/stage.cpp \
render/bac.cpp \
render/bench.cpp

ifeq ($(MODEL_BENCH),1)
SRCS += render/pm1.cpp render/limb_hot.S render/clip.S
ifneq ($(CORE),1)
SRCS += render/modelbench.cpp
endif
endif

ifeq ($(CORE),1)
SRCS += platform/vcache.cpp game/core.cpp \
        player/dcp_math.c player/dcp_probe.c player/dcp_object.c player/dcp_player.c player/dcp_states.c
ifeq ($(MODEL_BENCH),1)
SRCS += render/ps1_spr.cpp game/dc_stubs.c \
        camera/camera.c zonefx/zonefx.c \
        objects/obj_manager.c objects/obj_anim.c objects/obj_colmap.c objects/obj_rect.c \
        objects/obj_ring.c objects/obj_shared.c objects/obj_gimmicks.c objects/obj_leafstorm.c \
        objects/obj_enemy.c objects/obj_enemy2.c objects/obj_flapper.c objects/obj_fx.c \
        objects/obj_peffect.c objects/obj_effects2.c objects/obj_decor.c objects/obj_palanim.c \
        objects/obj_player.c objects/obj_pgimmick.c objects/obj_vs.c \
        ui/ui_state.c ui/ui_data.c ui/ui_draw.c ui/ui_hud.c ui/ui_titlecard.c \
        ui/ui_pause.c ui/ui_results.c ui/ui_gameover.c ui/ui_tahud.c ui/ui_enemyroom.c ui/ui_navi.c
endif
CPPFLAGS += -DSRUSH_PS1 -I$(ROOT)/ps1 -I$(ROOT)/dreamcast/game -I$(ROOT)/../SonicRush_nugget/common/psxlibc
LDFLAGS += -lgcc
endif

# P03 WP3: .testovl is linked at the top-of-RAM slot and copied out as Overlay.testovl (TEST.OVL on the disc)
OVERLAYSCRIPT := $(ROOT)/ps1/overlay.ld
EXTRA_LDSCRIPT := $(ROOT)/ps1/heapcap.ld
OVERLAYSECTION := .testovl
EXTRA_DEPS += $(OVERLAYSCRIPT) $(EXTRA_LDSCRIPT) srbuild.h

CPPFLAGS += -I$(ROOT)/ps1 -I. -I$(ROOT)/../psxzam/include
# the P03 brief's wraps: the BIOS memcpy is 160 clk/byte (ps1/libc.cpp)
LDFLAGS += -Wl,--wrap=memcpy -Wl,--wrap=memset -Wl,--defsym,RAM_SIZE=2M

# libc.cpp's loops must not be rewritten into memcpy/memset calls (they would call the wrappers again)
libc.o: CXXFLAGS += -fno-tree-loop-distribute-patterns

# Hot per-frame simulation C units compiled at -O2 for locked 60 fps headroom on R3000A
player/dcp_probe.o player/dcp_player.o objects/obj_manager.o objects/obj_rect.o objects/obj_ring.o camera/camera.o: CPPFLAGS_Release = -O2

ifeq ($(AUDIO),1)
SRCS += audio/spu.cpp audio/snd_out_ps1.cpp audio/xa_music.cpp audio/audio_ps1.cpp \
        sound/snd_bank.c sound/snd_drv.c sound/snd_nns.c sound/sound.c sound/sound_hooks.c sound/bgm.c
endif

ifeq ($(DEBUG_OVERLAY),1)
SRCS += debug_overlay.cpp
LDFLAGS += -Wl,--wrap=libc_malloc,--wrap=libc_free,--wrap=libc_realloc
endif

ifeq ($(PAK),1)
SRCS += pakprobe.cpp
endif

include $(ROOT)/../SonicRush_nugget/psyqo/psyqo.mk


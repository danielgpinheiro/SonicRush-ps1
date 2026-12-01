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
debug_overlay.cpp \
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
SRCS += game/stage_objs.cpp game/hud.cpp
endif
CPPFLAGS += -DSRUSH_PS1 -I$(ROOT)/dreamcast/game -I$(ROOT)/../SonicRush_nugget/common/psxlibc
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

ifeq ($(PAK),1)
SRCS += pakprobe.cpp
endif

include $(ROOT)/../SonicRush_nugget/psyqo/psyqo.mk


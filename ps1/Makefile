# Sonic Rush -> PlayStation: the PS1 program (plan docs/ports/sonic-rush/81-sonic-rush-ps1-port-plan.md).
#
#   make -C ps1                 the release EXE + disc: build/ps1/release/{srush.ps-exe,TEST.OVL,game.bin,game.cue}
#   make -C ps1 TEST=1          test build (build/ps1/test/)
#   make -C ps1 PERF=1          measurement build (PERF_SPLIT timers on screen, build/ps1/perf/)
#   make -C ps1 DEBUG_OVERLAY=1 debug overlay build (L2+R2; a debug build: dist refuses it)
#   make -C ps1 disc            (re)master the disc for the selected kind
#   make -C ps1 dist            release disc only, checked, in build/ps1/dist/ (refuses test/perf/debug symbols)
#   make -C ps1 check           check_asm.py on the linked ELF (GTE/COP2 hazards)
#   make -C ps1 clean           remove the selected kind's build directory
#
# The disc is mastered by tools/ps1/mkdisc.sh: SYSTEM.CNF boots SRUSH.EXE; FILES.TBL is written in two mkpsxiso
# passes (a zero placeholder first, the real table from the built image second) and TEST.OVL is the overlay nugget's
# objcopy rule produced from the same link.

SHELL := /bin/bash

ROOT := $(abspath $(CURDIR)/..)
TEST ?= 0
PERF ?= 0
DEBUG_OVERLAY ?= 0
PAK ?= 0
STAGE_BENCH ?= 0
MODEL_BENCH ?= 0
CORE ?= 0
AUDIO ?= 0
AUDIO_TEST ?= 0
LIMB_ASM ?= 1
STAGE_ASM ?= 0

KIND := release
ifeq ($(TEST),1)
KIND := test
endif
ifeq ($(PERF),1)
KIND := $(KIND)perf
endif
ifeq ($(DEBUG_OVERLAY),1)
ifeq ($(KIND),release)
KIND := dbg
else
KIND := $(KIND)dbg
endif
endif
ifeq ($(PAK),1)
KIND := pakt
endif
ifeq ($(MODEL_BENCH),1)
KIND := model
ifeq ($(TEST),1)
KIND := modeltest
endif
endif
ifeq ($(STAGE_BENCH),1)
KIND := bench
ifeq ($(STAGE_ASM),0)
KIND := benchc
endif
endif
ifeq ($(BOSS),1)
KIND := boss1
endif
ifeq ($(BOSSF),1)
KIND := bossf
endif
ifeq ($(Z11M),1)
KIND := z11m
endif
ifeq ($(Z11MLOD),1)
KIND := z11mlod
endif
ifeq ($(CORE),1)
KIND := core
ifeq ($(MODEL_BENCH),1)
KIND := playz11
ifeq ($(DEBUG_OVERLAY),1)
KIND := playz11dbg
endif
ifeq ($(AUDIO_TEST),1)
KIND := audt
endif
endif
endif

OUT := $(ROOT)/build/ps1/$(KIND)
STAMP := $(shell git -C $(ROOT) rev-parse --short=8 HEAD 2>/dev/null || echo nogit)$(shell test -n "$$(git -C $(ROOT) status --porcelain -- ps1 tools/ps1 2>/dev/null)" && echo +)

.PHONY: all disc dist check clean test test-full

all:
	@mkdir -p $(OUT)/demo $(OUT)/platform $(OUT)/render $(OUT)/game $(OUT)/player $(OUT)/camera $(OUT)/zonefx $(OUT)/objects $(OUT)/ui $(OUT)/audio $(OUT)/sound $(OUT)/boss $(OUT)/menus $(OUT)/save $(OUT)/cutscene $(OUT)/vs $(OUT)/special
	@{ echo '#define SR_STAMP "$(STAMP)"'; \
	   echo '#define SR_TEST $(TEST)'; \
	   echo '#define SR_PERF $(PERF)'; \
	   echo '#define SR_DEBUG_OVERLAY $(DEBUG_OVERLAY)'; \
	   echo '#define SR_TEST_PAK $(PAK)'; \
	   echo '#define SR_STAGE_BENCH $(STAGE_BENCH)'; \
	   echo '#define SR_MODEL_BENCH $(MODEL_BENCH)'; \
	   echo '#define SR_CORE $(CORE)'; \
	   echo '#define SR_AUDIO $(AUDIO)'; \
	   echo '#define SR_AUDIO_TEST $(AUDIO_TEST)'; \
	   echo '#define SR_STAGE_ASM $(STAGE_ASM)'; \
	   echo '#define SR_LIMB_ASM $(LIMB_ASM)'; } >$(OUT)/srbuild.h.tmp
	@if cmp -s $(OUT)/srbuild.h.tmp $(OUT)/srbuild.h; then rm -f $(OUT)/srbuild.h.tmp; else mv $(OUT)/srbuild.h.tmp $(OUT)/srbuild.h; fi
	@$(MAKE) --no-print-directory -C $(OUT) -f $(ROOT)/ps1/build.mk ROOT=$(ROOT) PAK=$(PAK) CORE=$(CORE) MODEL_BENCH=$(MODEL_BENCH) AUDIO=$(AUDIO) AUDIO_TEST=$(AUDIO_TEST) STAGE_ASM=$(STAGE_ASM) LIMB_ASM=$(LIMB_ASM) DEBUG_OVERLAY=$(DEBUG_OVERLAY)
	@python3 -I $(ROOT)/tools/ps1/ovlgraph.py $(OUT)/srush.elf --check

disc: all
	@$(ROOT)/tools/ps1/mkdisc.sh $(KIND)

# The shipping game: the playz11 EXE (CORE + MODEL_BENCH + STAGE_ASM + AUDIO, no test/perf/debug) on the full
# front-end disc (playmenu). KIND=release stays the P03 skeleton.
dist:
	@$(MAKE) --no-print-directory TEST=0 PERF=0 DEBUG_OVERLAY=0 CORE=1 MODEL_BENCH=1 STAGE_ASM=1 AUDIO=1 all
	@if mipsel-none-elf-nm $(ROOT)/build/ps1/playz11/srush.elf | grep -q -e g_srDbgVisible -e g_srTestBuild -e g_srPerfBuild; then \
		echo "dist: the game EXE carries a test, perf or debug-overlay symbol"; exit 1; fi
	@$(ROOT)/tools/ps1/mkdisc.sh playmenu
	@mkdir -p $(ROOT)/build/ps1/dist
	@cp $(ROOT)/build/ps1/playmenu/game.bin $(ROOT)/build/ps1/playmenu/game.cue $(ROOT)/build/ps1/dist/
	@echo "dist: build/ps1/dist/game.bin sha256 $$(shasum -a 256 $(ROOT)/build/ps1/dist/game.bin | cut -d' ' -f1)"

check:
	@python3 $(ROOT)/../psxzam/tools/check_asm.py $(OUT)/srush.elf

# the regression tests (docs/ps1/REGRESSIONS.md): `test` on this computer in about a minute, `test-full` with the emulator
test:
	@python3 $(ROOT)/tools/ps1/regress.py fast

test-full:
	@python3 $(ROOT)/tools/ps1/regress.py full

clean:
	rm -rf $(OUT)

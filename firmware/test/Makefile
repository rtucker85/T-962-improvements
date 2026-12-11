############################################################################
# test/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Host builds of the oven application core:
#
#   make            the simulators and the unit tests
#   make test       unit tests, then every scenario in scenarios/
#   make sim        t962-sim, the HMI simulator (needs SDL2)
#   make simh       t962-simh, the headless scenario runner
#   make nxsim      t962-nxsim, the simulator for the real NuttX firmware
#   make nxsim-test run scenarios-nuttx/ against it (firmware: make sim)
#   make clean
#
############################################################################

CORE     := ../t962-apps/oven/core
BUILD    := build
VERSION  := $(shell git describe --always --dirty 2>/dev/null || echo dev)

CC       ?= cc
CFLAGS   ?= -O2 -g
CFLAGS   += -std=gnu99 -Wall -Wextra -Wshadow -Werror \
            -Iinclude -I$(CORE) -Isim -DOVEN_VERSION='"sim-$(VERSION)"'
LDLIBS   := -lm

SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null)

CORE_SRCS := $(wildcard $(CORE)/*.c)
SIM_SRCS  := sim/plant.c sim/sim.c sim/script.c
UNIT_SRCS := $(wildcard unit/*.c)

obj = $(addprefix $(BUILD)/,$(notdir $(1:.c=.o)))

CORE_OBJS := $(call obj,$(CORE_SRCS))
SIM_OBJS  := $(call obj,$(SIM_SRCS))
UNIT_OBJS := $(call obj,$(UNIT_SRCS))

vpath %.c $(CORE) sim unit

SCENARIOS := $(sort $(wildcard scenarios/*.t962))

.PHONY: all sim simh unit test nxsim nxsim-test clean

NXSIM_ELF ?= ../build/sim/nuttx/nuttx
NX_SCENARIOS := $(sort $(wildcard scenarios-nuttx/*.t962))

all: simh unit nxsim $(if $(SDL_LIBS),sim)

simh: $(BUILD)/t962-simh
sim: $(BUILD)/t962-sim
unit: $(BUILD)/unit-tests
nxsim: $(BUILD)/t962-nxsim

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: %.c $(wildcard $(CORE)/*.h sim/*.h unit/*.h) | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/main_sdl.o: sim/main_sdl.c $(wildcard $(CORE)/*.h sim/*.h) | $(BUILD)
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -c -o $@ $<

$(BUILD)/t962-simh: $(BUILD)/main_headless.o $(SIM_OBJS) $(CORE_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/t962-sim: $(BUILD)/main_sdl.o $(SIM_OBJS) $(CORE_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(SDL_LIBS) $(LDLIBS)

$(BUILD)/t962-nxsim: $(BUILD)/main_nxsim.o $(SIM_OBJS) $(CORE_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS) -lutil

$(BUILD)/unit-tests: $(UNIT_OBJS) $(SIM_OBJS) $(CORE_OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

test: unit simh
	$(BUILD)/unit-tests
	$(BUILD)/t962-simh -q $(SCENARIOS)

nxsim-test: nxsim
	$(BUILD)/t962-nxsim -q $(NXSIM_ELF) $(NX_SCENARIOS)

clean:
	rm -rf $(BUILD)

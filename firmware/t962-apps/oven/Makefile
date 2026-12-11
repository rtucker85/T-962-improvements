############################################################################
# t962-apps/oven/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
############################################################################

include $(APPDIR)/Make.defs

PROGNAME  = $(CONFIG_T962_OVEN_PROGNAME)
PRIORITY  = $(CONFIG_T962_OVEN_PRIORITY)
STACKSIZE = $(CONFIG_T962_OVEN_STACKSIZE)
MODULE    = $(CONFIG_T962_OVEN)

OVEN_VERSION := $(shell git -C $(CURDIR) describe --always --dirty 2>/dev/null)

CFLAGS += ${INCDIR_PREFIX}$(CURDIR)/core
CFLAGS += ${DEFINE_PREFIX}OVEN_VERSION=\"$(if $(OVEN_VERSION),$(OVEN_VERSION),dev)\"

MAINSRC = oven_main.c
CSRCS   = core/oven_bitmaps.c core/oven_cli.c core/oven_core.c core/oven_font.c core/oven_pid.c \
          core/oven_profile.c core/oven_safety.c core/oven_settings.c core/oven_splash.c \
          core/oven_temp.c core/oven_ui.c core/oven_util.c

include $(APPDIR)/Application.mk

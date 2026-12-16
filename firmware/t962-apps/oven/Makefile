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

# The firmware's version, then the commit it was built from (short hash,
# * if there were uncommitted changes): "1.0.0 ff99956*".  The ABOUT page
# shows it as "FW: ..." in 21 characters.

OVEN_FW_VERSION := 1.0.0
OVEN_GIT_HASH   := $(shell git -C $(CURDIR) describe --always --dirty='*' \
                     --exclude='*' 2>/dev/null)
OVEN_VERSION    := $(OVEN_FW_VERSION) $(if $(OVEN_GIT_HASH),$(OVEN_GIT_HASH),dev)

CFLAGS += ${INCDIR_PREFIX}$(CURDIR)/core
CFLAGS += ${DEFINE_PREFIX}OVEN_VERSION='"$(OVEN_VERSION)"'

MAINSRC = oven_main.c
CSRCS   = core/oven_bitmaps.c core/oven_cli.c core/oven_core.c core/oven_font.c core/oven_pid.c \
          core/oven_profile.c core/oven_safety.c core/oven_settings.c core/oven_splash.c \
          core/oven_temp.c core/oven_ui.c core/oven_util.c

include $(APPDIR)/Application.mk

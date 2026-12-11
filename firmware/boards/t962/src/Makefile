############################################################################
# boards/t962/src/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
############################################################################

include $(TOPDIR)/Make.defs

CSRCS = t962_boot.c t962_bringup.c

ifeq ($(CONFIG_ARCH_LEDS),y)
CSRCS += t962_autoleds.c
endif

include $(TOPDIR)/boards/Board.mk

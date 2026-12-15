############################################################################
# boards/t962/src/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
############################################################################

include $(TOPDIR)/Make.defs

CSRCS = t962_boot.c t962_bringup.c t962_timer.c

ifeq ($(CONFIG_ARCH_LEDS),y)
CSRCS += t962_autoleds.c
endif

ifeq ($(CONFIG_DEV_GPIO),y)
CSRCS += t962_gpio.c
endif

ifeq ($(CONFIG_INPUT_BUTTONS),y)
CSRCS += t962_buttons.c
endif

ifeq ($(CONFIG_WATCHDOG),y)
CSRCS += t962_wdt.c
endif

ifeq ($(CONFIG_T962_BOOT_UPDATE),y)
CSRCS += t962_bootupdate.c t962_bootimage.c
endif

ifeq ($(CONFIG_PWM),y)
CSRCS += t962_pwm.c
endif

ifeq ($(CONFIG_I2C),y)
CSRCS += t962_i2c.c
endif

ifeq ($(CONFIG_VIDEO_FB),y)
CSRCS += t962_lcd.c
endif

ifeq ($(CONFIG_T962_TEMP_ANALOG),y)
CSRCS += t962_adc.c
endif

ifeq ($(CONFIG_T962_ONEWIRE),y)
CSRCS += t962_onewire.c
endif

ifeq ($(CONFIG_T962_TEMP_MAX31855),y)
CSRCS += t962_sc18is602b.c
endif

ifeq ($(CONFIG_T962_TEMP),y)
CSRCS += t962_temp.c
endif

include $(TOPDIR)/boards/Board.mk

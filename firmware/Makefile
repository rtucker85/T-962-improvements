############################################################################
# firmware/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Front end for building the T-962 NuttX firmware.
#
#   make                  configure (first time) and build CONFIG, and
#                         the boot loader; writes build/t962-flash.hex and
#                         build/t962-update.bin
#   make CONFIG=<name>    use boards/t962/configs/<name> (default: bringup)
#   make reconfigure      throw away the current .config and configure again
#   make menuconfig       edit the configuration
#   make savedefconfig    write the configuration back to its defconfig
#   make size             flash and RAM use of the last build
#   make flash            program the boot loader and the firmware over
#                         the ISP serial port, with lpc21isp
#   make update           load the firmware through the boot loader, over
#                         the console port (no ISP link)
#   make update-boot      have the running firmware install the boot
#                         loader built into it (after make update)
#   make bootloader       the boot loader alone (bootloader/build)
#   make clean|distclean
#
#   make sim              the oven firmware for NuttX's PC target, in
#                         build/sim (git worktrees of nuttx and apps, so
#                         the board build here is untouched)
#   make sim-test         run the scenarios against it
#
############################################################################

CONFIG      ?= bringup
NUTTX       := nuttx
APPS        := apps
BOARD_DIR   := boards/t962
CONFIG_DIR  := $(BOARD_DIR)/configs/$(CONFIG)

# lpc21isp settings: the oven's ISP header (J1) on a 3.3 V USB-serial
# adapter.  Hold P0.14 (ISP) low during reset to enter the boot loader,
# or pass -control if the adapter drives RESET/ISP from DTR/RTS.

LPC21ISP    ?= lpc21isp
FLASH_TTY   ?= /dev/ttyUSB0
FLASH_BAUD  ?= 9600
FLASH_OPTS  ?=
XTAL_KHZ    := 11059

# The images: the boot loader with the firmware, for the ISP (make flash),
# and the firmware alone, for the boot loader (make update).  NuttX's own
# nuttx.hex is linked at 0x2000 and has no length or CRC: don't flash it.

ELF         := $(NUTTX)/nuttx
BOOT_BIN    := bootloader/build/t962-boot.bin
HEX         := build/t962-flash.hex
BIN         := build/t962-update.bin
UPDATE_OPTS ?=

.PHONY: all build setup reconfigure menuconfig savedefconfig size images \
        bootloader flash update update-boot clean distclean \
        sim sim-setup sim-reconfigure sim-test sim-clean

all: build

# Link our apps into the apps tree.  Our NuttX changes are commits on
# the nuttx submodule's branch (github.com/rtucker85/nuttx,
# release-13.1.1).

setup: $(APPS)/external

$(APPS)/external:
	ln -sfn ../t962-apps $@

$(NUTTX)/.config: | setup
	cd $(NUTTX) && ./tools/configure.sh -l -a ../$(APPS) ../$(CONFIG_DIR)

# The firmware carries the boot loader (`bootloader update` at the oven's
# console), so the boot loader is built first.

BOOT_C      := $(BOARD_DIR)/src/t962_bootimage.c

build: setup $(NUTTX)/.config
	$(MAKE) -C bootloader
	python3 tools/mkimage.py csrc $(BOOT_BIN) $(BOOT_C)
	$(MAKE) -C $(NUTTX)
	@$(MAKE) --no-print-directory images
	@$(MAKE) --no-print-directory size

bootloader:
	$(MAKE) -C bootloader

images: bootloader
	@mkdir -p build
	arm-none-eabi-objcopy -O binary $(ELF) build/nuttx.bin
	python3 tools/mkimage.py app build/nuttx.bin $(BIN)
	python3 tools/mkimage.py hex $(HEX) $(BOOT_BIN)@0 $(BIN)@0x2000
	@rm -f build/nuttx.bin

reconfigure: setup
	cd $(NUTTX) && ./tools/configure.sh -E -l -a ../$(APPS) ../$(CONFIG_DIR)

menuconfig: $(NUTTX)/.config
	$(MAKE) -C $(NUTTX) menuconfig

savedefconfig: $(NUTTX)/.config
	$(MAKE) -C $(NUTTX) savedefconfig
	cp $(NUTTX)/defconfig $(CONFIG_DIR)/defconfig

size:
	@arm-none-eabi-size $(ELF)
	@echo
	@python3 tools/memreport.py $(NUTTX)/nuttx.map $(NUTTX)/.config \
	    --image=$(BIN) --boot=$(BOOT_BIN)

flash: $(HEX)
	$(LPC21ISP) $(FLASH_OPTS) $(HEX) $(FLASH_TTY) $(FLASH_BAUD) $(XTAL_KHZ)

update: $(BIN)
	python3 tools/t962-update.py -p $(FLASH_TTY) $(UPDATE_OPTS) $(BIN)

update-boot:
	python3 tools/t962-update.py -p $(FLASH_TTY) --bootloader

clean:
	-$(MAKE) -C $(NUTTX) clean
	-$(MAKE) -C bootloader clean
	rm -f $(HEX) $(BIN) $(BOOT_C)

distclean:
	-$(MAKE) -C $(NUTTX) distclean
	rm -f $(APPS)/external

# The PC build.  build/sim holds worktrees of the two submodules at the
# same commits and links to boards/ and t962-apps/.  The prune forgets a
# worktree whose directory was deleted (rm -rf build), so it can be added again.

SIM_DIR     := build/sim
SIM_NUTTX   := $(SIM_DIR)/nuttx
SIM_APPS    := $(SIM_DIR)/apps
SIM_CONFIG  ?= oven
SIM_CFGDIR  := ../boards/t962sim/configs/$(SIM_CONFIG)
SIM_ELF     := $(SIM_NUTTX)/nuttx

$(SIM_NUTTX)/Makefile:
	@mkdir -p $(SIM_DIR)
	git -C $(NUTTX) worktree prune
	git -C $(NUTTX) worktree add --detach $(abspath $(SIM_NUTTX)) HEAD

$(SIM_APPS)/Makefile:
	@mkdir -p $(SIM_DIR)
	git -C $(APPS) worktree prune
	git -C $(APPS) worktree add --detach $(abspath $(SIM_APPS)) HEAD

# NuttX builds an app's objects in its source directory, so the PC build
# gets its own copy of t962-apps (refreshed on every make sim) rather than
# sharing objects with the board build.

SIM_SYNC_EXCLUDES := --exclude='*.o' --exclude='*.a' --exclude=.built \
                     --exclude=.depend --exclude=Make.dep --exclude=.kconfig \
                     --exclude='/Kconfig'

sim-setup: $(SIM_NUTTX)/Makefile $(SIM_APPS)/Makefile
	rsync -a --delete $(SIM_SYNC_EXCLUDES) t962-apps/ $(SIM_DIR)/t962-apps/
	ln -sfn $(abspath $(SIM_DIR)/t962-apps) $(SIM_APPS)/external
	ln -sfn $(abspath boards) $(SIM_DIR)/boards

$(SIM_NUTTX)/.config: | sim-setup
	cd $(SIM_NUTTX) && ./tools/configure.sh -l -a ../apps $(SIM_CFGDIR)

sim: sim-setup $(SIM_NUTTX)/.config
	$(MAKE) -C $(SIM_NUTTX)
	$(MAKE) -C test nxsim

sim-reconfigure: sim-setup
	cd $(SIM_NUTTX) && ./tools/configure.sh -E -l -a ../apps $(SIM_CFGDIR)

sim-test: sim
	$(MAKE) -C test nxsim-test NXSIM_ELF=$(abspath $(SIM_ELF))

sim-clean:
	-$(MAKE) -C $(SIM_NUTTX) distclean
	-git -C $(NUTTX) worktree remove --force $(abspath $(SIM_NUTTX))
	-git -C $(APPS) worktree remove --force $(abspath $(SIM_APPS))
	rm -rf $(SIM_DIR)

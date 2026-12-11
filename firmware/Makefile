############################################################################
# firmware/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Front end for building the T-962 NuttX firmware.
#
#   make                  configure (first time) and build CONFIG
#   make CONFIG=<name>    use boards/t962/configs/<name> (default: bringup)
#   make reconfigure      throw away the current .config and configure again
#   make menuconfig       edit the configuration
#   make savedefconfig    write the configuration back to its defconfig
#   make size             flash and RAM use of the last build
#   make flash            program the board over the ISP serial port
#   make clean|distclean
#
############################################################################

CONFIG      ?= bringup
NUTTX       := nuttx
APPS        := apps
BOARD_DIR   := boards/t962
CONFIG_DIR  := $(BOARD_DIR)/configs/$(CONFIG)
PATCHES     := $(sort $(wildcard patches/nuttx/*.patch))

# lpc21isp settings: the oven's ISP header (J1) on a 3.3 V USB-serial
# adapter.  Hold P0.14 (ISP) low during reset to enter the boot loader,
# or pass -control if the adapter drives RESET/ISP from DTR/RTS.

LPC21ISP    ?= lpc21isp
FLASH_TTY   ?= /dev/ttyUSB0
FLASH_BAUD  ?= 57600
FLASH_OPTS  ?=
XTAL_KHZ    := 11059

HEX         := $(NUTTX)/nuttx.hex
ELF         := $(NUTTX)/nuttx

.PHONY: all build setup patch reconfigure menuconfig savedefconfig size \
        flash clean distclean

all: build

# Apply our NuttX patches (once) and link our apps into the apps tree.

setup: patch $(APPS)/external

patch:
	@for p in $(PATCHES); do \
	  if git -C $(NUTTX) apply --reverse --check ../$$p 2>/dev/null; then \
	    :; \
	  else \
	    echo "Applying $$p"; \
	    git -C $(NUTTX) apply ../$$p || exit 1; \
	  fi; \
	done

$(APPS)/external:
	ln -sfn ../t962-apps $@

$(NUTTX)/.config: | setup
	cd $(NUTTX) && ./tools/configure.sh -l -a ../$(APPS) ../$(CONFIG_DIR)

build: setup $(NUTTX)/.config
	$(MAKE) -C $(NUTTX)
	@$(MAKE) --no-print-directory size

reconfigure: setup
	cd $(NUTTX) && ./tools/configure.sh -E -l -a ../$(APPS) ../$(CONFIG_DIR)

menuconfig: $(NUTTX)/.config
	$(MAKE) -C $(NUTTX) menuconfig

savedefconfig: $(NUTTX)/.config
	$(MAKE) -C $(NUTTX) savedefconfig
	cp $(NUTTX)/defconfig $(CONFIG_DIR)/defconfig

size:
	@arm-none-eabi-size $(ELF)
	@arm-none-eabi-nm --size-sort -S $(ELF) | \
	  awk 'toupper($$3) ~ /[BD]/ { ram += strtonum("0x" $$2) } \
	       END { printf "static RAM (.data+.bss): %d bytes\n", ram }'

flash: $(HEX)
	$(LPC21ISP) $(FLASH_OPTS) $(HEX) $(FLASH_TTY) $(FLASH_BAUD) $(XTAL_KHZ)

clean:
	-$(MAKE) -C $(NUTTX) clean

distclean:
	-$(MAKE) -C $(NUTTX) distclean
	rm -f $(APPS)/external

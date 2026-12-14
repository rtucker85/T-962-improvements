############################################################################
# firmware/bootloader/Makefile
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
#   make          build/t962-boot.bin and .elf (for the board)
#   make host     build/boot-host (the update path on the PC, for tests)
#   make test     run test/test_update.py against boot-host
#
############################################################################

CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size

B       := build
INC     := -I. -I../boards/t962/include

CFLAGS  := -mcpu=arm7tdmi -mthumb -mthumb-interwork -Os -std=gnu11 \
           -ffreestanding -fno-tree-loop-distribute-patterns \
           -ffunction-sections -fdata-sections \
           -Wall -Wextra -Werror -g $(INC)
ASFLAGS := -mcpu=arm7tdmi -marm $(INC)
LDFLAGS := -nostdlib -nostartfiles -T boot.ld -Wl,--gc-sections \
           -Wl,-Map,$(B)/t962-boot.map

SRCS    := lpc2134.c update.c image.c string.c
OBJS    := $(B)/start.o $(SRCS:%.c=$(B)/%.o)
DEPS    := boot.h ../boards/t962/include/t962_bootloader.h

.PHONY: all host test clean

all: $(B)/t962-boot.bin

$(B)/%.o: %.c $(DEPS) | $(B)
	$(CC) $(CFLAGS) -c $< -o $@

$(B)/start.o: start.S $(DEPS) | $(B)
	$(CC) $(ASFLAGS) -c $< -o $@

$(B)/t962-boot.elf: $(OBJS) boot.ld
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJS) -lgcc -o $@
	@$(SIZE) $@

# The vector checksum the boot ROM wants at 0x14
$(B)/t962-boot.bin: $(B)/t962-boot.elf ../tools/mkimage.py
	$(OBJCOPY) -O binary $< $@.raw
	python3 ../tools/mkimage.py boot $@.raw $@
	@rm -f $@.raw

host: $(B)/boot-host

$(B)/boot-host: host.c update.c image.c $(DEPS) | $(B)
	cc -O1 -g -std=gnu11 -Wall -Wextra -Werror $(INC) \
	   host.c update.c image.c -o $@

test: $(B)/boot-host $(B)/t962-boot.bin
	python3 test/test_update.py $(B)/boot-host

$(B):
	mkdir -p $@

clean:
	rm -rf $(B)

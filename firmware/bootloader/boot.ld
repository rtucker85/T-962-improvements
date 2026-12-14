/****************************************************************************
 * bootloader/boot.ld
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Flash sectors 0-1.  RAM leaves out the two request words at the bottom
 * (T962_BOOT_MAGIC_ADDR) and the top 288 bytes, which the boot ROM uses
 * as its stack and the IAP routines as their work area.
 *
 ****************************************************************************/

MEMORY
{
  flash (rx) : ORIGIN = 0x00000000, LENGTH = 8K
  sram  (rw) : ORIGIN = 0x40000010, LENGTH = 16K - 16 - 288
}

OUTPUT_ARCH(arm)
ENTRY(_vectors)
SECTIONS
{
    .text : {
        KEEP(*(.vectors))
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.glue_7) *(.glue_7t)
        . = ALIGN(4);
    } > flash

    _eronly = .;

    .data : {
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > sram AT > flash

    .bss (NOLOAD) : {
        _sbss = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > sram

    _stack_top = ORIGIN(sram) + LENGTH(sram);
    ASSERT(_ebss + 1024 <= _stack_top, "boot loader: no room for the stack")

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}

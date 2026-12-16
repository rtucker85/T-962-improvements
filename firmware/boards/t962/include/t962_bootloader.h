/****************************************************************************
 * boards/t962/include/t962_bootloader.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the boot loader (firmware/bootloader) and the NuttX firmware agree
 * on: where the firmware lives, how an image is checked, and how the
 * firmware asks for the boot loader.  Plain C, no NuttX headers, so the
 * boot loader and the host tests include it too.
 *
 * Flash (LPC2134/01 or LPC2144, 128 kB):
 *
 *   0x0000_0000  boot loader, sectors 0-1 (8 kB).  Its vector table sends
 *                every exception but reset to the same slot of the
 *                firmware's table at T962_APP_BASE.
 *   0x0000_2000  firmware, sectors 2-10 (120 kB), linked to run there.
 *
 * A firmware image is the linked binary from T962_APP_BASE with:
 *
 *   +0x14        its length in bytes, a multiple of 4, CRC trailer not
 *                included.  (The boot ROM's vector checksum word, which
 *                only the boot loader's own table needs.)
 *   +length      CRC-32 (IEEE 802.3, as zlib's crc32) of the bytes before
 *                it, little endian.
 *
 * tools/mkimage.py adds both.  The boot loader starts the firmware only if
 * the CRC matches.
 *
 * To ask for the boot loader, the firmware writes T962_BOOT_REQ_UPDATE to
 * the two words at T962_BOOT_MAGIC_ADDR (the value, then its complement)
 * and resets the chip with the watchdog.  The boot loader leaves
 * T962_BOOT_REQ_PLANNED there before its own resets.  Either way it then
 * clears RSIR, so the firmware does not report the reset as a watchdog
 * timeout.  Nothing between the reset and the boot loader touches the
 * bottom of RAM: the boot ROM uses only the top 288 bytes.
 *
 * The SRAM controller keeps the last word written in a write-back buffer
 * until the next write, and a reset loses it (LPC213x user manual, on-chip
 * SRAM).  So whoever resets writes the second word twice.
 *
 ****************************************************************************/

#ifndef __BOARDS_T962_INCLUDE_T962_BOOTLOADER_H
#define __BOARDS_T962_INCLUDE_T962_BOOTLOADER_H

#define T962_FLASH_SIZE        0x00020000   /* 128 kB */
#define T962_BOOT_SIZE         0x00002000   /* Sectors 0-1 */
#define T962_APP_BASE          T962_BOOT_SIZE
#define T962_APP_SIZE          (T962_FLASH_SIZE - T962_BOOT_SIZE)

#define T962_APP_LENGTH_OFFSET 0x14         /* Image length word */

/* The boot loader's console banner, followed by its version and ':'.  The
 * firmware finds its version by this text in sectors 0-1.
 */

#define T962_BOOT_BANNER       "T-962 boot loader "

#define T962_BOOT_MAGIC_ADDR   0x40000000   /* Two words: value, ~value */
#define T962_BOOT_REQ_UPDATE   0x55504454   /* "UPDT": stay in the loader */
#define T962_BOOT_REQ_PLANNED  0x424f4f54   /* "BOOT": start the firmware */

#endif /* __BOARDS_T962_INCLUDE_T962_BOOTLOADER_H */

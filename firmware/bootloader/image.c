/****************************************************************************
 * bootloader/image.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Checks the firmware image at T962_APP_BASE: the length word at +0x14
 * and the CRC-32 after the image (see t962_bootloader.h).
 *
 ****************************************************************************/

#include "boot.h"

/* CRC-32, reflected polynomial 0xedb88320, four bits at a time: a 64-byte
 * table instead of 1 kB, at about twice the time per byte.
 */

static const uint32_t g_crc_nibble[16] =
{
  0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac,
  0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
  0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
  0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
};

uint32_t boot_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
  crc = ~crc;
  while (n-- > 0)
    {
      crc ^= *p++;
      crc = (crc >> 4) ^ g_crc_nibble[crc & 0x0f];
      crc = (crc >> 4) ^ g_crc_nibble[crc & 0x0f];
    }

  return ~crc;
}

static uint32_t flash_word(uint32_t addr)
{
  const uint8_t *p = hw_flash(addr);

  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

const char *boot_check_image(void)
{
  uint32_t len = flash_word(T962_APP_BASE + T962_APP_LENGTH_OFFSET);

  if (len == 0xffffffff)
    {
      return "no firmware";
    }

  if (len < 0x40 || (len & 3) != 0 || len > T962_APP_SIZE - 4)
    {
      return "bad firmware length";
    }

  if (boot_crc32(0, hw_flash(T962_APP_BASE), len) !=
      flash_word(T962_APP_BASE + len))
    {
      return "firmware CRC mismatch";
    }

  return NULL;
}

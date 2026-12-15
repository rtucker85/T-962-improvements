/****************************************************************************
 * bootloader/host.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The boot loader's update path on the PC, for the tests: the serial line
 * is stdin/stdout (a pseudo-terminal), flash is a 128 kB file.
 *
 *   boot-host <flash file> <reason 0|1|2> [idle seconds]
 *
 * Exits 0 where the board would reset to start the firmware, after
 * writing the flash file back.  The idle time replaces the board's 60 s.
 *
 ****************************************************************************/

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "boot.h"

static uint8_t g_flash[T962_FLASH_SIZE];
static const char *g_path;

static unsigned long now_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (unsigned long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int hw_getc(unsigned ms)
{
  unsigned long end = now_ms() + ms;
  struct pollfd pfd = { .fd = 0, .events = POLLIN };
  uint8_t c;

  for (; ; )
    {
      long left = (long)(end - now_ms());

      if (left <= 0 || poll(&pfd, 1, (int)left) <= 0)
        {
          return -1;
        }

      if (read(0, &c, 1) == 1)
        {
          return c;
        }

      if (errno != EINTR && errno != EAGAIN)
        {
          exit(3);
        }
    }
}

void hw_putc(int c)
{
  uint8_t b = (uint8_t)c;

  if (write(1, &b, 1) != 1)
    {
      exit(3);
    }
}

void hw_puts(const char *s)
{
  while (*s != '\0')
    {
      hw_putc(*s++);
    }
}

void hw_led(int on)
{
  (void)on;
}

static uint32_t sector_base(unsigned sector)
{
  return sector < 8 ? sector * 0x1000 : 0x8000 + (sector - 8) * 0x8000;
}

void hw_lcd_line(unsigned page, const char *s)
{
  (void)page;
  (void)s;
}

void hw_lcd_bar(unsigned page, uint32_t done, uint32_t total)
{
  (void)page;
  (void)done;
  (void)total;
}

int hw_erase(unsigned sector)
{
  uint32_t base = sector_base(sector);
  uint32_t end = sector_base(sector + 1);

  if (sector < boot_sector_of(T962_APP_BASE) || end > T962_FLASH_SIZE)
    {
      return -1;
    }

  memset(g_flash + base, 0xff, end - base);
  return 0;
}

/* Like the real flash: a write can only clear bits */

int hw_program(uint32_t addr, const void *buf, unsigned len)
{
  const uint8_t *p = buf;

  if (addr < T962_APP_BASE || addr % 256 != 0 ||
      (len != 256 && len != 512 && len != 1024 && len != 4096) ||
      addr + len > T962_FLASH_SIZE ||
      boot_sector_of(addr) != boot_sector_of(addr + len - 1))
    {
      return -1;
    }

  for (unsigned i = 0; i < len; i++)
    {
      g_flash[addr + i] &= p[i];
    }

  return 0;
}

const uint8_t *hw_flash(uint32_t addr)
{
  return g_flash + addr;
}

void hw_reset_planned(void)
{
  FILE *f = fopen(g_path, "wb");

  if (f == NULL || fwrite(g_flash, 1, sizeof(g_flash), f) != sizeof(g_flash))
    {
      exit(2);
    }

  fclose(f);
  exit(0);
}

int main(int argc, char **argv)
{
  FILE *f;

  if (argc < 3)
    {
      fprintf(stderr, "usage: %s <flash file> <reason> [idle s]\n", argv[0]);
      return 2;
    }

  g_path = argv[1];
  memset(g_flash, 0xff, sizeof(g_flash));
  if ((f = fopen(g_path, "rb")) != NULL)
    {
      size_t n = fread(g_flash, 1, sizeof(g_flash), f);

      (void)n;
      fclose(f);
    }

  boot_idle_ms = argc > 3 ? (unsigned)atoi(argv[3]) * 1000 : 3000;
  boot_update_loop((enum boot_reason_e)atoi(argv[2]));
  hw_reset_planned();
}

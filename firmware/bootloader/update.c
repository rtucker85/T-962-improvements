/****************************************************************************
 * bootloader/update.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Receives a firmware image by XMODEM (CRC-16, 128 or 1024-byte blocks)
 * and writes it to flash from T962_APP_BASE.
 *
 * The image's first page (its vector table and length word) is held in RAM
 * and written last, after every other page.  Its sector is erased as soon
 * as a transfer starts, so until the very last write the flash holds no
 * image the loader would start: a transfer cut short leaves the loader
 * waiting for another one, never a half-written firmware that runs.
 *
 ****************************************************************************/

#include <string.h>

#include "boot.h"

#define SOH  0x01
#define STX  0x02
#define EOT  0x04
#define ACK  0x06
#define NAK  0x15
#define CAN  0x18

#define CHAR_MS   1000    /* Within a block */
#define POLL_MS   1000    /* Between 'C's while waiting for a sender */
#define RETRIES   10      /* Bad blocks in a row before giving up */

/* LCD pages (rows of 8 pixels) */

#define LCD_TITLE  1
#define LCD_REASON 3
#define LCD_STATUS 5
#define LCD_BAR    7

/* LPC2134/LPC2144 with 128 kB: sectors 0-7 are 4 kB, 8-10 are 32 kB */

#define SMALL_SECTORS  8
#define SMALL_SIZE     0x1000
#define LARGE_SIZE     0x8000
#define LARGE_BASE     (SMALL_SECTORS * SMALL_SIZE)

struct rx_s
{
  uint32_t off;               /* Bytes of image received */
  uint32_t total;             /* Bytes expected, from the length word */
  uint16_t erased;            /* Sectors erased in this transfer */
  uint8_t  have_first;        /* g_first holds the first page */
  const char *error;          /* Why the transfer failed */
};

/* Word aligned for IAP "copy RAM to flash" */

static uint32_t g_page[BOOT_PAGE / 4];
static uint32_t g_first[BOOT_PAGE / 4];
static uint8_t  g_block[1024];

unsigned boot_idle_ms = BOOT_IDLE_MS;

unsigned boot_sector_of(uint32_t addr)
{
  return addr < LARGE_BASE ? addr / SMALL_SIZE :
         SMALL_SECTORS + (addr - LARGE_BASE) / LARGE_SIZE;
}

static uint16_t crc16(const uint8_t *p, unsigned n)
{
  uint16_t crc = 0;

  while (n-- > 0)
    {
      crc ^= (uint16_t)*p++ << 8;
      for (int i = 0; i < 8; i++)
        {
          crc = (crc & 0x8000) ? (uint16_t)(crc << 1) ^ 0x1021 :
                                 (uint16_t)(crc << 1);
        }
    }

  return crc;
}

/* Drop whatever the sender is still sending */

static void purge(void)
{
  while (hw_getc(200) >= 0)
    {
    }
}

static void cancel(void)
{
  for (int i = 0; i < 3; i++)
    {
      hw_putc(CAN);
    }

  purge();
}

static int erase_once(struct rx_s *rx, unsigned sector)
{
  if ((rx->erased & (1u << sector)) == 0)
    {
      if (hw_erase(sector) != 0)
        {
          rx->error = "flash erase failed";
          return -1;
        }

      rx->erased |= 1u << sector;
    }

  return 0;
}

static int write_page(struct rx_s *rx, uint32_t addr, const uint32_t *buf)
{
  if (erase_once(rx, boot_sector_of(addr)) != 0)
    {
      return -1;
    }

  if (hw_program(addr, buf, BOOT_PAGE) != 0 ||
      memcmp(hw_flash(addr), buf, BOOT_PAGE) != 0)
    {
      rx->error = "flash write failed";
      return -1;
    }

  return 0;
}

/* g_page is full (or the image ended): write it, or hold it if it is the
 * first page.
 */

static int flush_page(struct rx_s *rx, uint32_t addr)
{
  if (addr == T962_APP_BASE)
    {
      memcpy(g_first, g_page, BOOT_PAGE);
      rx->have_first = 1;
      return 0;
    }

  return write_page(rx, addr, g_page);
}

static int store(struct rx_s *rx, const uint8_t *data, unsigned n)
{
  uint8_t *page = (uint8_t *)g_page;

  while (n > 0)
    {
      unsigned at = rx->off % BOOT_PAGE;
      unsigned take = BOOT_PAGE - at;

      if (rx->off >= T962_APP_SIZE)
        {
          rx->error = "image too large";
          return -1;
        }

      take = take < n ? take : n;
      memcpy(page + at, data, take);
      rx->off += take;
      data += take;
      n -= take;

      if (rx->off % BOOT_PAGE == 0 &&
          flush_page(rx, T962_APP_BASE + rx->off - BOOT_PAGE) != 0)
        {
          return -1;
        }
    }

  return 0;
}

/* EOT: write the last partial page, then the first page */

static int finish(struct rx_s *rx)
{
  unsigned at = rx->off % BOOT_PAGE;

  if (at != 0)
    {
      memset((uint8_t *)g_page + at, 0xff, BOOT_PAGE - at);
      if (flush_page(rx, T962_APP_BASE + rx->off - at) != 0)
        {
          return -1;
        }
    }

  if (!rx->have_first)
    {
      rx->error = "image too small";
      return -1;
    }

  return write_page(rx, T962_APP_BASE, g_first);
}

/* Reads the rest of a block after its SOH or STX.  Returns 0 and the
 * block number, or -1 if it was damaged.
 */

static int read_block(unsigned size, uint8_t *blk)
{
  uint8_t hdr[2];
  uint8_t crc[2];
  int c;

  for (int i = 0; i < 2; i++)
    {
      if ((c = hw_getc(CHAR_MS)) < 0)
        {
          return -1;
        }

      hdr[i] = (uint8_t)c;
    }

  for (unsigned i = 0; i < size; i++)
    {
      if ((c = hw_getc(CHAR_MS)) < 0)
        {
          return -1;
        }

      g_block[i] = (uint8_t)c;
    }

  for (int i = 0; i < 2; i++)
    {
      if ((c = hw_getc(CHAR_MS)) < 0)
        {
          return -1;
        }

      crc[i] = (uint8_t)c;
    }

  if ((uint8_t)(hdr[0] ^ hdr[1]) != 0xff ||
      crc16(g_block, size) != ((uint16_t)crc[0] << 8 | crc[1]))
    {
      return -1;
    }

  *blk = hdr[0];
  return 0;
}

/* One transfer.  Returns 0 when a good image was written, 1 if no sender
 * showed up within idle_ms (0: wait for ever), -1 if the transfer failed
 * (rx->error says why).
 */

static int receive(struct rx_s *rx, unsigned idle_ms)
{
  uint8_t expect = 1;
  unsigned waited = 0;
  unsigned bad = 0;
  int started = 0;
  int led = 0;

  memset(rx, 0, sizeof(*rx));

  for (; ; )
    {
      int c;

      if (!started)
        {
          hw_putc('C');
          hw_led(led ^= 1);
          c = hw_getc(POLL_MS);
          if (c < 0)
            {
              waited += POLL_MS;
              if (idle_ms != 0 && waited >= idle_ms)
                {
                  return 1;
                }

              continue;
            }
        }
      else if ((c = hw_getc(10 * CHAR_MS)) < 0)
        {
          rx->error = "sender went quiet";
          cancel();
          return -1;
        }

      if (c == SOH || c == STX)
        {
          unsigned size = c == SOH ? 128 : 1024;
          uint8_t blk;

          if (read_block(size, &blk) != 0)
            {
              if (++bad >= RETRIES)
                {
                  rx->error = "too many bad blocks";
                  cancel();
                  return -1;
                }

              purge();
              hw_putc(NAK);
              continue;
            }

          bad = 0;

          if (started && blk == (uint8_t)(expect - 1))
            {
              hw_putc(ACK);           /* Our ACK was lost: a repeat */
              continue;
            }

          if (blk != expect)
            {
              rx->error = "block out of sequence";
              cancel();
              return -1;
            }

          if (!started)
            {
              /* From here on the old image is gone */

              const uint8_t *w = g_block + T962_APP_LENGTH_OFFSET;
              uint32_t len = w[0] | w[1] << 8 | w[2] << 16 |
                             (uint32_t)w[3] << 24;

              started = 1;
              rx->total = len != 0 && len < T962_APP_SIZE ? len + 4 :
                          T962_APP_SIZE;
              hw_lcd_line(LCD_STATUS, "RECEIVING");
              hw_lcd_line(LCD_BAR, NULL);
              if (erase_once(rx, boot_sector_of(T962_APP_BASE)) != 0)
                {
                  cancel();
                  return -1;
                }
            }

          if (store(rx, g_block, size) != 0)
            {
              cancel();
              return -1;
            }

          expect++;
          hw_led(led ^= 1);
          hw_putc(ACK);
          hw_lcd_bar(LCD_BAR, rx->off, rx->total);
        }
      else if (c == EOT && started)
        {
          if (finish(rx) != 0)
            {
              hw_putc(NAK);
              purge();
              return -1;
            }

          hw_putc(ACK);
          return boot_check_image() == NULL ? 0 :
                 (rx->error = boot_check_image(), -1);
        }
      else if (c == CAN && started)
        {
          if (hw_getc(CHAR_MS) == CAN)
            {
              rx->error = "cancelled by the sender";
              purge();
              return -1;
            }
        }
      else if (started)
        {
          purge();
          hw_putc(NAK);
        }
    }
}

void boot_update_loop(enum boot_reason_e reason)
{
  static const char *const why[] =
  {
    "no valid firmware", "update requested", "F1+F4 held"
  };

  static const char *const lcd_why[] =
  {
    "NO VALID FIRMWARE", "REQUESTED", "F1+F4 HELD"
  };

  struct rx_s rx;

  hw_puts("\r\nT-962 boot loader " BOOT_VERSION ": ");
  hw_puts(why[reason]);
  hw_puts(".\r\nSend the firmware image by XMODEM (115200 8N1).\r\n");

  hw_lcd_line(LCD_TITLE, "FIRMWARE UPDATE");
  hw_lcd_line(LCD_REASON, lcd_why[reason]);
  hw_lcd_line(LCD_STATUS, "WAITING FOR IMAGE");

  for (; ; )
    {
      const char *bad = boot_check_image();
      int ret = receive(&rx, bad == NULL ? boot_idle_ms : 0);

      if (ret == 0)
        {
          hw_puts("\r\nFirmware written and checked, starting it.\r\n");
          hw_lcd_line(LCD_STATUS, "DONE, STARTING");
          hw_reset_planned();
        }
      else if (ret > 0)
        {
          hw_puts("\r\nNo transfer, starting the firmware.\r\n");
          hw_lcd_line(LCD_STATUS, "STARTING FIRMWARE");
          hw_reset_planned();
        }

      hw_lcd_line(LCD_STATUS, "FAILED, SEND AGAIN");
      hw_puts("\r\nTransfer failed: ");
      hw_puts(rx.error != NULL ? rx.error : "unknown error");
      hw_puts(".\r\n");
      bad = boot_check_image();
      hw_puts(bad == NULL ? "The firmware is still good. " : bad);
      hw_puts(bad == NULL ? "Send it again, or wait a minute to start it.\r\n"
                          : ": send the firmware again.\r\n");
    }
}

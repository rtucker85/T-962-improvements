/****************************************************************************
 * boards/t962/src/t962_onewire.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Bit-banged 1-Wire master on P0.7 (external pull-up).  The DS18B20 cold
 * junction sensor runs on parasite power, so after Convert T the line is
 * driven high (ow_strongpullup) until the conversion is done.
 *
 * Interrupts are off only for the timed part of each slot: a whole slot
 * for a written bit (60 us) and the first 15 us of a read slot.  Recovery
 * time between slots may stretch without harm.  The callers serialise
 * access to the bus.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/irq.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

#ifdef CONFIG_T962_ONEWIRE

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FIO0(reg)       (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)

#define OW_SEARCH_ROM   0xf0
#define OW_MATCH_ROM    0x55

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The FIO0DIR read-modify-writes run with interrupts off */

static inline void ow_low(void)
{
  putreg32(T962_ONEWIRE, FIO0(CLR));
  modifyreg32(FIO0(DIR), 0, T962_ONEWIRE);
}

static inline void ow_release(void)
{
  modifyreg32(FIO0(DIR), T962_ONEWIRE, 0);
}

static inline bool ow_sense(void)
{
  return (getreg32(FIO0(PIN)) & T962_ONEWIRE) != 0;
}

static bool ow_bit(bool bit)
{
  irqstate_t flags = up_irq_save();
  bool value;

  ow_low();
  t962_ndelay(1500);
  if (bit)
    {
      ow_release();
    }

  t962_udelay(12);
  value = ow_sense();

  if (bit)
    {
      up_irq_restore(flags);
      t962_udelay(50);
    }
  else
    {
      t962_udelay(48);
      ow_release();
      up_irq_restore(flags);
    }

  t962_udelay(5);
  return value;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* Returns true if a device answered with a presence pulse */

bool ow_reset(void)
{
  irqstate_t flags;
  bool present;

  flags = up_irq_save();
  ow_low();
  up_irq_restore(flags);

  t962_udelay(480);

  flags = up_irq_save();
  ow_release();
  t962_udelay(70);
  present = !ow_sense();
  up_irq_restore(flags);

  t962_udelay(410);
  return present;
}

void ow_writebyte(uint8_t byte)
{
  int i;

  for (i = 0; i < 8; i++)
    {
      ow_bit(byte & 1);
      byte >>= 1;
    }
}

uint8_t ow_readbyte(void)
{
  uint8_t byte = 0;
  int i;

  for (i = 0; i < 8; i++)
    {
      byte >>= 1;
      if (ow_bit(true))
        {
          byte |= 0x80;
        }
    }

  return byte;
}

void ow_write(FAR const uint8_t *buf, size_t len)
{
  while (len-- > 0)
    {
      ow_writebyte(*buf++);
    }
}

void ow_read(FAR uint8_t *buf, size_t len)
{
  while (len-- > 0)
    {
      *buf++ = ow_readbyte();
    }
}

/* Reset, then address one device */

void ow_select(FAR const uint8_t *rom)
{
  ow_reset();
  ow_writebyte(OW_MATCH_ROM);
  ow_write(rom, OW_ROMSIZE);
}

/* Drive the line high to power parasitic devices while they convert */

void ow_strongpullup(bool on)
{
  irqstate_t flags = up_irq_save();

  if (on)
    {
      putreg32(T962_ONEWIRE, FIO0(SET));
      modifyreg32(FIO0(DIR), 0, T962_ONEWIRE);
    }
  else
    {
      ow_release();
    }

  up_irq_restore(flags);
}

/* Dallas/Maxim CRC-8, x^8 + x^5 + x^4 + 1, LSB first */

uint8_t ow_crc8(FAR const uint8_t *buf, size_t len)
{
  uint8_t crc = 0;
  int i;

  while (len-- > 0)
    {
      crc ^= *buf++;
      for (i = 0; i < 8; i++)
        {
          crc = (crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1;
        }
    }

  return crc;
}

/* Search ROM (Maxim application note 187).  Fills roms with up to maxroms
 * ROM codes that pass their CRC and returns how many it found.
 */

int ow_search(FAR uint8_t (*roms)[OW_ROMSIZE], int maxroms)
{
  uint8_t rom[OW_ROMSIZE];
  int lastdiscrepancy = 0;
  int found = 0;

  memset(rom, 0, sizeof(rom));

  do
    {
      int lastzero = 0;
      int bitno;

      if (!ow_reset())
        {
          break;
        }

      ow_writebyte(OW_SEARCH_ROM);

      for (bitno = 1; bitno <= 64; bitno++)
        {
          uint8_t mask = 1 << ((bitno - 1) & 7);
          FAR uint8_t *byte = &rom[(bitno - 1) >> 3];
          bool id = ow_bit(true);
          bool cmp = ow_bit(true);
          bool dir;

          if (id && cmp)
            {
              break;    /* No device answered */
            }

          if (id != cmp)
            {
              dir = id;
            }
          else
            {
              if (bitno < lastdiscrepancy)
                {
                  dir = (*byte & mask) != 0;
                }
              else
                {
                  dir = (bitno == lastdiscrepancy);
                }

              if (!dir)
                {
                  lastzero = bitno;
                }
            }

          if (dir)
            {
              *byte |= mask;
            }
          else
            {
              *byte &= ~mask;
            }

          ow_bit(dir);
        }

      if (bitno <= 64 || ow_crc8(rom, OW_ROMSIZE) != 0 || rom[0] == 0)
        {
          break;
        }

      memcpy(roms[found++], rom, OW_ROMSIZE);
      lastdiscrepancy = lastzero;
    }
  while (lastdiscrepancy != 0 && found < maxroms);

  return found;
}

#endif /* CONFIG_T962_ONEWIRE */

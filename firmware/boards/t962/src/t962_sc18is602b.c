/****************************************************************************
 * boards/t962/src/t962_sc18is602b.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * NXP SC18IS602B I2C to SPI bridge, as used by the MAX31855 thermocouple
 * mod.  A write of [SS mask, data...] runs one SPI transfer with the given
 * slave selects low; the bytes clocked in are then read back from the
 * bridge's buffer.  The bridge NAKs its address while the transfer is
 * still running.  Its address is 0x28 plus the A2..A0 straps.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/i2c/i2c_master.h>

#include "t962.h"

#ifdef CONFIG_T962_TEMP_MAX31855

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SC18_BASEADDR     0x28
#define SC18_NADDR        8
#define SC18_FREQUENCY    100000

#define SC18_FN_CONFIG    0xf0

/* Configure SPI function: MSB first, mode 0, 1843 kHz */

#define SC18_CFG_MSBFIRST (0 << 5)
#define SC18_CFG_MODE0    (0 << 2)
#define SC18_CFG_1843KHZ  (0 << 0)

#define SC18_MAXLEN       8      /* Longest transfer this driver does */
#define SC18_RETRIES      50     /* Polls of the read while it is busy */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static uint8_t g_sc18addr;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int sc18_write(FAR struct i2c_master_s *i2c, uint8_t addr,
                      FAR uint8_t *buf, size_t len)
{
  struct i2c_msg_s msg;

  msg.frequency = SC18_FREQUENCY;
  msg.addr      = addr;
  msg.flags     = 0;
  msg.buffer    = buf;
  msg.length    = len;

  return I2C_TRANSFER(i2c, &msg, 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* Find the bridge and set up its SPI port.  Returns its address. */

int sc18is602b_probe(FAR struct i2c_master_s *i2c)
{
  uint8_t cfg[2];
  int ret = -ENODEV;
  int i;

  for (i = 0; i < SC18_NADDR; i++)
    {
      cfg[0] = SC18_FN_CONFIG;
      cfg[1] = SC18_CFG_MSBFIRST | SC18_CFG_MODE0 | SC18_CFG_1843KHZ;

      ret = sc18_write(i2c, SC18_BASEADDR + i, cfg, sizeof(cfg));
      if (ret == OK)
        {
          g_sc18addr = SC18_BASEADDR + i;
          return g_sc18addr;
        }
    }

  g_sc18addr = 0;
  return ret == -ENXIO ? -ENODEV : ret;
}

/* Run one SPI transfer of len bytes with the slave selects in ssmask.
 * data is sent and replaced with what came back.
 */

int sc18is602b_transfer(FAR struct i2c_master_s *i2c, uint8_t ssmask,
                        FAR uint8_t *data, size_t len)
{
  uint8_t buf[1 + SC18_MAXLEN];
  struct i2c_msg_s msg;
  int retries;
  int ret;

  if (g_sc18addr == 0)
    {
      return -ENODEV;
    }

  if (len > SC18_MAXLEN || ssmask == 0 || ssmask > 0x0f)
    {
      return -EINVAL;
    }

  buf[0] = ssmask;
  memcpy(&buf[1], data, len);

  ret = sc18_write(i2c, g_sc18addr, buf, len + 1);
  if (ret < 0)
    {
      return ret;
    }

  msg.frequency = SC18_FREQUENCY;
  msg.addr      = g_sc18addr;
  msg.flags     = I2C_M_READ;
  msg.buffer    = data;
  msg.length    = len;

  for (retries = 0; retries < SC18_RETRIES; retries++)
    {
      ret = I2C_TRANSFER(i2c, &msg, 1);
      if (ret != -ENXIO)
        {
          break;
        }
    }

  return ret;
}

#endif /* CONFIG_T962_TEMP_MAX31855 */

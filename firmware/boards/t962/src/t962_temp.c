/****************************************************************************
 * boards/t962/src/t962_temp.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * /dev/temp: thermocouple channels TC1..TC4 from whichever interface the
 * oven has, found at boot.
 *
 *   MAX31850K on 1-Wire    channel = AD3..AD0 strap (0..3)
 *   MAX31855 via SC18IS602B channel = slave select (0..3), if still free
 *   TLC272 + ADC           TC1 and TC2, only if no MAX318xx was found
 *
 * A DS18B20 on the 1-Wire bus gives the cold junction for the analog path.
 *
 * read() returns one struct t962_temp_s.  The 1-Wire devices need 100 ms
 * to convert, so each read collects the conversion started by the read
 * before and starts the next one.  A read waits only when there is no
 * conversion running or the one running is too old to use.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <syslog.h>

#include <nuttx/clock.h>
#include <nuttx/fs/fs.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>

#include <arch/board/t962_io.h>

#include "t962.h"

#ifdef CONFIG_T962_TEMP

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OW_SKIP_ROM         0xcc
#define OW_CONVERT_T        0x44
#define OW_WRITE_SCRATCHPAD 0x4e
#define OW_READ_SCRATCHPAD  0xbe

#define FAMILY_DS18S20      0x10
#define FAMILY_DS1822       0x22
#define FAMILY_DS18B20      0x28
#define FAMILY_MAX31850     0x3b

#define SCRATCHPAD_SIZE     9
#define DS18B20_CFG_9BIT    0x1f

#define MAX_OWDEVS          (T962_NTC + 1)

/* Conversion time of a MAX31850, and of a DS18B20 at 9 bits (94 ms) */

#define CONV_TICKS          (MSEC2TICK(100) + 1)
#define CONV_STALE_TICKS    MSEC2TICK(2000)

#define NO_DEV              0xff

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct t962_tempdev_s
{
  mutex_t lock;
  FAR struct i2c_master_s *i2c;

#ifdef CONFIG_T962_ONEWIRE
  uint8_t roms[MAX_OWDEVS][OW_ROMSIZE];
  uint8_t nroms;
  uint8_t ds18b20;              /* ROM index, or NO_DEV */
  uint8_t tcrom[T962_NTC];      /* ROM index of each MAX31850, or NO_DEV */
  bool    converting;
  clock_t convstart;
#endif

#ifdef CONFIG_T962_TEMP_MAX31855
  uint8_t spimask;              /* Slave selects with a MAX31855 */
#endif

  struct t962_temp_s temp;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static ssize_t t962_temp_read(FAR struct file *filep, FAR char *buffer,
                              size_t buflen);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct file_operations g_temp_fops =
{
  .read = t962_temp_read,
};

static struct t962_tempdev_s g_temp =
{
  .lock = NXMUTEX_INITIALIZER,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* MAX31850 and MAX31855 share one layout: a 14-bit hot junction value
 * with a fault bit in bit 0, then a 12-bit cold junction value with the
 * fault cause in bits 2..0 (SCV, SCG, OC).
 */

static void t962_max318xx_decode(FAR struct t962_tc_s *tc, uint8_t source,
                                 uint16_t hot, uint16_t cold)
{
  tc->source = source;
  tc->hot    = (int16_t)(hot & 0xfffc);
  tc->cold   = (int16_t)cold >> 4;
  tc->fault  = 0;

  if (hot & 1)
    {
      tc->fault = (cold & 7) != 0 ? (cold & 7) : T962_TC_OPEN;
    }
}

#ifdef CONFIG_T962_ONEWIRE
static bool t962_ow_scratchpad(FAR const uint8_t *rom, FAR uint8_t *sp)
{
  uint8_t any = 0;
  int i;

  ow_select(rom);
  ow_writebyte(OW_READ_SCRATCHPAD);
  ow_read(sp, SCRATCHPAD_SIZE);

  /* All ones is an empty bus, all zeros a bus held low.  Both are
   * rejected: nine zero bytes even carry a valid CRC, and were once
   * taken as a cold junction of 0 degrees in the middle of a bake.
   */

  for (i = 0; i < SCRATCHPAD_SIZE; i++)
    {
      any |= sp[i];
    }

  return any != 0 && ow_crc8(sp, SCRATCHPAD_SIZE) == 0 &&
         sp[SCRATCHPAD_SIZE - 1] != 0xff;
}

/* The DS18x20 scratchpad has two fixed bytes: byte 5 reads 0xff, and
 * byte 7 reads 0x10 (reserved on the DS18B20 and DS1822, COUNT_PER_C on
 * the DS18S20).
 */

static bool t962_ds18x20_sane(FAR const uint8_t *sp)
{
  return sp[5] == 0xff && sp[7] == 0x10;
}

static void t962_ow_startconv(FAR struct t962_tempdev_s *priv)
{
  if (ow_reset())
    {
      ow_writebyte(OW_SKIP_ROM);
      ow_writebyte(OW_CONVERT_T);
      ow_strongpullup(true);
      priv->converting = true;
      priv->convstart  = clock_systime_ticks();
    }
}

static void t962_ow_collect(FAR struct t962_tempdev_s *priv)
{
  FAR struct t962_temp_s *temp = &priv->temp;
  uint8_t sp[SCRATCHPAD_SIZE];
  int i;

  ow_strongpullup(false);
  priv->converting = false;

  for (i = 0; i < T962_NTC; i++)
    {
      if (priv->tcrom[i] == NO_DEV)
        {
          continue;
        }

      if (t962_ow_scratchpad(priv->roms[priv->tcrom[i]], sp))
        {
          t962_max318xx_decode(&temp->tc[i], T962_TC_MAX31850,
                               sp[0] | (sp[1] << 8), sp[2] | (sp[3] << 8));
        }
      else
        {
          temp->tc[i].fault |= T962_TC_COMM;
        }
    }

  if (priv->ds18b20 != NO_DEV)
    {
      FAR const uint8_t *rom = priv->roms[priv->ds18b20];

      if (t962_ow_scratchpad(rom, sp) && t962_ds18x20_sane(sp))
        {
          int16_t raw = (int16_t)(sp[0] | (sp[1] << 8));

          temp->ds18b20 = rom[0] == FAMILY_DS18S20 ?
                          (int16_t)(raw * 8) : (int16_t)(raw & ~7);
        }
      else
        {
          temp->ds18b20 = T962_TEMP_INVALID;
        }
    }
}

static void t962_ow_update(FAR struct t962_tempdev_s *priv)
{
  clock_t elapsed;

  if (priv->nroms == 0)
    {
      return;
    }

  elapsed = clock_systime_ticks() - priv->convstart;
  if (!priv->converting || elapsed > CONV_STALE_TICKS)
    {
      t962_ow_startconv(priv);
      elapsed = 0;
    }

  if (!priv->converting)
    {
      return;
    }

  if (elapsed < CONV_TICKS)
    {
      nxsig_usleep(TICK2USEC(CONV_TICKS - elapsed));
    }

  t962_ow_collect(priv);
  t962_ow_startconv(priv);
}

static void t962_ow_scan(FAR struct t962_tempdev_s *priv)
{
  uint8_t sp[SCRATCHPAD_SIZE];
  int i;

  priv->ds18b20 = NO_DEV;
  memset(priv->tcrom, NO_DEV, sizeof(priv->tcrom));

  priv->nroms = ow_search(priv->roms, MAX_OWDEVS);

  for (i = 0; i < priv->nroms; i++)
    {
      FAR const uint8_t *rom = priv->roms[i];

      switch (rom[0])
        {
#ifdef CONFIG_T962_TEMP_MAX31850
          case FAMILY_MAX31850:
            if (t962_ow_scratchpad(rom, sp) && (sp[4] & 0x0f) < T962_NTC &&
                priv->tcrom[sp[4] & 0x0f] == NO_DEV)
              {
                priv->tcrom[sp[4] & 0x0f] = i;
                syslog(LOG_INFO, "temp: MAX31850 TC%d\n", (sp[4] & 0x0f) + 1);
              }
            else
              {
                syslog(LOG_WARNING, "temp: MAX31850 not used, ID %d\n",
                       sp[4] & 0x0f);
              }
            break;
#endif

#ifdef CONFIG_T962_TEMP_DS18B20
          case FAMILY_DS18B20:
          case FAMILY_DS1822:

            /* 9 bits keeps the conversion inside the MAX31850's 100 ms */

            ow_select(rom);
            ow_writebyte(OW_WRITE_SCRATCHPAD);
            ow_writebyte(0);
            ow_writebyte(0);
            ow_writebyte(DS18B20_CFG_9BIT);

            /* Fall through */

          case FAMILY_DS18S20:
            if (priv->ds18b20 == NO_DEV)
              {
                priv->ds18b20 = i;
                syslog(LOG_INFO, "temp: DS18x20 cold junction\n");
              }
            break;
#endif

          default:
            break;
        }
    }
}
#endif /* CONFIG_T962_ONEWIRE */

#ifdef CONFIG_T962_TEMP_MAX31855
static int t962_max31855_read(FAR struct t962_tempdev_s *priv, int ss,
                              FAR uint16_t *hot, FAR uint16_t *cold)
{
  uint8_t data[4];
  int ret;

  memset(data, 0, sizeof(data));
  ret = sc18is602b_transfer(priv->i2c, 1 << ss, data, sizeof(data));
  if (ret < 0)
    {
      return ret;
    }

  *hot  = (data[0] << 8) | data[1];
  *cold = (data[2] << 8) | data[3];
  return OK;
}

static void t962_max31855_scan(FAR struct t962_tempdev_s *priv)
{
  uint16_t hot;
  uint16_t cold;
  int ss;

  priv->spimask = 0;

  if (priv->i2c == NULL || sc18is602b_probe(priv->i2c) < 0)
    {
      return;
    }

  syslog(LOG_INFO, "temp: SC18IS602B found\n");

  for (ss = 0; ss < T962_NTC; ss++)
    {
      if (priv->temp.tc[ss].source != T962_TC_NONE ||
          t962_max31855_read(priv, ss, &hot, &cold) < 0)
        {
          continue;
        }

      /* Nothing there reads as all zeroes or all ones */

      if ((hot == 0 && cold == 0) || (hot == 0xffff && cold == 0xffff))
        {
          continue;
        }

      priv->spimask |= 1 << ss;
      priv->temp.tc[ss].source = T962_TC_MAX31855;
      syslog(LOG_INFO, "temp: MAX31855 TC%d\n", ss + 1);
    }
}

static void t962_max31855_update(FAR struct t962_tempdev_s *priv)
{
  uint16_t hot;
  uint16_t cold;
  int ss;

  for (ss = 0; ss < T962_NTC; ss++)
    {
      if ((priv->spimask & (1 << ss)) == 0)
        {
          continue;
        }

      if (t962_max31855_read(priv, ss, &hot, &cold) == OK)
        {
          t962_max318xx_decode(&priv->temp.tc[ss], T962_TC_MAX31855,
                               hot, cold);
        }
      else
        {
          priv->temp.tc[ss].fault |= T962_TC_COMM;
        }
    }
}
#endif /* CONFIG_T962_TEMP_MAX31855 */

#ifdef CONFIG_T962_TEMP_ANALOG
static void t962_analog_update(FAR struct t962_tempdev_s *priv)
{
  int i;

  for (i = 0; i < 2; i++)
    {
      FAR struct t962_tc_s *tc = &priv->temp.tc[i];
      int value;

      if (tc->source != T962_TC_ANALOG)
        {
          continue;
        }

      /* With the -3 V rail the amplifier can pull the input below
       * ground, which reads as zero.
       */

      value     = t962_adc_read(i + 1);
      tc->hot   = value < 0 ? 0 : value;
      tc->cold  = priv->temp.ds18b20;
      tc->fault = value < 0 ? T962_TC_COMM :
                  value == 0 ? T962_TC_RANGE : 0;
    }
}
#endif

static ssize_t t962_temp_read(FAR struct file *filep, FAR char *buffer,
                              size_t buflen)
{
  FAR struct t962_tempdev_s *priv = &g_temp;
  int ret;

  if (buflen < sizeof(struct t962_temp_s))
    {
      return -EINVAL;
    }

  ret = nxmutex_lock(&priv->lock);
  if (ret < 0)
    {
      return ret;
    }

#ifdef CONFIG_T962_ONEWIRE
  t962_ow_update(priv);
#endif
#ifdef CONFIG_T962_TEMP_MAX31855
  t962_max31855_update(priv);
#endif
#ifdef CONFIG_T962_TEMP_ANALOG
  t962_analog_update(priv);
#endif

  priv->temp.seq++;
  memcpy(buffer, &priv->temp, sizeof(struct t962_temp_s));

  nxmutex_unlock(&priv->lock);
  return sizeof(struct t962_temp_s);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962_temp_initialize(FAR struct i2c_master_s *i2c)
{
  FAR struct t962_tempdev_s *priv = &g_temp;
  bool found = false;
  int i;

  priv->i2c          = i2c;
  priv->temp.ds18b20 = T962_TEMP_INVALID;

  for (i = 0; i < T962_NTC; i++)
    {
      priv->temp.tc[i].source = T962_TC_NONE;
      priv->temp.tc[i].hot    = T962_TEMP_INVALID;
      priv->temp.tc[i].cold   = T962_TEMP_INVALID;
    }

#ifdef CONFIG_T962_ONEWIRE
  t962_ow_scan(priv);
  for (i = 0; i < T962_NTC; i++)
    {
      if (priv->tcrom[i] != NO_DEV)
        {
          priv->temp.tc[i].source = T962_TC_MAX31850;
        }
    }
#endif

#ifdef CONFIG_T962_TEMP_MAX31855
  t962_max31855_scan(priv);
#endif

  for (i = 0; i < T962_NTC; i++)
    {
      found |= priv->temp.tc[i].source != T962_TC_NONE;
    }

#ifdef CONFIG_T962_TEMP_ANALOG
  if (!found)
    {
      priv->temp.tc[0].source = T962_TC_ANALOG;
      priv->temp.tc[1].source = T962_TC_ANALOG;
      found = true;
      syslog(LOG_INFO, "temp: analog TC1 TC2\n");
    }
#endif

  if (!found)
    {
      syslog(LOG_ERR, "temp: no thermocouple interface\n");
    }

  return register_driver("/dev/temp", &g_temp_fops, 0444, NULL);
}

#endif /* CONFIG_T962_TEMP */

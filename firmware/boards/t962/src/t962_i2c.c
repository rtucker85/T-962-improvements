/****************************************************************************
 * boards/t962/src/t962_i2c.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Polled NuttX I2C master on I2C0 (P0.2 SCL, P0.3 SDA).  The bus carries
 * the AT24CS02 EEPROM and, on modified ovens, the SC18IS602B I2C to SPI
 * bridge.  Transfers are a few bytes long, so busy-waiting on SI is
 * cheaper than an interrupt handler.  The 4k7 pull-ups are weak, so the
 * clock is capped at 200 kHz as the legacy firmware did.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/param.h>

#include <errno.h>
#include <stdint.h>

#include <nuttx/mutex.h>
#include <nuttx/i2c/i2c_master.h>

#include "arm_internal.h"
#include "chip.h"
#include "lpc214x_pinsel.h"

#include "t962.h"

#ifdef CONFIG_I2C

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Registers (lpc214x_i2c.h has broken names for CONSET and CONCLR) */

#define I2C0(reg)         (LPC214X_I2C0_BASE + LPC214X_I2C_##reg##_OFFSET)

#define I2C_CONSET_AA     (1 << 2)
#define I2C_CONSET_SI     (1 << 3)
#define I2C_CONSET_STO    (1 << 4)
#define I2C_CONSET_STA    (1 << 5)
#define I2C_CONSET_I2EN   (1 << 6)

#define I2C_CONCLR_AAC    (1 << 2)
#define I2C_CONCLR_SIC    (1 << 3)
#define I2C_CONCLR_STAC   (1 << 5)
#define I2C_CONCLR_I2ENC  (1 << 6)

#define I2C_MAX_FREQ      200000
#define I2C_TIMEOUT       T962_US2TICKS(10000)

/* Status codes (I2STAT) */

#define ST_START          0x08
#define ST_RSTART         0x10
#define ST_SLAW_ACK       0x18
#define ST_DATAW_ACK      0x28
#define ST_SLAR_ACK       0x40
#define ST_DATAR_ACK      0x50
#define ST_DATAR_NAK      0x58
#define ST_ARB_LOST       0x38

/* PINSEL0: P0.2 = SCL0 (bits 4-5 = 01), P0.3 = SDA0 (bits 6-7 = 01) */

#define PINSEL0_I2C_MASK  (0x0f << 4)
#define PINSEL0_I2C       (0x05 << 4)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct t962_i2c_s
{
  struct i2c_master_s dev;    /* Must be first */
  mutex_t  lock;
  uint32_t frequency;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int t962_i2c_transfer(FAR struct i2c_master_s *dev,
                             FAR struct i2c_msg_s *msgs, int count);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct i2c_ops_s g_i2c_ops =
{
  .transfer = t962_i2c_transfer,
};

static struct t962_i2c_s g_i2c =
{
  .dev  =
  {
    .ops = &g_i2c_ops,
  },
  .lock = NXMUTEX_INITIALIZER,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void t962_i2c_setfreq(FAR struct t962_i2c_s *priv, uint32_t freq)
{
  uint32_t half;

  freq = MIN(freq, I2C_MAX_FREQ);
  if (freq == 0 || freq == priv->frequency)
    {
      return;
    }

  half = (T962_PCLK / freq + 1) / 2;
  putreg32(half, I2C0(SCLL));
  putreg32(half, I2C0(SCLH));
  priv->frequency = freq;
}

static void t962_i2c_reset(void)
{
  putreg32(I2C_CONCLR_I2ENC | I2C_CONCLR_STAC | I2C_CONCLR_SIC |
           I2C_CONCLR_AAC, I2C0(CONCLR));
  putreg32(I2C_CONSET_I2EN, I2C0(CONSET));
}

/* Wait for SI and return the status, or -1 on a time-out */

static int t962_i2c_wait(void)
{
  uint32_t start = t962_ticks();

  while ((getreg32(I2C0(CONSET)) & I2C_CONSET_SI) == 0)
    {
      if (t962_ticks() - start > I2C_TIMEOUT)
        {
          return -1;
        }
    }

  return getreg32(I2C0(STAT)) & 0xf8;
}

/* Clear SI to let the hardware go on, then wait for its next state */

static int t962_i2c_next(uint32_t conclr)
{
  putreg32(I2C_CONCLR_SIC | conclr, I2C0(CONCLR));
  return t962_i2c_wait();
}

static int t962_i2c_stop(void)
{
  uint32_t start = t962_ticks();

  /* STA may still be set if the start itself failed */

  putreg32(I2C_CONSET_STO, I2C0(CONSET));
  putreg32(I2C_CONCLR_SIC | I2C_CONCLR_STAC, I2C0(CONCLR));

  while ((getreg32(I2C0(CONSET)) & I2C_CONSET_STO) != 0)
    {
      if (t962_ticks() - start > I2C_TIMEOUT)
        {
          t962_i2c_reset();
          return -ETIMEDOUT;
        }
    }

  return OK;
}

static int t962_i2c_status2errno(int status)
{
  switch (status)
    {
      case -1:
        return -ETIMEDOUT;

      case ST_ARB_LOST:
        return -EAGAIN;

      default:
        return -EIO;
    }
}

static int t962_i2c_xfer(FAR struct i2c_msg_s *msg, bool start)
{
  FAR uint8_t *buf = msg->buffer;
  bool read = (msg->flags & I2C_M_READ) != 0;
  ssize_t n;
  int status;

  if (start)
    {
      /* With SI still set from the last byte this is a repeated start */

      putreg32(I2C_CONSET_STA, I2C0(CONSET));
      status = t962_i2c_next(0);
      if (status != ST_START && status != ST_RSTART)
        {
          return t962_i2c_status2errno(status);
        }

      putreg32((msg->addr << 1) | (read ? 1 : 0), I2C0(DAT));
      status = t962_i2c_next(I2C_CONCLR_STAC);
      if (status != (read ? ST_SLAR_ACK : ST_SLAW_ACK))
        {
          return status == -1 || status == ST_ARB_LOST ?
                 t962_i2c_status2errno(status) : -ENXIO;
        }
    }

  for (n = 0; n < msg->length; n++)
    {
      if (read)
        {
          bool last = (n == msg->length - 1);

          if (last)
            {
              status = t962_i2c_next(I2C_CONCLR_AAC);
            }
          else
            {
              putreg32(I2C_CONSET_AA, I2C0(CONSET));
              status = t962_i2c_next(0);
            }

          if (status != (last ? ST_DATAR_NAK : ST_DATAR_ACK))
            {
              return t962_i2c_status2errno(status);
            }

          buf[n] = getreg32(I2C0(DAT));
        }
      else
        {
          putreg32(buf[n], I2C0(DAT));
          status = t962_i2c_next(0);
          if (status != ST_DATAW_ACK)
            {
              return t962_i2c_status2errno(status);
            }
        }
    }

  return OK;
}

static int t962_i2c_transfer(FAR struct i2c_master_s *dev,
                             FAR struct i2c_msg_s *msgs, int count)
{
  FAR struct t962_i2c_s *priv = (FAR struct t962_i2c_s *)dev;
  int ret = OK;
  int i;

  ret = nxmutex_lock(&priv->lock);
  if (ret < 0)
    {
      return ret;
    }

  for (i = 0; i < count && ret == OK; i++)
    {
      bool start = (i == 0) || (msgs[i].flags & I2C_M_NOSTART) == 0;

      /* No direction change without a start */

      if (!start && ((msgs[i].flags ^ msgs[i - 1].flags) & I2C_M_READ))
        {
          ret = -EINVAL;
          break;
        }

      if (start)
        {
          t962_i2c_setfreq(priv, msgs[i].frequency);
        }

      ret = t962_i2c_xfer(&msgs[i], start);
    }

  if (ret == -ETIMEDOUT)
    {
      t962_i2c_reset();
    }
  else
    {
      int ret2 = t962_i2c_stop();
      if (ret == OK)
        {
          ret = ret2;
        }
    }

  nxmutex_unlock(&priv->lock);
  return ret;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct i2c_master_s *t962_i2c_initialize(void)
{
  modifyreg32(LPC214X_PINSEL0, PINSEL0_I2C_MASK, PINSEL0_I2C);

  t962_i2c_setfreq(&g_i2c, 100000);
  t962_i2c_reset();

  return &g_i2c.dev;
}

#endif /* CONFIG_I2C */

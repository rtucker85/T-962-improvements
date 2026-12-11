/****************************************************************************
 * boards/t962/src/t962_pwm.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Lower half for the NuttX PWM driver (/dev/pwm0) driving the cooling fan
 * (PWM4, P0.8) and the heater (PWM6, P0.9) on one shared, slow period.
 *
 * Both outputs are active low: each goes through two 74HC04 inverters to
 * the cathode of a MOC3021 random-phase opto-TRIAC.  A single edge PWM
 * output is high from the start of the period until its match, so the
 * match register holds the OFF time.  The duty given to the driver is the
 * fraction of the period the load is ON.
 *
 * 0% and 100% are not left to the PWM: the pin goes back to GPIO, driven
 * high for off or low for fully on.  Every path to "off" sets the GPIO
 * level high before the pin leaves the PWM function, so it never
 * glitches on.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/param.h>

#include <errno.h>
#include <stdint.h>

#include <nuttx/irq.h>
#include <nuttx/timers/pwm.h>

#include <arch/board/t962_io.h>

#include "arm_internal.h"
#include "chip.h"
#include "lpc214x_pinsel.h"

#include "t962.h"

#ifdef CONFIG_PWM

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PWM(reg)        (LPC214X_PWM_BASE + LPC214X_PWM_##reg##_OFFSET)
#define FIO0(reg)       (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)

#define PWM_TCR_CEN     (1 << 0)
#define PWM_TCR_RESET   (1 << 1)
#define PWM_TCR_PWMEN   (1 << 3)
#define PWM_MCR_MR0R    (1 << 1)
#define PWM_PCR_ENA(n)  (1 << (8 + (n)))
#define PWM_LER(n)      (1 << (n))

/* Counts per period */

#define PWM_STEPS       1000

#define PWM_MIN_FREQ    1
#define PWM_MAX_FREQ    100
#define PWM_DEF_FREQ    5

/* PINSEL0 function 2 is PWM4 on P0.8 and PWM6 on P0.9 */

#define PINSEL0_SHIFT(pin) (2 * (pin))
#define PINSEL0_MASK(pin)  (3 << PINSEL0_SHIFT(pin))
#define PINSEL0_PWM(pin)   (2 << PINSEL0_SHIFT(pin))

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct t962_pwmchan_s
{
  uint8_t  match;     /* PWM match register / channel number */
  uint8_t  pin;       /* Port 0 pin */
  uint32_t mroffset;  /* Match register offset */
};

struct t962_pwm_s
{
  FAR const struct pwm_ops_s *ops;  /* Must be first */
  uint32_t frequency;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int t962_pwm_setup(FAR struct pwm_lowerhalf_s *dev);
static int t962_pwm_shutdown(FAR struct pwm_lowerhalf_s *dev);
static int t962_pwm_start(FAR struct pwm_lowerhalf_s *dev,
                          FAR const struct pwm_info_s *info);
static int t962_pwm_stop(FAR struct pwm_lowerhalf_s *dev);
static int t962_pwm_ioctl(FAR struct pwm_lowerhalf_s *dev,
                          int cmd, unsigned long arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct pwm_ops_s g_pwm_ops =
{
  .setup    = t962_pwm_setup,
  .shutdown = t962_pwm_shutdown,
  .start    = t962_pwm_start,
  .stop     = t962_pwm_stop,
  .ioctl    = t962_pwm_ioctl,
};

static struct t962_pwm_s g_pwm =
{
  .ops = &g_pwm_ops,
};

static const struct t962_pwmchan_s g_pwmchan[] =
{
  { T962_PWM_FAN,    8, LPC214X_PWM_MR4_OFFSET },
  { T962_PWM_HEATER, 9, LPC214X_PWM_MR6_OFFSET },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const struct t962_pwmchan_s *t962_pwm_chan(int channel)
{
  int i;

  for (i = 0; i < nitems(g_pwmchan); i++)
    {
      if (g_pwmchan[i].match == channel)
        {
          return &g_pwmchan[i];
        }
    }

  return NULL;
}

static void t962_pwm_setfreq(uint32_t frequency)
{
  putreg32(T962_PCLK / (frequency * PWM_STEPS) - 1, PWM(PR));
  putreg32(PWM_STEPS, PWM(MR0));
  putreg32(PWM_LER(0), PWM(LER));
}

/* on: ON counts, 0..PWM_STEPS */

static void t962_pwm_setduty(FAR const struct t962_pwmchan_s *chan,
                             uint32_t on)
{
  uint32_t bit = UINT32_C(1) << chan->pin;
  irqstate_t flags;

  if (on > 0 && on < PWM_STEPS)
    {
      putreg32(PWM_STEPS - on, LPC214X_PWM_BASE + chan->mroffset);
      putreg32(PWM_LER(chan->match), PWM(LER));
    }

  flags = up_irq_save();

  if (on == 0)
    {
      putreg32(bit, FIO0(SET));
      modifyreg32(LPC214X_PINSEL0, PINSEL0_MASK(chan->pin), 0);
    }
  else if (on >= PWM_STEPS)
    {
      putreg32(bit, FIO0(CLR));
      modifyreg32(LPC214X_PINSEL0, PINSEL0_MASK(chan->pin), 0);
    }
  else
    {
      modifyreg32(LPC214X_PINSEL0, PINSEL0_MASK(chan->pin),
                  PINSEL0_PWM(chan->pin));
      putreg32(bit, FIO0(SET));
    }

  up_irq_restore(flags);
}

static int t962_pwm_setup(FAR struct pwm_lowerhalf_s *dev)
{
  FAR struct t962_pwm_s *priv = (FAR struct t962_pwm_s *)dev;
  int i;

  t962_outputs_safe();

  priv->frequency = PWM_DEF_FREQ;

  putreg32(PWM_TCR_RESET, PWM(TCR));
  t962_pwm_setfreq(priv->frequency);
  putreg32(PWM_MCR_MR0R, PWM(MCR));

  for (i = 0; i < nitems(g_pwmchan); i++)
    {
      putreg32(PWM_STEPS, LPC214X_PWM_BASE + g_pwmchan[i].mroffset);
    }

  putreg32(PWM_PCR_ENA(T962_PWM_FAN) | PWM_PCR_ENA(T962_PWM_HEATER),
           PWM(PCR));
  putreg32(PWM_TCR_CEN | PWM_TCR_PWMEN, PWM(TCR));
  return OK;
}

static int t962_pwm_shutdown(FAR struct pwm_lowerhalf_s *dev)
{
  t962_outputs_safe();
  putreg32(PWM_TCR_RESET, PWM(TCR));
  return OK;
}

static int t962_pwm_start(FAR struct pwm_lowerhalf_s *dev,
                          FAR const struct pwm_info_s *info)
{
  FAR struct t962_pwm_s *priv = (FAR struct t962_pwm_s *)dev;
  FAR const struct t962_pwmchan_s *chan;
  int i;

  if (info->frequency < PWM_MIN_FREQ || info->frequency > PWM_MAX_FREQ)
    {
      return -EINVAL;
    }

  for (i = 0; i < CONFIG_PWM_NCHANNELS; i++)
    {
      int channel = info->channels[i].channel;

      if (channel == -1)
        {
          break;
        }

      if (channel != 0 && t962_pwm_chan(channel) == NULL)
        {
          return -EINVAL;
        }
    }

  if (info->frequency != priv->frequency)
    {
      priv->frequency = info->frequency;
      t962_pwm_setfreq(priv->frequency);
    }

  for (i = 0; i < CONFIG_PWM_NCHANNELS; i++)
    {
      int channel = info->channels[i].channel;
      uint32_t on;

      if (channel == -1)
        {
          break;
        }

      chan = t962_pwm_chan(channel);
      if (chan == NULL)
        {
          continue;
        }

      on = ((uint64_t)info->channels[i].duty * PWM_STEPS + b16HALF) >> 16;
      t962_pwm_setduty(chan, on);
    }

  return OK;
}

static int t962_pwm_stop(FAR struct pwm_lowerhalf_s *dev)
{
  t962_outputs_safe();
  return OK;
}

static int t962_pwm_ioctl(FAR struct pwm_lowerhalf_s *dev,
                          int cmd, unsigned long arg)
{
  return -ENOTTY;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962_pwm_initialize(void)
{
  return pwm_register("/dev/pwm0", (FAR struct pwm_lowerhalf_s *)&g_pwm);
}

#endif /* CONFIG_PWM */

/****************************************************************************
 * boards/t962/src/t962_gpio.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * /dev/buzzer (P0.21, self-oscillating buzzer) and /dev/sysfan (P0.25,
 * electronics fan through a 2N7000) as NuttX GPIO output pins.  Both are
 * active high and were set up as low outputs in lpc214x_boardinitialize().
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdint.h>

#include <nuttx/ioexpander/gpio.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

#ifdef CONFIG_DEV_GPIO

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FIO0(reg)  (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct t962_gpio_s
{
  struct gpio_dev_s gpio;   /* Must be first */
  uint32_t pin;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int t962_gpio_read(FAR struct gpio_dev_s *dev, FAR bool *value);
static int t962_gpio_write(FAR struct gpio_dev_s *dev, bool value);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct gpio_operations_s g_t962_gpio_ops =
{
  .go_read  = t962_gpio_read,
  .go_write = t962_gpio_write,
};

static struct t962_gpio_s g_buzzer =
{
  .gpio =
  {
    .gp_pintype = GPIO_OUTPUT_PIN,
    .gp_ops     = &g_t962_gpio_ops,
  },
  .pin = T962_BUZZER,
};

static struct t962_gpio_s g_sysfan =
{
  .gpio =
  {
    .gp_pintype = GPIO_OUTPUT_PIN,
    .gp_ops     = &g_t962_gpio_ops,
  },
  .pin = T962_SYSFAN,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int t962_gpio_read(FAR struct gpio_dev_s *dev, FAR bool *value)
{
  FAR struct t962_gpio_s *priv = (FAR struct t962_gpio_s *)dev;

  *value = (getreg32(FIO0(PIN)) & priv->pin) != 0;
  return OK;
}

static int t962_gpio_write(FAR struct gpio_dev_s *dev, bool value)
{
  FAR struct t962_gpio_s *priv = (FAR struct t962_gpio_s *)dev;

  putreg32(priv->pin, value ? FIO0(SET) : FIO0(CLR));
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962_gpio_initialize(void)
{
  int ret;

  ret = gpio_pin_register_byname(&g_buzzer.gpio, "buzzer");
  if (ret >= 0)
    {
      ret = gpio_pin_register_byname(&g_sysfan.gpio, "sysfan");
    }

  return ret;
}

#endif /* CONFIG_DEV_GPIO */

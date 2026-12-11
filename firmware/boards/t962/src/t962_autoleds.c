/****************************************************************************
 * boards/t962/src/t962_autoleds.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * OS status on the red LED (P0.31, active low).  See board.h for the
 * meaning of each state.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <nuttx/board.h>
#include <arch/board/board.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

#ifdef CONFIG_ARCH_LEDS

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static inline void led_set(bool on)
{
  /* Active low.  P0.31 is output only and cannot be read back. */

  putreg32(T962_LED, LPC214X_FIO0_BASE +
           (on ? LPC214X_FIO_CLR_OFFSET : LPC214X_FIO_SET_OFFSET));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void board_autoled_initialize(void)
{
  led_set(false);
}

void board_autoled_on(int led)
{
  /* A crash blinks the LED: make sure the oven is off first */

  if (led == LED_PANIC)
    {
      t962_outputs_safe();
    }

  if (led == LED_STACKCREATED || led == LED_PANIC)
    {
      led_set(true);
    }
}

void board_autoled_off(int led)
{
  if (led == LED_PANIC)
    {
      led_set(false);
    }
}

#endif /* CONFIG_ARCH_LEDS */

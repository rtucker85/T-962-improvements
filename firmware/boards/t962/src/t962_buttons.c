/****************************************************************************
 * boards/t962/src/t962_buttons.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Polled lower half for the NuttX button driver (/dev/buttons).  Only
 * three of the five keys are on external interrupt pins, so a watchdog
 * timer samples all of them every POLL_TICKS and reports a key once it
 * reads the same twice in a row.  The keys are active low with pull-ups.
 *
 *   F1 P0.23   F2 P0.15   F3 P0.16   F4 P0.4   S P0.20
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/param.h>

#include <stdint.h>

#include <nuttx/clock.h>
#include <nuttx/irq.h>
#include <nuttx/wdog.h>
#include <nuttx/input/buttons.h>

#include <arch/board/t962_io.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

#ifdef CONFIG_INPUT_BUTTONS

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FIO0(reg)    (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)

#define POLL_TICKS   MAX(MSEC2TICK(10), 1)
#define ALL_BUTTONS  ((1 << T962_NBUTTONS) - 1)

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static btn_buttonset_t t962_btn_supported(
                         FAR const struct btn_lowerhalf_s *lower);
static btn_buttonset_t t962_btn_buttons(
                         FAR const struct btn_lowerhalf_s *lower);
static void t962_btn_enable(FAR const struct btn_lowerhalf_s *lower,
                            btn_buttonset_t press, btn_buttonset_t release,
                            btn_handler_t handler, FAR void *arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Port 0 pin of each button bit, in T962_BTN_* order */

static const uint8_t g_btn_pins[T962_NBUTTONS] =
{
  23, 15, 16, 4, 20
};

static const struct btn_lowerhalf_s g_btn_lower =
{
  .bl_supported = t962_btn_supported,
  .bl_buttons   = t962_btn_buttons,
  .bl_enable    = t962_btn_enable,
};

static struct
{
  struct wdog_s   wdog;
  btn_handler_t   handler;
  FAR void       *arg;
  btn_buttonset_t mask;     /* Press | release events wanted */
  btn_buttonset_t last;     /* Previous raw sample */
  btn_buttonset_t stable;   /* Debounced state */
} g_btn;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static btn_buttonset_t t962_btn_sample(void)
{
  uint32_t pins = ~getreg32(FIO0(PIN));
  btn_buttonset_t set = 0;
  int i;

  for (i = 0; i < T962_NBUTTONS; i++)
    {
      if (pins & (UINT32_C(1) << g_btn_pins[i]))
        {
          set |= 1 << i;
        }
    }

  return set;
}

static void t962_btn_poll(wdparm_t arg)
{
  btn_buttonset_t now = t962_btn_sample();

  if (now == g_btn.last && now != g_btn.stable)
    {
      g_btn.stable = now;
      if (g_btn.handler != NULL)
        {
          g_btn.handler(&g_btn_lower, g_btn.arg);
        }
    }

  g_btn.last = now;
  wd_start(&g_btn.wdog, POLL_TICKS, t962_btn_poll, 0);
}

static btn_buttonset_t t962_btn_supported(
                         FAR const struct btn_lowerhalf_s *lower)
{
  return ALL_BUTTONS;
}

static btn_buttonset_t t962_btn_buttons(
                         FAR const struct btn_lowerhalf_s *lower)
{
  return t962_btn_sample();
}

static void t962_btn_enable(FAR const struct btn_lowerhalf_s *lower,
                            btn_buttonset_t press, btn_buttonset_t release,
                            btn_handler_t handler, FAR void *arg)
{
  irqstate_t flags = enter_critical_section();

  g_btn.mask = press | release;
  if (g_btn.mask != 0 && handler != NULL)
    {
      g_btn.handler = handler;
      g_btn.arg     = arg;
      g_btn.last    = t962_btn_sample();
      g_btn.stable  = g_btn.last;
      wd_start(&g_btn.wdog, POLL_TICKS, t962_btn_poll, 0);
    }
  else
    {
      wd_cancel(&g_btn.wdog);
      g_btn.handler = NULL;
      g_btn.arg     = NULL;
    }

  leave_critical_section(flags);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962_buttons_initialize(void)
{
  return btn_register("/dev/buttons", &g_btn_lower);
}

#endif /* CONFIG_INPUT_BUTTONS */

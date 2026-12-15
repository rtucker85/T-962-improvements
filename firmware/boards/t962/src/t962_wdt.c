/****************************************************************************
 * boards/t962/src/t962_wdt.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Lower half for the NuttX watchdog driver (/dev/watchdog0) on the LPC214x
 * WDT.  The WDT counts PCLK/4 and resets the chip when it expires.  Once
 * started it cannot be stopped, so stop() fails.  The cause of the last
 * reset is reported at boot from RSIR (see t962_bringup.c).  A board
 * ioctl hands over to the boot loader.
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
#include <nuttx/timers/watchdog.h>

#include <arch/board/t962_bootloader.h>
#include <arch/board/t962_io.h>

#include "arm_internal.h"
#include "chip.h"
#include "lpc214x_uart.h"

#include "t962.h"

#ifdef CONFIG_WATCHDOG

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WD(reg)          (LPC214X_WD_BASE + LPC214X_WD_##reg##_OFFSET)

#define WDMOD_WDEN       (1 << 0)
#define WDMOD_WDRESET    (1 << 1)

#define WDT_CLK          (T962_PCLK / 4)
#define WDT_TICKS_PER_MS (WDT_CLK / 1000)
#define WDT_MIN_TC       0xff
#define WDT_MAX_MS       (UINT32_MAX / WDT_TICKS_PER_MS)

#ifndef CONFIG_WATCHDOG_TIMEOUT_MS
#  define WDT_DEFAULT_MS 2000
#else
#  define WDT_DEFAULT_MS CONFIG_WATCHDOG_TIMEOUT_MS
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct t962_wdt_s
{
  FAR const struct watchdog_ops_s *ops;   /* Must be first */
  uint32_t timeout;                       /* ms */
  bool     started;
};

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int t962_wdt_start(FAR struct watchdog_lowerhalf_s *lower);
static int t962_wdt_stop(FAR struct watchdog_lowerhalf_s *lower);
static int t962_wdt_keepalive(FAR struct watchdog_lowerhalf_s *lower);
static int t962_wdt_getstatus(FAR struct watchdog_lowerhalf_s *lower,
                              FAR struct watchdog_status_s *status);
static int t962_wdt_settimeout(FAR struct watchdog_lowerhalf_s *lower,
                               uint32_t timeout);
static int t962_wdt_ioctl(FAR struct watchdog_lowerhalf_s *lower, int cmd,
                          unsigned long arg);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct watchdog_ops_s g_wdt_ops =
{
  .start      = t962_wdt_start,
  .stop       = t962_wdt_stop,
  .keepalive  = t962_wdt_keepalive,
  .getstatus  = t962_wdt_getstatus,
  .settimeout = t962_wdt_settimeout,
  .ioctl      = t962_wdt_ioctl,
};

static struct t962_wdt_s g_wdt =
{
  .ops     = &g_wdt_ops,
  .timeout = WDT_DEFAULT_MS,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The two feed writes must not be split by an interrupt */

static void t962_wdt_feed(void)
{
  irqstate_t flags = up_irq_save();

  putreg32(0xaa, WD(FEED));
  putreg32(0x55, WD(FEED));

  up_irq_restore(flags);
}

static int t962_wdt_start(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct t962_wdt_s *priv = (FAR struct t962_wdt_s *)lower;

  putreg32(priv->timeout * WDT_TICKS_PER_MS, WD(TC));
  putreg32(WDMOD_WDEN | WDMOD_WDRESET, WD(MOD));
  t962_wdt_feed();
  priv->started = true;
  return OK;
}

static int t962_wdt_stop(FAR struct watchdog_lowerhalf_s *lower)
{
  return -ENOSYS;
}

static int t962_wdt_keepalive(FAR struct watchdog_lowerhalf_s *lower)
{
  t962_wdt_feed();
  return OK;
}

static int t962_wdt_getstatus(FAR struct watchdog_lowerhalf_s *lower,
                              FAR struct watchdog_status_s *status)
{
  FAR struct t962_wdt_s *priv = (FAR struct t962_wdt_s *)lower;

  status->flags    = WDFLAGS_RESET | (priv->started ? WDFLAGS_ACTIVE : 0);
  status->timeout  = priv->timeout;
  status->timeleft = priv->started ?
                     getreg32(WD(TV)) / WDT_TICKS_PER_MS : priv->timeout;
  return OK;
}

static int t962_wdt_settimeout(FAR struct watchdog_lowerhalf_s *lower,
                               uint32_t timeout)
{
  FAR struct t962_wdt_s *priv = (FAR struct t962_wdt_s *)lower;

  if (timeout == 0 || timeout > WDT_MAX_MS)
    {
      return -EINVAL;
    }

  priv->timeout = timeout;
  putreg32(MAX(timeout * WDT_TICKS_PER_MS, WDT_MIN_TC), WD(TC));

  /* A new time constant only loads on a feed */

  if (priv->started)
    {
      t962_wdt_feed();
    }

  return OK;
}

/* Hand over to the boot loader.  Not through a reset: the boot ROM clears
 * the first 8 bytes of RAM, where the request goes, on a watchdog reset.
 * So leave the request, put back the reset state the boot loader relies
 * on, and jump to its reset vector, as the boot ROM would.
 *
 * - The WDT cannot be stopped and the boot loader never feeds it: give it
 *   the longest time constant (about 26 minutes at 11.06 MHz), longer
 *   than the boot loader's wait and any transfer.
 * - PLL and MAM off: the boot loader times flash programming (IAP) and
 *   its delays for the crystal, 11.0592 MHz.
 * - Timer 0 is NuttX's system tick, with match reset; the boot loader
 *   counts milliseconds on it and needs it free running.  UART0 back to
 *   no interrupts and no fractional divider; the boot loader sets the
 *   rest.  Every interrupt source off at the VIC.
 */

static void t962_wdt_bootloader(void)
{
  FAR volatile uint32_t *magic =
    (FAR volatile uint32_t *)T962_BOOT_MAGIC_ADDR;

  t962_outputs_safe();
  up_irq_save();
  __asm__ __volatile__ ("msr cpsr_c, #0xd3");   /* SVC, IRQ and FIQ off */

  putreg32(0xffffffff, LPC214X_VIC_BASE + LPC214X_VIC_INTENCLEAR_OFFSET);

  putreg32(0xffffffff, WD(TC));
  putreg32(0xaa, WD(FEED));
  putreg32(0x55, WD(FEED));

  /* Let the console finish, then UART0 to its reset state but the pins */

  while ((getreg32(LPC214X_UART0_BASE + LPC214X_UART_LSR_OFFSET) &
          LPC214X_LSR_TEMT) == 0)
    {
    }

  putreg32(0, LPC214X_UART0_BASE + LPC214X_UART_IER_OFFSET);
  putreg32(0x10, LPC214X_UART0_BASE + LPC214X_UART_FDR_OFFSET);

  putreg32(2, LPC214X_TMR0_BASE + LPC214X_TMR_TCR_OFFSET);
  putreg32(0, LPC214X_TMR0_BASE + LPC214X_TMR_MCR_OFFSET);
  putreg32(0, LPC214X_TMR0_BASE + LPC214X_TMR_CCR_OFFSET);
  putreg32(0, LPC214X_TMR0_BASE + LPC214X_TMR_EMR_OFFSET);
  putreg32(0, LPC214X_TMR0_BASE + LPC214X_TMR_CTCR_OFFSET);
  putreg32(0xff, LPC214X_TMR0_BASE + LPC214X_TMR_IR_OFFSET);

  /* Disconnect the PLL, then turn it off; each change needs a feed */

  putreg32(1, LPC214X_PLL_BASE + LPC214X_PLL_CON_OFFSET);
  putreg32(0xaa, LPC214X_PLL_BASE + LPC214X_PLL_FEED_OFFSET);
  putreg32(0x55, LPC214X_PLL_BASE + LPC214X_PLL_FEED_OFFSET);
  putreg32(0, LPC214X_PLL_BASE + LPC214X_PLL_CON_OFFSET);
  putreg32(0xaa, LPC214X_PLL_BASE + LPC214X_PLL_FEED_OFFSET);
  putreg32(0x55, LPC214X_PLL_BASE + LPC214X_PLL_FEED_OFFSET);

  putreg32(0, LPC214X_MAM_BASE + LPC214X_MAM_CR_OFFSET);
  putreg32(7, LPC214X_MAM_BASE + LPC214x_MAM_TIM_OFFSET);
  putreg32(0, LPC214X_APBDIV);

  magic[0] = T962_BOOT_REQ_UPDATE;
  magic[1] = ~(uint32_t)T962_BOOT_REQ_UPDATE;

  __asm__ __volatile__ ("bx %0" : : "r" (0) : "memory");

  for (; ; )
    {
    }
}

static int t962_wdt_ioctl(FAR struct watchdog_lowerhalf_s *lower, int cmd,
                          unsigned long arg)
{
  if (cmd == T962_WDIOC_RESETBYWDT && arg != 0)
    {
      *(FAR int *)arg = g_t962_reset_by_wdt;
      return OK;
    }

  if (cmd == T962_WDIOC_BOOTLOADER)
    {
      t962_wdt_bootloader();
    }

  return -ENOTTY;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962_watchdog_initialize(void)
{
  return watchdog_register("/dev/watchdog0",
                           (FAR struct watchdog_lowerhalf_s *)&g_wdt) ?
         OK : -ENODEV;
}

#endif /* CONFIG_WATCHDOG */

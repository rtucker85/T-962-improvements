/****************************************************************************
 * boards/t962/src/t962_wdt.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Lower half for the NuttX watchdog driver (/dev/watchdog0) on the LPC214x
 * WDT.  The WDT counts PCLK/4 and resets the chip when it expires.  Once
 * started it cannot be stopped, so stop() fails.  The cause of the last
 * reset is reported at boot from RSIR (see t962_bringup.c).  A board
 * ioctl also uses the WDT to reset into the boot loader.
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

/* Reset into the boot loader: leave it the request in RAM, then let the
 * watchdog expire at once.  The WDT cannot be stopped, but a new time
 * constant still loads on the next feed, started or not.  The SRAM holds
 * the last word written in a buffer until the next write, and a reset
 * loses it, so the last word is written twice (see t962_bootloader.h).
 */

static void t962_wdt_bootloader(void)
{
  FAR volatile uint32_t *magic =
    (FAR volatile uint32_t *)T962_BOOT_MAGIC_ADDR;

  t962_outputs_safe();
  up_irq_save();

  magic[0] = T962_BOOT_REQ_UPDATE;
  magic[1] = ~(uint32_t)T962_BOOT_REQ_UPDATE;
  magic[1] = ~(uint32_t)T962_BOOT_REQ_UPDATE;

  putreg32(WDT_MIN_TC, WD(TC));
  putreg32(WDMOD_WDEN | WDMOD_WDRESET, WD(MOD));
  putreg32(0xaa, WD(FEED));
  putreg32(0x55, WD(FEED));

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

#ifdef CONFIG_T962_BOOT_UPDATE
  if (cmd == T962_WDIOC_BOOTCHECK && arg != 0)
    {
      FAR struct t962_bootinfo_s *info = (FAR struct t962_bootinfo_s *)arg;

      info->installed = t962_boot_compare(&info->size, &info->crc);
      t962_boot_version(info->version, sizeof(info->version));
      return OK;
    }

  if (cmd == T962_WDIOC_BOOTINSTALL)
    {
      return t962_boot_install(t962_wdt_feed);
    }
#endif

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

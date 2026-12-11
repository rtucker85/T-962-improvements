/****************************************************************************
 * boards/t962/src/t962_bringup.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>
#include <syslog.h>

#include <nuttx/board.h>
#include <nuttx/eeprom/eeprom.h>
#include <nuttx/i2c/i2c_master.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Reset Source Identification Register (not in the lpc214x arch headers) */

#define LPC214X_RSIR          (LPC214X_SCB_BASE + 0x180)
#define RSIR_POR              (1 << 0)
#define RSIR_EXTR             (1 << 1)
#define RSIR_WDTR             (1 << 2)
#define RSIR_BODR             (1 << 3)

/* In-Application Programming entry point in the boot ROM (Thumb code).
 * IAP uses the top 32 bytes of RAM, which CONFIG_RAM_SIZE leaves out.
 */

#define IAP_ENTRY             0x7ffffff1
#define IAP_READ_PART_ID      54
#define IAP_CMD_SUCCESS       0

/****************************************************************************
 * Public Data
 ****************************************************************************/

bool g_t962_reset_by_wdt;

/****************************************************************************
 * Private Types
 ****************************************************************************/

typedef void (*iap_entry_t)(uint32_t cmd[], uint32_t result[]);

struct t962_part_s
{
  uint32_t id;
  const char *name;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct t962_part_s g_parts[] =
{
  { 0x0002ff01, "LPC2131(/01)" },
  { 0x0002ff11, "LPC2132(/01)" },
  { 0x0002ff12, "LPC2134(/01)" },
  { 0x0002ff23, "LPC2136(/01)" },
  { 0x0002ff25, "LPC2138(/01)" },
  { 0x0402ff01, "LPC2141" },
  { 0x0402ff11, "LPC2142" },
  { 0x0402ff12, "LPC2144" },
  { 0x0402ff23, "LPC2146" },
  { 0x0402ff25, "LPC2148" },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t t962_part_id(void)
{
  uint32_t cmd[1] =
  {
    IAP_READ_PART_ID
  };

  uint32_t result[2] =
  {
    0
  };

  ((iap_entry_t)IAP_ENTRY)(cmd, result);
  return result[0] == IAP_CMD_SUCCESS ? result[1] : 0;
}

static const char *t962_part_name(uint32_t id)
{
  for (unsigned int i = 0; i < sizeof(g_parts) / sizeof(g_parts[0]); i++)
    {
      if (g_parts[i].id == id)
        {
          return g_parts[i].name;
        }
    }

  return "unknown";
}

static unused_code void t962_check(int ret, FAR const char *what)
{
  if (ret < 0)
    {
      syslog(LOG_ERR, "t962: %s failed: %d\n", what, ret);
    }
}

static void t962_drivers_initialize(void)
{
  FAR struct i2c_master_s *i2c = NULL;

  UNUSED(i2c);

  t962_timer_initialize();

#ifdef CONFIG_T962_TEMP_ANALOG
  t962_adc_initialize();
#endif

#ifdef CONFIG_DEV_GPIO
  t962_check(t962_gpio_initialize(), "gpio");
#endif

#ifdef CONFIG_INPUT_BUTTONS
  t962_check(t962_buttons_initialize(), "buttons");
#endif

#ifdef CONFIG_WATCHDOG
  t962_check(t962_watchdog_initialize(), "watchdog");
#endif

#ifdef CONFIG_PWM
  t962_check(t962_pwm_initialize(), "pwm");
#endif

#ifdef CONFIG_VIDEO_FB
  t962_check(t962_lcd_initialize(), "lcd");
#endif

#ifdef CONFIG_I2C
  i2c = t962_i2c_initialize();
#  ifdef CONFIG_I2C_DRIVER
  t962_check(i2c_register(i2c, 0), "i2c");
#  endif
#  ifdef CONFIG_I2C_EE_24XX
  t962_check(ee24xx_initialize(i2c, 0x50, "/dev/eeprom", EEPROM_24XX02,
                               false), "eeprom");
#  endif
#endif

#ifdef CONFIG_T962_TEMP
  t962_check(t962_temp_initialize(i2c), "temp");
#endif
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

#ifdef CONFIG_BOARD_LATE_INITIALIZE
void board_late_initialize(void)
{
  uint32_t rsir = getreg32(LPC214X_RSIR);
  uint32_t id = t962_part_id();

  putreg32(RSIR_POR | RSIR_EXTR | RSIR_WDTR | RSIR_BODR, LPC214X_RSIR);

  /* The bits accumulate until cleared: a watchdog reset is one where WDTR
   * is set and nothing since (power on, the reset pin) has set another.
   */

  g_t962_reset_by_wdt = (rsir & RSIR_WDTR) != 0 &&
                        (rsir & (RSIR_POR | RSIR_EXTR | RSIR_BODR)) == 0;

  syslog(LOG_INFO, "t962: %s (0x%08lx), reset:%s%s%s%s\n",
         t962_part_name(id), (unsigned long)id,
         (rsir & RSIR_POR)  ? " POR"   : "",
         (rsir & RSIR_EXTR) ? " EXT"   : "",
         (rsir & RSIR_WDTR) ? " WDT"   : "",
         (rsir & RSIR_BODR) ? " BOD"   : "");

  t962_drivers_initialize();
}
#endif

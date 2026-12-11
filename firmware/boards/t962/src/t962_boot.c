/****************************************************************************
 * boards/t962/src/t962_boot.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

#include "arm_internal.h"
#include "chip.h"
#include "lpc214x_pinsel.h"

#include "t962.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* PINSEL0 bits 16-19 select the functions of P0.8 (COOL) and P0.9 (HEAT) */

#define PINSEL0_P08_P09_MASK  (0x000f0000)

#define FIO0(reg)  (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)
#define FIO1(reg)  (LPC214X_FIO1_BASE + LPC214X_FIO_##reg##_OFFSET)

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: t962_outputs_safe
 *
 * Description:
 *   Return the heater and cooling fan pins to GPIO and drive them high,
 *   which switches both TRIACs off (each output goes through two 74HC04
 *   inverters to the cathode of an opto-coupler LED).  Safe to call from
 *   any context.
 *
 ****************************************************************************/

void t962_outputs_safe(void)
{
  irqstate_t flags = up_irq_save();

  putreg32(T962_COOL | T962_HEAT, FIO0(SET));
  modifyreg32(FIO0(DIR), 0, T962_COOL | T962_HEAT);
  modifyreg32(LPC214X_PINSEL0, PINSEL0_P08_P09_MASK, 0);

  up_irq_restore(flags);
}

/****************************************************************************
 * Name: lpc214x_boardinitialize
 *
 * Description:
 *   Called from lpc214x_head.S right after .bss/.data are set up, before
 *   the console and the OS.  Until here every pin is still an input, so
 *   this is where the outputs get their safe levels.
 *
 ****************************************************************************/

void lpc214x_boardinitialize(void)
{
  /* Use the fast GPIO registers on both ports */

  putreg32(0x03, LPC214X_SCS);
  putreg32(0, FIO0(MASK));
  putreg32(0, FIO1(MASK));

  /* Make sure P0.8 and P0.9 are GPIO (UART1 is disabled in the config,
   * but never let anything else claim them here).
   */

  modifyreg32(LPC214X_PINSEL0, PINSEL0_P08_P09_MASK, 0);

  /* Set the levels first, then turn the pins into outputs, so no output
   * ever drives the wrong level.
   */

  putreg32(T962_P0_BOOT_HIGH, FIO0(SET));
  putreg32(T962_P0_OUTPUTS & ~T962_P0_BOOT_HIGH, FIO0(CLR));
  putreg32(T962_P0_OUTPUTS, FIO0(DIR));

  /* LCD data bus: inputs until the LCD driver takes it */

  putreg32(0, FIO1(DIR));
}

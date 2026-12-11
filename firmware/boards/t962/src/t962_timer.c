/****************************************************************************
 * boards/t962/src/t962_timer.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Timer 1 counts PCLK with no prescaler and never resets (it wraps every
 * 77 s).  Its count times the short busy waits of the 1-Wire and LCD
 * drivers, and match register 0 interrupts T962_ADC_RATE times a second
 * to sample the ADC.  Timer 0 belongs to the NuttX system tick.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdint.h>

#include <nuttx/arch.h>
#include <nuttx/irq.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TMR1(reg)        (LPC214X_TMR1_BASE + LPC214X_TMR_##reg##_OFFSET)

#define TMR_IR_MR0       (1 << 0)
#define TMR_TCR_EN       (1 << 0)
#define TMR_TCR_RESET    (1 << 1)
#define TMR_MCR_MR0I     (1 << 0)

#define SAMPLE_TICKS     (T962_PCLK / T962_ADC_RATE)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int t962_timer_isr(int irq, FAR void *context, FAR void *arg)
{
  putreg32(TMR_IR_MR0, TMR1(IR));
  putreg32(getreg32(TMR1(MR0)) + SAMPLE_TICKS, TMR1(MR0));

  t962_adc_sample();
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void t962_timer_initialize(void)
{
  putreg32(TMR_TCR_RESET, TMR1(TCR));
  putreg32(0, TMR1(PR));
  putreg32(0, TMR1(MCR));
  putreg32(0xff, TMR1(IR));
  putreg32(TMR_TCR_EN, TMR1(TCR));

#ifdef CONFIG_T962_TEMP_ANALOG
  putreg32(getreg32(TMR1(TC)) + SAMPLE_TICKS, TMR1(MR0));
  putreg32(TMR_MCR_MR0I, TMR1(MCR));

  irq_attach(LPC214X_TIMER1_IRQ, t962_timer_isr, NULL);
  up_enable_irq(LPC214X_TIMER1_IRQ);
#else
  UNUSED(t962_timer_isr);
#endif
}

uint32_t t962_ticks(void)
{
  return getreg32(TMR1(TC));
}

void t962_busywait(uint32_t ticks)
{
  uint32_t start = getreg32(TMR1(TC));

  while (getreg32(TMR1(TC)) - start < ticks)
    {
    }
}

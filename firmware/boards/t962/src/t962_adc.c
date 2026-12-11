/****************************************************************************
 * boards/t962/src/t962_adc.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The TLC272 thermocouple amplifiers feed P0.28 (AD0.1, TC1) and P0.29
 * (AD0.2, TC2).  The ADC converts both channels continuously in burst
 * mode; the Timer 1 interrupt picks up the latest result of each channel
 * T962_ADC_RATE times a second and sums T962_ADC_NACCUM of them, which
 * adds two bits of resolution and averages out mains pickup.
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

#define AD0(reg)          (LPC214X_AD0_BASE + LPC214X_AD_##reg##_OFFSET)
#define PCONP             (LPC214X_SCB_BASE + LPC214X_PCONP_OFFSET)

#define PCONP_PCAD0       (1 << 12)

#define ADCR_SEL(ch)      (1 << (ch))
#define ADCR_CLKDIV_SHIFT 8
#define ADCR_BURST        (1 << 16)
#define ADCR_PDN          (1 << 21)

#define ADDR_DONE         (1u << 31)
#define ADDR_RESULT(v)    (((v) >> 6) & 0x3ff)

#define ADC_CLOCK         4000000   /* 4.5 MHz at most */

/* PINSEL1: P0.28 = AD0.1 (bits 24-25 = 01), P0.29 = AD0.2 (26-27 = 01) */

#define PINSEL1_ADC_MASK  (0x0f << 24)
#define PINSEL1_ADC       (0x05 << 24)

#define NCHANNELS         2

/* The sum of T962_ADC_NACCUM 10-bit samples is shifted to 14 bits */

#define SUM_SHIFT         2

/****************************************************************************
 * Private Data
 ****************************************************************************/

struct adc_chan_s
{
  uint32_t sum;
  uint16_t count;
  int16_t  result;
};

static struct adc_chan_s g_adc[NCHANNELS];

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void t962_adc_initialize(void)
{
  int i;

  for (i = 0; i < NCHANNELS; i++)
    {
      g_adc[i].sum    = 0;
      g_adc[i].count  = 0;
      g_adc[i].result = -1;
    }

  modifyreg32(PCONP, 0, PCONP_PCAD0);
  modifyreg32(LPC214X_PINSEL1, PINSEL1_ADC_MASK, PINSEL1_ADC);

  putreg32(ADCR_SEL(1) | ADCR_SEL(2) |
           ((T962_PCLK / ADC_CLOCK) << ADCR_CLKDIV_SHIFT) |
           ADCR_BURST | ADCR_PDN, AD0(ADCR));
}

/* Called from the Timer 1 interrupt */

void t962_adc_sample(void)
{
  int i;

  for (i = 0; i < NCHANNELS; i++)
    {
      FAR struct adc_chan_s *chan = &g_adc[i];
      uint32_t v = getreg32(AD0(ADDR1) + 4 * i);

      if ((v & ADDR_DONE) == 0)
        {
          continue;
        }

      chan->sum += ADDR_RESULT(v);
      if (++chan->count >= T962_ADC_NACCUM)
        {
          chan->result = (int16_t)(chan->sum >> SUM_SHIFT);
          chan->sum    = 0;
          chan->count  = 0;
        }
    }
}

/* channel: 1 = TC1, 2 = TC2 */

int t962_adc_read(int channel)
{
  if (channel < 1 || channel > NCHANNELS)
    {
      return -1;
    }

  return g_adc[channel - 1].result;
}

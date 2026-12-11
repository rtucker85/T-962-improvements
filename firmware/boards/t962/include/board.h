/****************************************************************************
 * boards/t962/include/board.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Board definitions for the stock T-962 reflow oven controller
 * (LPC2134/01 or LPC2144, 128 kB flash, 16 kB RAM).
 *
 ****************************************************************************/

#ifndef __BOARDS_T962_INCLUDE_BOARD_H
#define __BOARDS_T962_INCLUDE_BOARD_H

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Clocking *****************************************************************/

/* Crystal Z1 is 11.0592 MHz.  The PLL multiplier must keep CCLK at or below
 * 60 MHz, so M = 5 gives CCLK = 55.296 MHz.  P = 2 puts the CCO at
 * 55.296 * 2 * 2 = 221.184 MHz, inside its 156..320 MHz range.  APB runs at
 * CCLK (the lpc214x serial driver assumes PCLK == CCLK).
 */

#define LPC214X_FOSC      11059200
#define LPC214X_PLL_M     5
#define LPC214X_PLL_P     2
#define LPC214X_APB_DIV   1

#define LPC214X_CCLK      (LPC214X_FOSC * LPC214X_PLL_M)
#define LPC214X_PCLK      (LPC214X_CCLK / LPC214X_APB_DIV)

/* USB is not used, but lpc214x_head.S expects these to be defined */

#define LPC214X_USBPLL_M  4
#define LPC214X_USBPLL_P  2

/* LED definitions **********************************************************/

/* The board has a single red LED on P0.31 (active low).  The OS uses it:
 *
 *   SYMBOL            Value  Meaning                     LED state
 *   ----------------  -----  --------------------------  ---------
 *   LED_STARTED       0      NuttX has been started      off
 *   LED_HEAPALLOCATE  0      Heap has been allocated     off
 *   LED_IRQSENABLED   0      Interrupts enabled          off
 *   LED_STACKCREATED  1      Idle stack created          on
 *   LED_INIRQ         2      In an interrupt             no change
 *   LED_SIGNAL        2      In a signal handler         no change
 *   LED_ASSERTION     2      An assertion failed         no change
 *   LED_PANIC         3      The system has crashed      blinking
 */

#define LED_STARTED       0
#define LED_HEAPALLOCATE  0
#define LED_IRQSENABLED   0
#define LED_STACKCREATED  1
#define LED_INIRQ         2
#define LED_SIGNAL        2
#define LED_ASSERTION     2
#define LED_PANIC         3

#endif /* __BOARDS_T962_INCLUDE_BOARD_H */

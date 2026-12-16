/****************************************************************************
 * boards/t962/src/t962.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pin map of the stock T-962 controller, as documented in
 * hardware/T-962 (KiCad).  All on-board signals are on GPIO port 0 except
 * the LCD data bus (P1.16-P1.23).
 *
 ****************************************************************************/

#ifndef __BOARDS_T962_SRC_T962_H
#define __BOARDS_T962_SRC_T962_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <arch/board/board.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define P0(n)               (UINT32_C(1) << (n))
#define P1(n)               (UINT32_C(1) << (n))

/* Port 0 */

#define T962_UART0_TXD      P0(0)   /* Console / ISP, J1.3 */
#define T962_UART0_RXD      P0(1)   /* Console / ISP, J1.4 */
#define T962_I2C_SCL        P0(2)   /* AT24CS02 EEPROM (U3), 4k7 pull-up */
#define T962_I2C_SDA        P0(3)   /* AT24CS02 EEPROM (U3), 4k7 pull-up */
#define T962_BTN4           P0(4)   /* Keypad, active low */
#define T962_ONEWIRE        P0(7)   /* DS18B20 (U5) + MAX31850 (U6/U8) */
#define T962_COOL           P0(8)   /* Cooling fan, active low (PWM4) */
#define T962_HEAT           P0(9)   /* Heater, active low (PWM6) */
#define T962_LCD_BL         P0(11)  /* LCD backlight, active high */
#define T962_LCD_CS2        P0(12)  /* LCD right half, active high */
#define T962_LCD_CS1        P0(13)  /* LCD left half, active high */
#define T962_ISP            P0(14)  /* ISP entry on reset if low, J1.1 */
#define T962_BTN2           P0(15)  /* Keypad, active low */
#define T962_BTN3           P0(16)  /* Keypad, active low */
#define T962_LCD_E          P0(18)  /* LCD enable, latches on falling edge */
#define T962_LCD_RW         P0(19)  /* LCD 0 = write, 1 = read */
#define T962_BTN5           P0(20)  /* Keypad, active low */
#define T962_BUZZER         P0(21)  /* Buzzer, active high (PWM5) */
#define T962_LCD_RS         P0(22)  /* LCD 0 = command, 1 = data */
#define T962_BTN1           P0(23)  /* Keypad, active low */
#define T962_SYSFAN         P0(25)  /* Electronics fan (2N7000), active high */
#define T962_TC1            P0(28)  /* Analog thermocouple 1 (AD0.1) */
#define T962_TC2            P0(29)  /* Analog thermocouple 2 (AD0.2) */
#define T962_LED            P0(31)  /* Red LED, active low, output only */

/* Port 1 */

#define T962_LCD_DATA_SHIFT 16
#define T962_LCD_DATA       (UINT32_C(0xff) << T962_LCD_DATA_SHIFT)

/* Groups */

#define T962_BUTTONS        (T962_BTN1 | T962_BTN2 | T962_BTN3 | \
                             T962_BTN4 | T962_BTN5)

/* Port 0 outputs and the level each one is driven to at boot.  Heater and
 * cooling fan are off, the buzzer is silent, the LCD bus is idle and the
 * electronics fan runs (the legacy firmware also started with it on).
 */

#define T962_P0_OUTPUTS     (T962_COOL | T962_HEAT | T962_LCD_BL | \
                             T962_LCD_CS1 | T962_LCD_CS2 | T962_LCD_E | \
                             T962_LCD_RW | T962_LCD_RS | T962_BUZZER | \
                             T962_SYSFAN | T962_LED)
#define T962_P0_BOOT_HIGH   (T962_COOL | T962_HEAT | T962_SYSFAN | T962_LED)

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifndef __ASSEMBLY__

/* Called from lpc214x_head.S before the OS starts (see t962_boot.c) */

void lpc214x_boardinitialize(void);

/* Force the heater and cooling fan off (GPIO mode, driven high) */

void t962_outputs_safe(void);

/* t962_timer.c: Timer 1 runs free at PCLK.  It times short busy waits
 * and samples the ADC at T962_ADC_RATE.
 */

#define T962_PCLK           LPC214X_PCLK
#define T962_NS2TICKS(ns)   ((uint32_t)(((uint64_t)(ns) * T962_PCLK + \
                                         999999999) / 1000000000))
#define T962_US2TICKS(us)   T962_NS2TICKS((us) * 1000)

void t962_timer_initialize(void);
uint32_t t962_ticks(void);
void t962_busywait(uint32_t ticks);

#define t962_ndelay(ns)     t962_busywait(T962_NS2TICKS(ns))
#define t962_udelay(us)     t962_busywait(T962_US2TICKS(us))

/* t962_adc.c: TC1 (AD0.1) and TC2 (AD0.2), sampled from the Timer 1
 * interrupt.  t962_adc_read() returns the mean of the last block of
 * samples times 16 (0..16368), or -1 before the first block.
 */

#define T962_ADC_RATE       2000  /* Samples per second per channel */
#define T962_ADC_NACCUM     64    /* Samples per block */

void t962_adc_initialize(void);
void t962_adc_sample(void);
int t962_adc_read(int channel);

/* Driver registration, each a no-op if its NuttX upper half is off */

int t962_gpio_initialize(void);
int t962_buttons_initialize(void);
int t962_watchdog_initialize(void);
int t962_boot_compare(FAR uint32_t *size, FAR uint32_t *crc);
int t962_boot_install(void (*feed)(void));
void t962_boot_version(FAR char *buf, size_t size);

/* True if the watchdog caused the last reset (from RSIR, read at boot) */

extern bool g_t962_reset_by_wdt;
int t962_pwm_initialize(void);
int t962_lcd_initialize(void);

struct i2c_master_s;
FAR struct i2c_master_s *t962_i2c_initialize(void);

/* t962_onewire.c: bit-banged 1-Wire master on P0.7 */

#define OW_ROMSIZE          8

bool ow_reset(void);
void ow_writebyte(uint8_t byte);
uint8_t ow_readbyte(void);
void ow_write(FAR const uint8_t *buf, size_t len);
void ow_read(FAR uint8_t *buf, size_t len);
void ow_select(FAR const uint8_t *rom);
void ow_strongpullup(bool on);
int ow_search(FAR uint8_t (*roms)[OW_ROMSIZE], int maxroms);
uint8_t ow_crc8(FAR const uint8_t *buf, size_t len);

/* t962_sc18is602b.c: I2C to SPI bridge for MAX31855 */

int sc18is602b_probe(FAR struct i2c_master_s *i2c);
int sc18is602b_transfer(FAR struct i2c_master_s *i2c, uint8_t ssmask,
                        FAR uint8_t *data, size_t len);

/* t962_temp.c: /dev/temp */

int t962_temp_initialize(FAR struct i2c_master_s *i2c);

#endif /* __ASSEMBLY__ */
#endif /* __BOARDS_T962_SRC_T962_H */

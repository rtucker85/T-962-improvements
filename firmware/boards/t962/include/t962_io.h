/****************************************************************************
 * boards/t962/include/t962_io.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Interfaces of the T-962 board drivers that applications use, through
 * <arch/board/t962_io.h>.
 *
 *   /dev/watchdog0  NuttX watchdog (LPC214x WDT, cannot be stopped once
 *                   started)
 *   /dev/pwm0       NuttX PWM, channels T962_PWM_FAN and T962_PWM_HEATER.
 *                   Duty is the fraction of time the load is ON; the
 *                   output inversion is handled by the driver.
 *   /dev/buttons    NuttX buttons, bits T962_BTN_*
 *   /dev/buzzer     NuttX GPIO, 1 = beeping
 *   /dev/sysfan     NuttX GPIO, 1 = electronics fan running
 *   /dev/fb0        NuttX framebuffer, 128x64 FB_FMT_Y1, MSB = leftmost
 *                   pixel, 1 = dark pixel.  Call FBIO_UPDATE after drawing.
 *   /dev/eeprom     NuttX 24xx EEPROM (AT24CS02, 256 bytes)
 *   /dev/temp       Thermocouples, read() returns struct t962_temp_s
 *
 ****************************************************************************/

#ifndef __BOARDS_T962_INCLUDE_T962_IO_H
#define __BOARDS_T962_INCLUDE_T962_IO_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* PWM channels (the LPC214x PWM match register numbers) */

#define T962_PWM_FAN        4     /* Cooling fan, P0.8 */
#define T962_PWM_HEATER     6     /* Heater, P0.9 */

/* Button bits as returned by /dev/buttons */

#define T962_BTN_F1         (1 << 0)
#define T962_BTN_F2         (1 << 1)
#define T962_BTN_F3         (1 << 2)
#define T962_BTN_F4         (1 << 3)
#define T962_BTN_S          (1 << 4)
#define T962_NBUTTONS       5

/* /dev/watchdog0 board ioctl: did the watchdog cause the last reset?
 * Argument: FAR int *, set to 1 or 0.  (Include
 * <nuttx/timers/watchdog.h> first.)
 */

#ifdef _WDIOC
#  define T962_WDIOC_RESETBYWDT _WDIOC(0x0f0)
#endif

/* /dev/watchdog0 board ioctl: switch the heater and fan off and reset
 * into the boot loader, which waits for a new firmware image on the
 * console port (see include/t962_bootloader.h).  No argument.  Does not
 * return on the board; fails with ENOTTY where there is no boot loader.
 */

#ifdef _WDIOC
#  define T962_WDIOC_BOOTLOADER _WDIOC(0x0f1)
#endif

/* /dev/watchdog0 board ioctls, with CONFIG_T962_BOOT_UPDATE: the boot
 * loader built into this firmware.  BOOTCHECK fills in a struct
 * t962_bootinfo_s.  BOOTINSTALL writes it to flash sectors 0-1, with
 * interrupts off for about a second; no argument.  It fails with EINVAL
 * if the built-in image is unusable (nothing written), EIO if writing or
 * checking failed (the chip then starts in ISP until `make flash`).
 */

#ifdef _WDIOC
#  define T962_WDIOC_BOOTCHECK   _WDIOC(0x0f2)
#  define T962_WDIOC_BOOTINSTALL _WDIOC(0x0f3)
#endif

struct t962_bootinfo_s
{
  uint32_t size;            /* Built-in boot loader, bytes */
  uint32_t crc;             /* Its CRC-32 */
  int      installed;       /* 1 if flash sectors 0-1 hold it */
  char     version[12];     /* Version of the one in flash, "" if unknown */
};

/* Thermocouple channels */

#define T962_NTC            4

/* struct t962_tc_s source */

#define T962_TC_NONE        0     /* Nothing on this channel */
#define T962_TC_ANALOG      1     /* TLC272 amplifier into the ADC */
#define T962_TC_MAX31850    2     /* MAX31850K on 1-Wire */
#define T962_TC_MAX31855    3     /* MAX31855 behind the SC18IS602B */

/* struct t962_tc_s fault bits */

#define T962_TC_OPEN        (1 << 0)  /* Thermocouple open */
#define T962_TC_SHORT_GND   (1 << 1)  /* Thermocouple shorted to GND */
#define T962_TC_SHORT_VCC   (1 << 2)  /* Thermocouple shorted to VCC */
#define T962_TC_COMM        (1 << 3)  /* Bus or CRC error, value is stale */
#define T962_TC_RANGE       (1 << 4)  /* Analog: ADC at its lower rail */

/* No reading, in the 1/16 degree C fields */

#define T962_TEMP_INVALID   INT16_MIN

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct t962_tc_s
{
  uint8_t source;   /* T962_TC_* */
  uint8_t fault;    /* T962_TC_OPEN ... T962_TC_RANGE */

  /* MAX318xx: hot junction, cold junction compensated, 1/16 degree C.
   * Analog: oversampled ADC count, 0..16368 (14 bits over 0..VREF).
   */

  int16_t hot;

  /* Cold junction, 1/16 degree C.  MAX318xx: its own sensor.  Analog: the
   * DS18B20, or T962_TEMP_INVALID when there is none.
   */

  int16_t cold;
};

struct t962_temp_s
{
  struct t962_tc_s tc[T962_NTC];
  int16_t ds18b20;  /* DS18B20 on the 1-Wire bus, 1/16 degree C */
  uint8_t seq;      /* Increments with every new set of readings */
};

#endif /* __BOARDS_T962_INCLUDE_T962_IO_H */

/****************************************************************************
 * bootloader/lpc2134.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The boot loader on the T-962 controller (LPC2134/01 or LPC2144).
 *
 * After any reset it first drives the heater and cooling fan outputs off.
 * Then it starts the firmware at T962_APP_BASE, unless the firmware is
 * missing or damaged, the firmware asked for the loader, or F1 and F4 are
 * held down; in those cases it waits for a new image on UART0.
 *
 * On the way to the firmware it touches nothing but the port 0 outputs
 * (exactly as lpc214x_boardinitialize() sets them again) and SCS: the
 * CPU runs from the crystal, as the boot ROM left it.  The update path
 * sets up the UART and a timer and always ends in a watchdog reset, so
 * the firmware never starts on a chip the loader has reconfigured.
 *
 ****************************************************************************/

#include <stdint.h>

#include "boot.h"

/****************************************************************************
 * Registers
 ****************************************************************************/

#define REG(a)          (*(volatile uint32_t *)(a))

#define WDMOD           REG(0xe0000000)
#define WDTC            REG(0xe0000004)
#define WDFEED          REG(0xe0000008)

#define T0TCR           REG(0xe0004004)
#define T0TC            REG(0xe0004008)
#define T0PR            REG(0xe000400c)

#define U0RBR           REG(0xe000c000)
#define U0THR           REG(0xe000c000)
#define U0DLL           REG(0xe000c000)
#define U0DLM           REG(0xe000c004)
#define U0FCR           REG(0xe000c008)
#define U0LCR           REG(0xe000c00c)
#define U0LSR           REG(0xe000c014)

#define PINSEL0         REG(0xe002c000)

#define VPBDIV          REG(0xe01fc100)
#define RSIR            REG(0xe01fc180)
#define SCS             REG(0xe01fc1a0)

#define FIO0DIR         REG(0x3fffc000)
#define FIO0MASK        REG(0x3fffc010)
#define FIO0PIN         REG(0x3fffc014)
#define FIO0SET         REG(0x3fffc018)
#define FIO0CLR         REG(0x3fffc01c)

#define LSR_RDR         (1 << 0)
#define LSR_THRE        (1 << 5)
#define LSR_TEMT        (1 << 6)

/* Pins (boards/t962/src/t962.h) */

#define P0(n)           (UINT32_C(1) << (n))
#define PIN_COOL        P0(8)     /* Cooling fan, active low */
#define PIN_HEAT        P0(9)     /* Heater, active low */
#define PIN_F4          P0(4)     /* Keys, active low */
#define PIN_F1          P0(23)
#define PIN_LED         P0(31)    /* Red LED, active low */

/* Clocks: no PLL, so CCLK is the 11.0592 MHz crystal.  The update path
 * sets VPBDIV so that PCLK = CCLK: 115200 baud is then exactly 11059200 /
 * (16 * 6).
 */

#define CCLK_HZ         11059200
#define CCLK_KHZ        (CCLK_HZ / 1000)
#define UART_DIVISOR    (CCLK_HZ / 16 / BOOT_BAUD)

/* IAP, in the boot ROM (Thumb) */

#define IAP_ENTRY       0x7ffffff1
#define IAP_PREPARE     50
#define IAP_COPY        51
#define IAP_ERASE       52
#define IAP_SUCCESS     0

typedef void (*iap_t)(uint32_t cmd[5], uint32_t result[5]);

void boot_start_app(void) __attribute__((noreturn));
void boot_main(void) __attribute__((noreturn));

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Roughly a millisecond a count at 11 MHz with the MAM off.  Only for the
 * key debounce, before the timer is set up.
 */

static void spin_ms(unsigned ms)
{
  for (volatile uint32_t i = 0; i < ms * 1000; i++)
    {
    }
}

static int iap(uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
               uint32_t c4)
{
  uint32_t cmd[5] = { c0, c1, c2, c3, c4 };
  uint32_t res[5] = { 0 };

  ((iap_t)IAP_ENTRY)(cmd, res);
  return res[0] == IAP_SUCCESS ? 0 : -1;
}

/* Both keys down for the whole of 8 samples, 2 ms apart */

static int keys_held(void)
{
  for (int i = 0; i < 8; i++)
    {
      if ((FIO0PIN & (PIN_F1 | PIN_F4)) != 0)
        {
          return 0;
        }

      spin_ms(2);
    }

  return 1;
}

/****************************************************************************
 * Hardware layer for update.c and image.c
 ****************************************************************************/

int hw_getc(unsigned ms)
{
  uint32_t start = T0TC;

  do
    {
      if (U0LSR & LSR_RDR)
        {
          return (int)(U0RBR & 0xff);
        }
    }
  while (T0TC - start < ms);

  return -1;
}

void hw_putc(int c)
{
  while ((U0LSR & LSR_THRE) == 0)
    {
    }

  U0THR = (uint32_t)c & 0xff;
}

void hw_puts(const char *s)
{
  while (*s != '\0')
    {
      hw_putc(*s++);
    }
}

void hw_led(int on)
{
  if (on)
    {
      FIO0CLR = PIN_LED;
    }
  else
    {
      FIO0SET = PIN_LED;
    }
}

int hw_erase(unsigned sector)
{
  if (sector < boot_sector_of(T962_APP_BASE))
    {
      return -1;    /* Never the loader itself */
    }

  if (iap(IAP_PREPARE, sector, sector, 0, 0) != 0)
    {
      return -1;
    }

  return iap(IAP_ERASE, sector, sector, CCLK_KHZ, 0);
}

int hw_program(uint32_t addr, const void *buf, unsigned len)
{
  unsigned sector = boot_sector_of(addr);

  if (addr < T962_APP_BASE ||
      iap(IAP_PREPARE, sector, sector, 0, 0) != 0)
    {
      return -1;
    }

  return iap(IAP_COPY, addr, (uint32_t)buf, len, CCLK_KHZ);
}

const uint8_t *hw_flash(uint32_t addr)
{
  return (const uint8_t *)addr;
}

void hw_reset_planned(void)
{
  volatile uint32_t *magic = (volatile uint32_t *)T962_BOOT_MAGIC_ADDR;

  while ((U0LSR & LSR_TEMT) == 0)
    {
    }

  magic[0] = T962_BOOT_REQ_PLANNED;
  magic[1] = ~T962_BOOT_REQ_PLANNED;
  magic[1] = ~T962_BOOT_REQ_PLANNED;    /* Out of the write-back buffer */

  /* The shortest timeout: 256 x 4 PCLKs */

  WDTC = 0xff;
  WDMOD = 3;          /* WDEN | WDRESET */
  WDFEED = 0xaa;
  WDFEED = 0x55;

  for (; ; )
    {
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void boot_main(void)
{
  volatile uint32_t *magic = (volatile uint32_t *)T962_BOOT_MAGIC_ADDR;
  uint32_t req = magic[0] == ~magic[1] ? magic[0] : 0;
  enum boot_reason_e reason;

  /* Heater and cooling fan off first: since reset their pins have been
   * floating inputs.  The levels before the directions, as in
   * lpc214x_boardinitialize(), which does the same again.
   */

  SCS = 0x03;
  FIO0MASK = 0;
  FIO0SET = PIN_COOL | PIN_HEAT | PIN_LED;
  FIO0DIR = PIN_COOL | PIN_HEAT | PIN_LED;

  magic[0] = 0;
  magic[1] = 0;

  /* A reset the loader or the firmware asked for is not a watchdog
   * timeout: clear RSIR so the firmware does not report it as one.
   */

  if (req == T962_BOOT_REQ_UPDATE || req == T962_BOOT_REQ_PLANNED)
    {
      RSIR = 0x0f;
    }

  if (req == T962_BOOT_REQ_UPDATE)
    {
      reason = BOOT_REQUESTED;
    }
  else if (keys_held())
    {
      reason = BOOT_KEYS;
    }
  else if (boot_check_image() != NULL)
    {
      reason = BOOT_NO_FIRMWARE;
    }
  else
    {
      boot_start_app();
    }

  /* The update path: PCLK = CCLK, a 1 kHz timer, UART0 at 115200 8N1 */

  VPBDIV = 1;

  T0TCR = 2;
  T0PR = CCLK_HZ / 1000 - 1;
  T0TCR = 1;

  PINSEL0 = (PINSEL0 & ~0x0fu) | 0x05;    /* P0.0 TXD0, P0.1 RXD0 */
  U0LCR = 0x83;
  U0DLL = UART_DIVISOR & 0xff;
  U0DLM = UART_DIVISOR >> 8;
  U0LCR = 0x03;
  U0FCR = 0x07;

  boot_update_loop(reason);
  hw_reset_planned();
}

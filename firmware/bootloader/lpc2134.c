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
#define FIO1DIR         REG(0x3fffc020)
#define FIO1MASK        REG(0x3fffc030)
#define FIO1PIN         REG(0x3fffc034)
#define FIO1SET         REG(0x3fffc038)
#define FIO1CLR         REG(0x3fffc03c)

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
#define PIN_LCD_BL      P0(11)    /* LCD backlight, active high */
#define PIN_LCD_CS2     P0(12)    /* LCD right half, active high */
#define PIN_LCD_CS1     P0(13)    /* LCD left half, active high */
#define PIN_LCD_E       P0(18)    /* LCD enable, latches on falling edge */
#define PIN_LCD_RW      P0(19)    /* LCD 0 = write, 1 = read */
#define PIN_LCD_RS      P0(22)    /* LCD 0 = command, 1 = data */
#define LCD_DATA_SHIFT  16        /* LCD data bus on P1.16-P1.23 */
#define LCD_DATA        (UINT32_C(0xff) << LCD_DATA_SHIFT)
#define PIN_LCD_ALL     (PIN_LCD_BL | PIN_LCD_CS2 | PIN_LCD_CS1 | \
                         PIN_LCD_E | PIN_LCD_RW | PIN_LCD_RS)

/* KS0108 (two controllers, 64 columns each, 8 pages of 8 rows) */

#define KS_DISPLAY_ON   0x3f
#define KS_SET_Y        0x40
#define KS_SET_PAGE     0xb8
#define KS_START_LINE   0xc0
#define KS_BUSY         0x80

#define LCD_WIDTH       128
#define LCD_HALF        64
#define LCD_PAGES       8
#define BAR_X0          4         /* Progress bar: frame columns 3 and 124 */
#define BAR_W           120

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

/* The LCD.  Write only, but for the busy flag, which is read with a time
 * limit: without a working LCD the boot loader must still run.  About
 * 1 us per volatile loop pass at 11 MHz, over the 450 ns the KS0108
 * wants for each bus phase.
 */

static void lcd_delay(void)
{
  for (volatile int i = 0; i < 1; i++)
    {
    }
}

static void lcd_write(int chip, int data, uint8_t value)
{
  FIO0CLR = chip ? PIN_LCD_CS1 : PIN_LCD_CS2;
  FIO0SET = chip ? PIN_LCD_CS2 : PIN_LCD_CS1;

  /* Wait while busy */

  FIO1DIR = 0;
  FIO0CLR = PIN_LCD_RS;
  FIO0SET = PIN_LCD_RW;
  for (int i = 0; i < 100; i++)
    {
      uint32_t status;

      lcd_delay();
      FIO0SET = PIN_LCD_E;
      lcd_delay();
      status = FIO1PIN;
      FIO0CLR = PIN_LCD_E;
      if ((status & (KS_BUSY << LCD_DATA_SHIFT)) == 0)
        {
          break;
        }
    }

  FIO0CLR = PIN_LCD_RW;
  FIO1DIR = LCD_DATA;
  if (data)
    {
      FIO0SET = PIN_LCD_RS;
    }

  FIO1SET = (uint32_t)value << LCD_DATA_SHIFT;
  FIO1CLR = (uint32_t)(uint8_t)~value << LCD_DATA_SHIFT;
  lcd_delay();
  FIO0SET = PIN_LCD_E;
  lcd_delay();
  FIO0CLR = PIN_LCD_E;
}

static void lcd_goto(int chip, unsigned page, unsigned y)
{
  lcd_write(chip, 0, KS_SET_PAGE | page);
  lcd_write(chip, 0, KS_SET_Y | y);
}

/* 5x7 glyphs, a byte a column, top row in bit 0 */

static const char g_chars[] = " %+,-.:0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const uint8_t g_font[][5] =
{
  { 0x00, 0x00, 0x00, 0x00, 0x00 }, { 0x23, 0x13, 0x08, 0x64, 0x62 },
  { 0x08, 0x08, 0x3e, 0x08, 0x08 }, { 0x00, 0x50, 0x30, 0x00, 0x00 },
  { 0x08, 0x08, 0x08, 0x08, 0x08 }, { 0x00, 0x60, 0x60, 0x00, 0x00 },
  { 0x00, 0x36, 0x36, 0x00, 0x00 },
  { 0x3e, 0x51, 0x49, 0x45, 0x3e }, { 0x00, 0x42, 0x7f, 0x40, 0x00 },
  { 0x42, 0x61, 0x51, 0x49, 0x46 }, { 0x21, 0x41, 0x45, 0x4b, 0x31 },
  { 0x18, 0x14, 0x12, 0x7f, 0x10 }, { 0x27, 0x45, 0x45, 0x45, 0x39 },
  { 0x3c, 0x4a, 0x49, 0x49, 0x30 }, { 0x01, 0x71, 0x09, 0x05, 0x03 },
  { 0x36, 0x49, 0x49, 0x49, 0x36 }, { 0x06, 0x49, 0x49, 0x29, 0x1e },
  { 0x7e, 0x11, 0x11, 0x11, 0x7e }, { 0x7f, 0x49, 0x49, 0x49, 0x36 },
  { 0x3e, 0x41, 0x41, 0x41, 0x22 }, { 0x7f, 0x41, 0x41, 0x22, 0x1c },
  { 0x7f, 0x49, 0x49, 0x49, 0x41 }, { 0x7f, 0x09, 0x09, 0x09, 0x01 },
  { 0x3e, 0x41, 0x49, 0x49, 0x7a }, { 0x7f, 0x08, 0x08, 0x08, 0x7f },
  { 0x00, 0x41, 0x7f, 0x41, 0x00 }, { 0x20, 0x40, 0x41, 0x3f, 0x01 },
  { 0x7f, 0x08, 0x14, 0x22, 0x41 }, { 0x7f, 0x40, 0x40, 0x40, 0x40 },
  { 0x7f, 0x02, 0x0c, 0x02, 0x7f }, { 0x7f, 0x04, 0x08, 0x10, 0x7f },
  { 0x3e, 0x41, 0x41, 0x41, 0x3e }, { 0x7f, 0x09, 0x09, 0x09, 0x06 },
  { 0x3e, 0x41, 0x51, 0x21, 0x5e }, { 0x7f, 0x09, 0x19, 0x29, 0x46 },
  { 0x46, 0x49, 0x49, 0x49, 0x31 }, { 0x01, 0x01, 0x7f, 0x01, 0x01 },
  { 0x3f, 0x40, 0x40, 0x40, 0x3f }, { 0x1f, 0x20, 0x40, 0x20, 0x1f },
  { 0x3f, 0x40, 0x38, 0x40, 0x3f }, { 0x63, 0x14, 0x08, 0x14, 0x63 },
  { 0x07, 0x08, 0x70, 0x08, 0x07 }, { 0x61, 0x51, 0x49, 0x45, 0x43 },
};

/* The column byte of text s, centred, at screen column x */

static uint8_t text_column(const char *s, unsigned len, unsigned x)
{
  unsigned x0 = (LCD_WIDTH - len * 6 + 1) / 2;
  unsigned cx;
  unsigned g;

  if (x < x0 || x >= x0 + len * 6 || (cx = (x - x0) % 6) == 5)
    {
      return 0;
    }

  for (g = 0; g_chars[g] != '\0' && g_chars[g] != s[(x - x0) / 6]; g++)
    {
    }

  return g_chars[g] != '\0' ? g_font[g][cx] : 0;
}

/* Bar column x: the frame, filled up to x0 + fill */

static uint8_t bar_column(unsigned x, unsigned fill)
{
  if (x == BAR_X0 - 1 || x == BAR_X0 + BAR_W)
    {
      return 0xff;
    }

  if (x < BAR_X0 || x > BAR_X0 + BAR_W)
    {
      return 0;
    }

  return x < BAR_X0 + fill ? 0xff : 0x81;
}

static int g_bar_shown;            /* The bar line is on the screen */
static unsigned g_bar_fill;         /* Columns filled */

static void lcd_clear(void)
{
  for (int chip = 0; chip < 2; chip++)
    {
      lcd_write(chip, 0, KS_DISPLAY_ON);
      lcd_write(chip, 0, KS_START_LINE);
      for (unsigned page = 0; page < LCD_PAGES; page++)
        {
          lcd_goto(chip, page, 0);
          for (int y = 0; y < LCD_HALF; y++)
            {
              lcd_write(chip, 1, 0);
            }
        }
    }
}

void hw_lcd_line(unsigned page, const char *s)
{
  unsigned len = 0;

  while (s != NULL && s[len] != '\0' && len < LCD_WIDTH / 6)
    {
      len++;
    }

  FIO0SET = PIN_LCD_BL;
  for (unsigned x = 0; x < LCD_WIDTH; x++)
    {
      if (x % LCD_HALF == 0)
        {
          lcd_goto(x / LCD_HALF, page, 0);
        }

      lcd_write(x / LCD_HALF, 1, text_column(s, len, x));
    }

  g_bar_shown = 0;
}

void hw_lcd_bar(unsigned page, uint32_t done, uint32_t total)
{
  unsigned fill = total == 0 ? 0 :
                  done >= total ? BAR_W : done * BAR_W / total;
  unsigned from = 0;
  unsigned to = LCD_WIDTH;

  /* The whole line the first time, then only the newly filled columns */

  if (g_bar_shown)
    {
      if (fill <= g_bar_fill)
        {
          return;
        }

      from = BAR_X0 + g_bar_fill;
      to = BAR_X0 + fill;
    }

  for (unsigned x = from; x < to; x++)
    {
      if (x == from || x % LCD_HALF == 0)
        {
          lcd_goto(x / LCD_HALF, page, x % LCD_HALF);
        }

      lcd_write(x / LCD_HALF, 1, bar_column(x, fill));
    }

  g_bar_shown = 1;
  g_bar_fill = fill;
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
  FIO0CLR = PIN_LCD_ALL;
  FIO0DIR = PIN_COOL | PIN_HEAT | PIN_LED | PIN_LCD_ALL;
  FIO1MASK = 0;
  FIO1DIR = LCD_DATA;

  /* Blank the LCD: it keeps what it showed, and what the floating bus
   * wrote to it during the reset, until the firmware draws every pixel.
   */

  lcd_clear();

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

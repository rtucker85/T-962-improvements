/****************************************************************************
 * boards/t962/src/t962_lcd.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * NuttX framebuffer (/dev/fb0) for the 128x64 KS0108 graphic LCD.
 *
 * Two KS0108 controllers each drive 64 columns: CS1 (P0.13) the left
 * half, CS2 (P0.12) the right, both active high.  E is P0.18, R/W P0.19,
 * D/I (RS) P0.22, the data bus P1.16..P1.23 and the backlight P0.11.
 *
 * The framebuffer is ordinary row-major 1 bit per pixel (FB_FMT_Y1,
 * 16 bytes a row, MSB leftmost, 1 = dark).  The controllers store eight
 * rows per byte, so FBIO_UPDATE converts the pages an area touches.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/param.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <nuttx/video/fb.h>

#include "arm_internal.h"
#include "chip.h"

#include "t962.h"

#ifdef CONFIG_VIDEO_FB

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FIO0(reg)        (LPC214X_FIO0_BASE + LPC214X_FIO_##reg##_OFFSET)
#define FIO1(reg)        (LPC214X_FIO1_BASE + LPC214X_FIO_##reg##_OFFSET)

#define LCD_XRES         128
#define LCD_YRES         64
#define LCD_STRIDE       (LCD_XRES / 8)
#define LCD_FBSIZE       (LCD_STRIDE * LCD_YRES)
#define LCD_HALF         64
#define LCD_NPAGES       (LCD_YRES / 8)

/* KS0108 commands */

#define KS_DISPLAY_ON    0x3f
#define KS_SET_Y         0x40   /* Column address, 0..63 */
#define KS_SET_PAGE      0xb8   /* Page, 0..7 */
#define KS_START_LINE    0xc0

#define KS_STATUS_BUSY   0x80

/* Bus timing (KS0108B datasheet), in ns */

#define T_AS             140    /* Address setup to E high */
#define T_DDR            320    /* E high to read data valid */
#define T_WH             450    /* E high width */
#define T_WL             450    /* E low width */

#define BUSY_TIMEOUT     T962_US2TICKS(1000)

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static int t962_lcd_getvideoinfo(FAR struct fb_vtable_s *vtable,
                                 FAR struct fb_videoinfo_s *vinfo);
static int t962_lcd_getplaneinfo(FAR struct fb_vtable_s *vtable,
                                 int planeno,
                                 FAR struct fb_planeinfo_s *pinfo);
static int t962_lcd_updatearea(FAR struct fb_vtable_s *vtable,
                               FAR const struct fb_area_s *area);
static int t962_lcd_getpower(FAR struct fb_vtable_s *vtable);
static int t962_lcd_setpower(FAR struct fb_vtable_s *vtable, int power);

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct fb_vtable_s g_lcd_vtable =
{
  .getvideoinfo = t962_lcd_getvideoinfo,
  .getplaneinfo = t962_lcd_getplaneinfo,
  .updatearea   = t962_lcd_updatearea,
  .getpower     = t962_lcd_getpower,
  .setpower     = t962_lcd_setpower,
};

static uint8_t g_lcd_fb[LCD_FBSIZE];
static bool g_lcd_initialized;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void t962_lcd_select(int chip)
{
  putreg32(chip ? T962_LCD_CS1 : T962_LCD_CS2, FIO0(CLR));
  putreg32(chip ? T962_LCD_CS2 : T962_LCD_CS1, FIO0(SET));
}

/* Wait until the selected controller is not busy */

static int t962_lcd_waitready(void)
{
  uint32_t start = t962_ticks();
  int ret = OK;

  putreg32(0, FIO1(DIR));
  putreg32(T962_LCD_RS, FIO0(CLR));
  putreg32(T962_LCD_RW, FIO0(SET));
  t962_ndelay(T_AS);

  for (; ; )
    {
      uint8_t status;

      putreg32(T962_LCD_E, FIO0(SET));
      t962_ndelay(T_DDR);
      status = getreg32(FIO1(PIN)) >> T962_LCD_DATA_SHIFT;
      putreg32(T962_LCD_E, FIO0(CLR));
      t962_ndelay(T_WL);

      if ((status & KS_STATUS_BUSY) == 0)
        {
          break;
        }

      if (t962_ticks() - start > BUSY_TIMEOUT)
        {
          ret = -ETIMEDOUT;
          break;
        }
    }

  putreg32(T962_LCD_RW, FIO0(CLR));
  putreg32(T962_LCD_DATA, FIO1(DIR));
  return ret;
}

static void t962_lcd_write(bool data, uint8_t value)
{
  putreg32(T962_LCD_RS, data ? FIO0(SET) : FIO0(CLR));
  putreg32((uint32_t)value << T962_LCD_DATA_SHIFT, FIO1(SET));
  putreg32((uint32_t)(uint8_t)~value << T962_LCD_DATA_SHIFT, FIO1(CLR));
  t962_ndelay(T_AS);

  putreg32(T962_LCD_E, FIO0(SET));
  t962_ndelay(T_WH);
  putreg32(T962_LCD_E, FIO0(CLR));
  t962_ndelay(T_WL);
}

static int t962_lcd_cmd(int chip, uint8_t cmd)
{
  int ret;

  t962_lcd_select(chip);
  ret = t962_lcd_waitready();
  t962_lcd_write(false, cmd);
  return ret;
}

/* Gather the 8 rows of one page at column x into a KS0108 byte */

static uint8_t t962_lcd_column(int page, int x)
{
  FAR const uint8_t *src = &g_lcd_fb[page * 8 * LCD_STRIDE + x / 8];
  uint8_t mask = 0x80 >> (x & 7);
  uint8_t out = 0;
  int bit;

  for (bit = 0; bit < 8; bit++, src += LCD_STRIDE)
    {
      if (*src & mask)
        {
          out |= 1 << bit;
        }
    }

  return out;
}

static int t962_lcd_getvideoinfo(FAR struct fb_vtable_s *vtable,
                                 FAR struct fb_videoinfo_s *vinfo)
{
  memset(vinfo, 0, sizeof(*vinfo));
  vinfo->fmt     = FB_FMT_Y1;
  vinfo->xres    = LCD_XRES;
  vinfo->yres    = LCD_YRES;
  vinfo->nplanes = 1;
  return OK;
}

static int t962_lcd_getplaneinfo(FAR struct fb_vtable_s *vtable,
                                 int planeno,
                                 FAR struct fb_planeinfo_s *pinfo)
{
  if (planeno != 0)
    {
      return -EINVAL;
    }

  memset(pinfo, 0, sizeof(*pinfo));
  pinfo->fbmem        = g_lcd_fb;
  pinfo->fblen        = LCD_FBSIZE;
  pinfo->stride       = LCD_STRIDE;
  pinfo->bpp          = 1;
  pinfo->xres_virtual = LCD_XRES;
  pinfo->yres_virtual = LCD_YRES;
  return OK;
}

static int t962_lcd_updatearea(FAR struct fb_vtable_s *vtable,
                               FAR const struct fb_area_s *area)
{
  int x0 = MIN(area->x, LCD_XRES);
  int x1 = MIN(area->x + area->w, LCD_XRES);
  int p0 = MIN(area->y, LCD_YRES) / 8;
  int p1 = (MIN(area->y + area->h, LCD_YRES) + 7) / 8;
  int ret = OK;
  int chip;
  int page;
  int x;

  for (chip = 0; chip < 2; chip++)
    {
      int cx0 = MAX(x0, chip * LCD_HALF);
      int cx1 = MIN(x1, (chip + 1) * LCD_HALF);

      if (cx0 >= cx1)
        {
          continue;
        }

      for (page = p0; page < p1; page++)
        {
          ret |= t962_lcd_cmd(chip, KS_SET_PAGE | page);
          ret |= t962_lcd_cmd(chip, KS_SET_Y | (cx0 % LCD_HALF));

          for (x = cx0; x < cx1; x++)
            {
              ret |= t962_lcd_waitready();
              t962_lcd_write(true, t962_lcd_column(page, x));
            }
        }
    }

  return ret < 0 ? -ETIMEDOUT : OK;
}

static int t962_lcd_getpower(FAR struct fb_vtable_s *vtable)
{
  return (getreg32(FIO0(PIN)) & T962_LCD_BL) != 0;
}

static int t962_lcd_setpower(FAR struct fb_vtable_s *vtable, int power)
{
  putreg32(T962_LCD_BL, power > 0 ? FIO0(SET) : FIO0(CLR));
  return OK;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int up_fbinitialize(int display)
{
  struct fb_area_s all =
  {
    0, 0, LCD_XRES, LCD_YRES
  };

  int ret = OK;
  int chip;

  if (display != 0)
    {
      return -EINVAL;
    }

  if (g_lcd_initialized)
    {
      return OK;
    }

  putreg32(T962_LCD_E | T962_LCD_RW, FIO0(CLR));
  putreg32(T962_LCD_DATA, FIO1(DIR));

  for (chip = 0; chip < 2; chip++)
    {
      ret |= t962_lcd_cmd(chip, KS_DISPLAY_ON);
      ret |= t962_lcd_cmd(chip, KS_START_LINE);
    }

  memset(g_lcd_fb, 0, sizeof(g_lcd_fb));
  ret |= t962_lcd_updatearea(&g_lcd_vtable, &all);
  t962_lcd_setpower(&g_lcd_vtable, 1);

  g_lcd_initialized = true;
  return ret < 0 ? -ETIMEDOUT : OK;
}

FAR struct fb_vtable_s *up_fbgetvplane(int display, int vplane)
{
  return (display == 0 && vplane == 0) ? &g_lcd_vtable : NULL;
}

void up_fbuninitialize(int display)
{
  t962_lcd_setpower(&g_lcd_vtable, 0);
}

int t962_lcd_initialize(void)
{
  return fb_register(0, 0);
}

#endif /* CONFIG_VIDEO_FB */

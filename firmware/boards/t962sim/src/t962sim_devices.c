/****************************************************************************
 * boards/t962sim/src/t962sim_devices.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The devices of the real board, each backed by the simulator link, so
 * the oven application runs unchanged:
 *
 *   /dev/temp        read: struct t962_temp_s           "T"
 *   /dev/pwm0        heater and fan duty                "O <heat> <fan>"
 *   /dev/buzzer      GPIO                               "G buzzer <0|1>"
 *   /dev/sysfan      GPIO                               "G sysfan <0|1>"
 *   /dev/buttons     key bits                           "K"
 *   /dev/eeprom      256 bytes                          "R <off> <len>",
 *                                                       "E <off> <hex>"
 *   /dev/fb0         128x64, 1 bpp, as on the board     "L <hex>"
 *   /dev/watchdog0   local: when it expires the process exits with
 *                    T962SIM_EXIT_WATCHDOG and the simulator restarts it
 *
 * Duties go over the link in permille, temperatures in the raw units of
 * struct t962_temp_s.
 *
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/param.h>

#include <nuttx/fs/fs.h>
#include <nuttx/input/buttons.h>
#include <nuttx/ioexpander/gpio.h>
#include <nuttx/timers/pwm.h>
#include <nuttx/timers/watchdog.h>
#include <nuttx/video/fb.h>
#include <nuttx/wdog.h>

#include <arch/board/t962_io.h>

#include "t962sim.h"

#define LCD_XRES     128
#define LCD_YRES     64
#define LCD_STRIDE   (LCD_XRES / 8)
#define LCD_FBSIZE   (LCD_STRIDE * LCD_YRES)
#define EEPROM_SIZE  256

void host_abort(int status);      /* arch/sim: exit the process */

/****************************************************************************
 * Helpers
 ****************************************************************************/

static const char g_hex[] = "0123456789abcdef";

static void tohex(FAR char *out, FAR const uint8_t *in, size_t n)
{
  while (n-- > 0)
    {
      *out++ = g_hex[*in >> 4];
      *out++ = g_hex[*in++ & 15];
    }

  *out = '\0';
}

static int fromhex(FAR uint8_t *out, FAR const char *in, size_t n)
{
  for (size_t i = 0; i < n; i++)
    {
      char hi = in[2 * i];
      char lo = in[2 * i + 1];
      FAR const char *h = hi ? strchr(g_hex, hi) : NULL;
      FAR const char *l = lo ? strchr(g_hex, lo) : NULL;

      if (h == NULL || l == NULL)
        {
          return -EIO;
        }

      out[i] = (uint8_t)(((h - g_hex) << 4) | (l - g_hex));
    }

  return OK;
}

/****************************************************************************
 * /dev/temp
 ****************************************************************************/

static ssize_t temp_read(FAR struct file *filep, FAR char *buf, size_t len)
{
  struct t962_temp_s t;
  char reply[160];
  FAR char *p = reply;
  long v[4 * T962_NTC + 2];
  int ret;
  int i;

  if (len < sizeof(t))
    {
      return -EINVAL;
    }

  ret = t962sim_request(reply, sizeof(reply), "T");
  if (ret < 0)
    {
      return ret;
    }

  /* "<rc> {<source> <fault> <hot> <cold>}x4 <ds18b20> <seq>" */

  ret = (int)strtol(p, &p, 10);
  for (i = 0; i < 4 * T962_NTC + 2; i++)
    {
      v[i] = strtol(p, &p, 10);
    }

  if (ret < 0)
    {
      return ret;
    }

  memset(&t, 0, sizeof(t));
  for (i = 0; i < T962_NTC; i++)
    {
      t.tc[i].source = (uint8_t)v[4 * i];
      t.tc[i].fault  = (uint8_t)v[4 * i + 1];
      t.tc[i].hot    = (int16_t)v[4 * i + 2];
      t.tc[i].cold   = (int16_t)v[4 * i + 3];
    }

  t.ds18b20 = (int16_t)v[4 * T962_NTC];
  t.seq     = (uint8_t)v[4 * T962_NTC + 1];

  memcpy(buf, &t, sizeof(t));
  return sizeof(t);
}

static const struct file_operations g_temp_fops =
{
  .read = temp_read,
};

/****************************************************************************
 * /dev/pwm0
 ****************************************************************************/

struct sim_pwm_s
{
  FAR const struct pwm_ops_s *ops;  /* Must be first */
};

static int pwm_send(uint32_t heat, uint32_t fan)
{
  return t962sim_request(NULL, 0, "O %lu %lu", (unsigned long)heat,
                         (unsigned long)fan);
}

static uint32_t permille(ub16_t duty)
{
  return (uint32_t)(((uint64_t)duty * 1000 + 32768) >> 16);
}

static int pwm_setup(FAR struct pwm_lowerhalf_s *dev)
{
  return OK;
}

static int pwm_shutdown(FAR struct pwm_lowerhalf_s *dev)
{
  return pwm_send(0, 0);
}

static int pwm_start(FAR struct pwm_lowerhalf_s *dev,
                     FAR const struct pwm_info_s *info)
{
  uint32_t heat = 0;
  uint32_t fan = 0;
  int i;

  for (i = 0; i < CONFIG_PWM_NCHANNELS; i++)
    {
      if (info->channels[i].channel == T962_PWM_HEATER)
        {
          heat = permille(info->channels[i].duty);
        }
      else if (info->channels[i].channel == T962_PWM_FAN)
        {
          fan = permille(info->channels[i].duty);
        }
    }

  return pwm_send(heat, fan);
}

static int pwm_stop(FAR struct pwm_lowerhalf_s *dev)
{
  return pwm_send(0, 0);
}

static int pwm_ioctl(FAR struct pwm_lowerhalf_s *dev, int cmd,
                     unsigned long arg)
{
  return -ENOTTY;
}

static const struct pwm_ops_s g_pwm_ops =
{
  .setup    = pwm_setup,
  .shutdown = pwm_shutdown,
  .start    = pwm_start,
  .stop     = pwm_stop,
  .ioctl    = pwm_ioctl,
};

static struct sim_pwm_s g_pwm =
{
  .ops = &g_pwm_ops,
};

/****************************************************************************
 * /dev/buzzer, /dev/sysfan
 ****************************************************************************/

struct sim_gpio_s
{
  struct gpio_dev_s gpio;           /* Must be first */
  FAR const char *name;
  bool value;
};

static int gpio_read(FAR struct gpio_dev_s *dev, FAR bool *value)
{
  *value = ((FAR struct sim_gpio_s *)dev)->value;
  return OK;
}

static int gpio_write(FAR struct gpio_dev_s *dev, bool value)
{
  FAR struct sim_gpio_s *priv = (FAR struct sim_gpio_s *)dev;

  priv->value = value;
  return t962sim_request(NULL, 0, "G %s %d", priv->name, value ? 1 : 0);
}

static const struct gpio_operations_s g_gpio_ops =
{
  .go_read  = gpio_read,
  .go_write = gpio_write,
};

static struct sim_gpio_s g_buzzer =
{
  .gpio = { .gp_pintype = GPIO_OUTPUT_PIN, .gp_ops = &g_gpio_ops },
  .name = "buzzer",
};

static struct sim_gpio_s g_sysfan =
{
  .gpio = { .gp_pintype = GPIO_OUTPUT_PIN, .gp_ops = &g_gpio_ops },
  .name = "sysfan",
};

/****************************************************************************
 * /dev/buttons
 ****************************************************************************/

static btn_buttonset_t btn_supported(FAR const struct btn_lowerhalf_s *lower)
{
  return (1 << T962_NBUTTONS) - 1;
}

static btn_buttonset_t btn_buttons(FAR const struct btn_lowerhalf_s *lower)
{
  char reply[16];

  if (t962sim_request(reply, sizeof(reply), "K") < 0)
    {
      return 0;
    }

  return (btn_buttonset_t)strtoul(reply, NULL, 10) & btn_supported(lower);
}

static void btn_enable(FAR const struct btn_lowerhalf_s *lower,
                       btn_buttonset_t press, btn_buttonset_t release,
                       btn_handler_t handler, FAR void *arg)
{
  /* Polled only: the oven reads the keys every 50 ms */
}

static const struct btn_lowerhalf_s g_btn_lower =
{
  .bl_supported = btn_supported,
  .bl_buttons   = btn_buttons,
  .bl_enable    = btn_enable,
};

/****************************************************************************
 * /dev/eeprom
 ****************************************************************************/

static off_t ee_seek(FAR struct file *filep, off_t offset, int whence)
{
  off_t pos = whence == SEEK_SET ? offset :
              whence == SEEK_CUR ? filep->f_pos + offset :
              whence == SEEK_END ? EEPROM_SIZE + offset : -1;

  if (pos < 0 || pos > EEPROM_SIZE)
    {
      return -EINVAL;
    }

  filep->f_pos = pos;
  return pos;
}

static ssize_t ee_read(FAR struct file *filep, FAR char *buf, size_t len)
{
  char reply[2 * EEPROM_SIZE + 8];
  off_t pos = filep->f_pos;
  int ret;

  len = pos >= EEPROM_SIZE ? 0 : MIN(len, (size_t)(EEPROM_SIZE - pos));
  if (len == 0)
    {
      return 0;
    }

  ret = t962sim_request(reply, sizeof(reply), "R %ld %zu", (long)pos, len);
  if (ret < 0)
    {
      return ret;
    }

  if (strlen(reply) < 2 * len || fromhex((FAR uint8_t *)buf, reply, len) < 0)
    {
      return -EIO;
    }

  filep->f_pos += len;
  return len;
}

static ssize_t ee_write(FAR struct file *filep, FAR const char *buf,
                        size_t len)
{
  char hex[2 * EEPROM_SIZE + 1];
  off_t pos = filep->f_pos;
  int ret;

  len = pos >= EEPROM_SIZE ? 0 : MIN(len, (size_t)(EEPROM_SIZE - pos));
  if (len == 0)
    {
      return -ENOSPC;
    }

  tohex(hex, (FAR const uint8_t *)buf, len);
  ret = t962sim_request(NULL, 0, "E %ld %s", (long)pos, hex);
  if (ret < 0)
    {
      return ret;
    }

  filep->f_pos += len;
  return len;
}

static const struct file_operations g_ee_fops =
{
  .read  = ee_read,
  .write = ee_write,
  .seek  = ee_seek,
};

/****************************************************************************
 * /dev/fb0
 ****************************************************************************/

static uint8_t g_lcd_fb[LCD_FBSIZE];
static char g_lcd_hex[2 * LCD_FBSIZE + 1];
static bool g_lcd_power = true;

static int lcd_getvideoinfo(FAR struct fb_vtable_s *vtable,
                            FAR struct fb_videoinfo_s *vinfo)
{
  memset(vinfo, 0, sizeof(*vinfo));
  vinfo->fmt     = FB_FMT_Y1;
  vinfo->xres    = LCD_XRES;
  vinfo->yres    = LCD_YRES;
  vinfo->nplanes = 1;
  return OK;
}

static int lcd_getplaneinfo(FAR struct fb_vtable_s *vtable, int planeno,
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

static int lcd_updatearea(FAR struct fb_vtable_s *vtable,
                          FAR const struct fb_area_s *area)
{
  /* Always the whole frame: 2 kB of text per update is nothing here */

  tohex(g_lcd_hex, g_lcd_fb, LCD_FBSIZE);
  return t962sim_request(NULL, 0, "L %s", g_lcd_hex);
}

static int lcd_getpower(FAR struct fb_vtable_s *vtable)
{
  return g_lcd_power;
}

static int lcd_setpower(FAR struct fb_vtable_s *vtable, int power)
{
  g_lcd_power = power > 0;
  return OK;
}

static struct fb_vtable_s g_lcd_vtable =
{
  .getvideoinfo = lcd_getvideoinfo,
  .getplaneinfo = lcd_getplaneinfo,
  .updatearea   = lcd_updatearea,
  .getpower     = lcd_getpower,
  .setpower     = lcd_setpower,
};

int up_fbinitialize(int display)
{
  return display == 0 ? OK : -EINVAL;
}

FAR struct fb_vtable_s *up_fbgetvplane(int display, int vplane)
{
  return (display == 0 && vplane == 0) ? &g_lcd_vtable : NULL;
}

void up_fbuninitialize(int display)
{
}

/****************************************************************************
 * /dev/watchdog0
 ****************************************************************************/

struct sim_wdt_s
{
  FAR const struct watchdog_ops_s *ops;   /* Must be first */
  struct wdog_s wdog;
  uint32_t timeout;                       /* ms */
  bool started;
};

static struct sim_wdt_s g_wdt;

static void wdt_expired(wdparm_t arg)
{
  /* What the real watchdog does: reset.  Here the process ends and the
   * simulator starts it again; the oven model and the EEPROM live there.
   */

  host_abort(T962SIM_EXIT_WATCHDOG);
}

static int wdt_keepalive(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct sim_wdt_s *priv = (FAR struct sim_wdt_s *)lower;

  if (priv->started)
    {
      wd_start(&priv->wdog, MSEC2TICK(priv->timeout), wdt_expired, 0);
    }

  return OK;
}

static int wdt_start(FAR struct watchdog_lowerhalf_s *lower)
{
  FAR struct sim_wdt_s *priv = (FAR struct sim_wdt_s *)lower;

  priv->started = true;
  return wdt_keepalive(lower);
}

static int wdt_stop(FAR struct watchdog_lowerhalf_s *lower)
{
  return -ENOSYS;                 /* As on the LPC214x */
}

static int wdt_getstatus(FAR struct watchdog_lowerhalf_s *lower,
                         FAR struct watchdog_status_s *status)
{
  FAR struct sim_wdt_s *priv = (FAR struct sim_wdt_s *)lower;

  status->flags    = WDFLAGS_RESET | (priv->started ? WDFLAGS_ACTIVE : 0);
  status->timeout  = priv->timeout;
  status->timeleft = priv->started ?
                     TICK2MSEC(wd_gettime(&priv->wdog)) : priv->timeout;
  return OK;
}

static int wdt_settimeout(FAR struct watchdog_lowerhalf_s *lower,
                          uint32_t timeout)
{
  FAR struct sim_wdt_s *priv = (FAR struct sim_wdt_s *)lower;

  if (timeout == 0)
    {
      return -EINVAL;
    }

  priv->timeout = timeout;
  return wdt_keepalive(lower);
}

static int wdt_ioctl(FAR struct watchdog_lowerhalf_s *lower, int cmd,
                     unsigned long arg)
{
  if (cmd == T962_WDIOC_RESETBYWDT && arg != 0)
    {
      *(FAR int *)arg = g_t962sim_reset_by_wdt;
      return OK;
    }

  return -ENOTTY;
}

static const struct watchdog_ops_s g_wdt_ops =
{
  .start      = wdt_start,
  .stop       = wdt_stop,
  .keepalive  = wdt_keepalive,
  .getstatus  = wdt_getstatus,
  .settimeout = wdt_settimeout,
  .ioctl      = wdt_ioctl,
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int t962sim_devices_initialize(void)
{
  int ret = 0;

  g_wdt.ops = &g_wdt_ops;
  g_wdt.timeout = 2000;

  ret |= register_driver("/dev/temp", &g_temp_fops, 0444, NULL);
  ret |= pwm_register("/dev/pwm0", (FAR struct pwm_lowerhalf_s *)&g_pwm);
  ret |= gpio_pin_register_byname(&g_buzzer.gpio, "buzzer");
  ret |= gpio_pin_register_byname(&g_sysfan.gpio, "sysfan");
  ret |= btn_register("/dev/buttons", &g_btn_lower);
  ret |= register_driver("/dev/eeprom", &g_ee_fops, 0666, NULL);
  ret |= fb_register(0, 0);

  if (watchdog_register("/dev/watchdog0",
                        (FAR struct watchdog_lowerhalf_s *)&g_wdt) == NULL)
    {
      ret |= -ENODEV;
    }

  return ret < 0 ? -ENODEV : OK;
}

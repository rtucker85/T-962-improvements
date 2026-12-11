/****************************************************************************
 * t962-apps/hwtest/hwtest_main.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Hardware test for the T-962 board drivers.  Prints the EEPROM and the
 * thermocouple channels, shows the keys on the LCD and keeps the watchdog
 * fed.  F1 toggles the electronics fan, F2 toggles the cooling fan at 30%,
 * S beeps.  The heater is never switched on.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/ioctl.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <nuttx/input/buttons.h>
#include <nuttx/ioexpander/gpio.h>
#include <nuttx/timers/pwm.h>
#include <nuttx/timers/watchdog.h>
#include <nuttx/video/fb.h>

#include <arch/board/t962_io.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PERIOD_MS     250
#define PRINT_EVERY   4

#define FAN_TEST_DUTY (b16ONE * 3 / 10)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char *const g_source[] =
{
  "-", "analog", "MAX31850", "MAX31855"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void print_16ths(int16_t v)
{
  int whole;
  int frac;

  if (v == T962_TEMP_INVALID)
    {
      printf("   ---  ");
      return;
    }

  whole = v / 16;
  frac  = ((v < 0 ? -v : v) % 16) * 100 / 16;
  printf("%s%3d.%02d ", (v < 0 && whole == 0) ? "-" : " ", whole, frac);
}

static void print_temp(FAR const struct t962_temp_s *t)
{
  int i;

  printf("#%3u DS18B20", t->seq);
  print_16ths(t->ds18b20);
  printf("\n");

  for (i = 0; i < T962_NTC; i++)
    {
      FAR const struct t962_tc_s *tc = &t->tc[i];

      if (tc->source == T962_TC_NONE)
        {
          continue;
        }

      printf("  TC%d %-8s ", i + 1, g_source[tc->source]);
      if (tc->source == T962_TC_ANALOG)
        {
          printf("adc %5d ", tc->hot);
        }
      else
        {
          print_16ths(tc->hot);
        }

      printf("cj");
      print_16ths(tc->cold);
      printf("fault 0x%02x\n", tc->fault);
    }
}

static void dump_eeprom(void)
{
  uint8_t buf[16];
  int fd;
  int i;

  fd = open("/dev/eeprom", O_RDONLY);
  if (fd < 0)
    {
      printf("eeprom: not available\n");
      return;
    }

  if (read(fd, buf, sizeof(buf)) == sizeof(buf))
    {
      printf("eeprom:");
      for (i = 0; i < sizeof(buf); i++)
        {
          printf(" %02x", buf[i]);
        }

      printf("\n");
    }
  else
    {
      printf("eeprom: read failed\n");
    }

  close(fd);
}

static void gpio_set(int fd, bool on)
{
  if (fd >= 0)
    {
      ioctl(fd, GPIOC_WRITE, (unsigned long)on);
    }
}

static void fan_set(int fd, ub16_t duty)
{
  struct pwm_info_s info;

  if (fd < 0)
    {
      return;
    }

  memset(&info, 0, sizeof(info));
  info.frequency           = 5;
  info.channels[0].channel = T962_PWM_FAN;
  info.channels[0].duty    = duty;
#if CONFIG_PWM_NCHANNELS > 1
  info.channels[1].channel = -1;
#endif

  ioctl(fd, PWMIOC_SETCHARACTERISTICS, (unsigned long)&info);
  ioctl(fd, PWMIOC_START, 0);
}

static void fb_fill(FAR uint8_t *fb, int stride, int x0, int y0,
                    int w, int h, bool on)
{
  int x;
  int y;

  for (y = y0; y < y0 + h; y++)
    {
      for (x = x0; x < x0 + w; x++)
        {
          uint8_t mask = 0x80 >> (x & 7);

          if (on)
            {
              fb[y * stride + x / 8] |= mask;
            }
          else
            {
              fb[y * stride + x / 8] &= ~mask;
            }
        }
    }
}

static void fb_draw(int fd, FAR const struct fb_planeinfo_s *pinfo,
                    btn_buttonset_t keys, unsigned int tick)
{
  FAR uint8_t *fb = pinfo->fbmem;
  int stride = pinfo->stride;
  struct fb_area_s all =
  {
    0, 0, pinfo->xres_virtual, pinfo->yres_virtual
  };

  int i;

  memset(fb, 0, pinfo->fblen);

  /* Border */

  fb_fill(fb, stride, 0, 0, 128, 1, true);
  fb_fill(fb, stride, 0, 63, 128, 1, true);
  fb_fill(fb, stride, 0, 0, 1, 64, true);
  fb_fill(fb, stride, 127, 0, 1, 64, true);

  /* One box per key, filled while pressed */

  for (i = 0; i < T962_NBUTTONS; i++)
    {
      int x = 8 + i * 24;

      fb_fill(fb, stride, x, 20, 16, 16, true);
      if ((keys & (1 << i)) == 0)
        {
          fb_fill(fb, stride, x + 1, 21, 14, 14, false);
        }
    }

  /* A dot running along the bottom shows the loop is alive */

  fb_fill(fb, stride, 2 + (tick % 31) * 4, 56, 3, 3, true);

  ioctl(fd, FBIO_UPDATE, (unsigned long)&all);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct fb_planeinfo_s pinfo;
  struct t962_temp_s temp;
  btn_buttonset_t keys = 0;
  btn_buttonset_t prev = 0;
  bool sysfan = false;
  bool fan = false;
  unsigned int tick = 0;
  int tempfd;
  int btnfd;
  int fbfd;
  int buzfd;
  int sysfd;
  int pwmfd;
  int wdfd = -1;

  printf("\nT-962 hardware test\n");

  tempfd = open("/dev/temp", O_RDONLY);
  btnfd  = open("/dev/buttons", O_RDONLY | O_NONBLOCK);
  fbfd   = open("/dev/fb0", O_RDWR);
  buzfd  = open("/dev/buzzer", O_RDWR);
  sysfd  = open("/dev/sysfan", O_RDWR);
  pwmfd  = open("/dev/pwm0", O_RDONLY);

  printf("temp %d buttons %d fb %d buzzer %d sysfan %d pwm %d\n",
         tempfd, btnfd, fbfd, buzfd, sysfd, pwmfd);

  if (fbfd >= 0 &&
      ioctl(fbfd, FBIOGET_PLANEINFO, (unsigned long)&pinfo) < 0)
    {
      close(fbfd);
      fbfd = -1;
    }

  dump_eeprom();

#ifdef CONFIG_T962_HWTEST_WATCHDOG
  wdfd = open("/dev/watchdog0", O_RDONLY);
  if (wdfd >= 0)
    {
      ioctl(wdfd, WDIOC_SETTIMEOUT, 2000);
      ioctl(wdfd, WDIOC_START, 0);
      printf("watchdog: 2 s\n");
    }
#endif

  gpio_set(buzfd, true);
  usleep(100000);
  gpio_set(buzfd, false);

  for (; ; )
    {
      if (wdfd >= 0)
        {
          ioctl(wdfd, WDIOC_KEEPALIVE, 0);
        }

      if (btnfd >= 0)
        {
          read(btnfd, &keys, sizeof(keys));
        }

      if ((keys & ~prev) & T962_BTN_F1)
        {
          sysfan = !sysfan;
          gpio_set(sysfd, sysfan);
          printf("sysfan %s\n", sysfan ? "on" : "off");
        }

      if ((keys & ~prev) & T962_BTN_F2)
        {
          fan = !fan;
          fan_set(pwmfd, fan ? FAN_TEST_DUTY : 0);
          printf("cooling fan %s\n", fan ? "30%" : "off");
        }

      gpio_set(buzfd, (keys & T962_BTN_S) != 0);
      prev = keys;

      if (fbfd >= 0)
        {
          fb_draw(fbfd, &pinfo, keys, tick);
        }

      /* A temperature read can take 100 ms while the 1-Wire converts */

      if (tempfd >= 0 && (tick % PRINT_EVERY) == 0 &&
          read(tempfd, &temp, sizeof(temp)) == sizeof(temp))
        {
          print_temp(&temp);
        }

      tick++;
      usleep(PERIOD_MS * 1000);
    }

  return 0;
}

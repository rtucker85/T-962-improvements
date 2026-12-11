/****************************************************************************
 * t962-apps/oven/oven_main.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The oven application on NuttX: the hardware side of struct oven_hal_s
 * and the tasks that run the core (core/oven.h).
 *
 *   supervisor  (priority 200)  every 250 ms: oven_supervise.  The only
 *                               task that drives the heater, the fan and
 *                               the watchdog.
 *   control     (priority 180)  after each supervisor tick: oven_control,
 *                               events and the log line
 *   ui          (priority 110)  every 50 ms: keys and LCD
 *   main        (CONFIG)        the serial command line
 *
 * Every core call holds g_lock.  If the supervisor cannot get it within
 * a second (a task hung holding it) it switches the outputs off itself
 * and stops feeding the watchdog, which then resets the board.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <sys/ioctl.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <nuttx/input/buttons.h>
#include <nuttx/ioexpander/gpio.h>
#include <nuttx/timers/pwm.h>
#include <nuttx/timers/watchdog.h>
#include <nuttx/video/fb.h>

#include <arch/board/t962_io.h>

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SUPERVISOR_PRIO   200
#define CONTROL_PRIO      180
#define UI_PRIO           110
#define UI_PERIOD_MS      50
#define LOCK_TIMEOUT_MS   1000

#ifdef CONFIG_CLOCK_MONOTONIC
#  define OVEN_CLOCK      CLOCK_MONOTONIC
#else
#  define OVEN_CLOCK      CLOCK_REALTIME
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct port_s
{
  int temp;
  int pwm;
  int buzzer;
  int sysfan;
  int wdt;
  int eeprom;
  int buttons;
  int fb;
  bool pwm_started;
  bool buzzer_on;
  bool sysfan_on;
  uint16_t heat;
  uint16_t fan;
  struct fb_planeinfo_s pinfo;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct port_s g_port;
static struct oven_s g_oven;
static struct oven_ui_s g_ui;
static sem_t g_lock;
static sem_t g_tick;

#ifdef CONFIG_T962_OVEN_DEBUG
/* debug hang <task>: hold the lock forever.  debug stall <task>: stop
 * without the lock.
 */

enum
{
  DBG_NONE = 0,
  DBG_HANG,
  DBG_STALL
};

static volatile uint8_t g_dbg_sup;
static volatile uint8_t g_dbg_ctl;
static volatile uint8_t g_dbg_ui;
#endif

/****************************************************************************
 * HAL
 ****************************************************************************/

static int hal_read_temp(void *ctx, struct t962_temp_s *temp)
{
  struct port_s *p = ctx;
  ssize_t n;

  if (p->temp < 0)
    {
      return -ENODEV;
    }

  n = read(p->temp, temp, sizeof(*temp));
  if (n != sizeof(*temp))
    {
      return n < 0 ? -errno : -EIO;
    }

  return 0;
}

static void hal_set_outputs(void *ctx, uint16_t heat, uint16_t fan)
{
  struct port_s *p = ctx;
  struct pwm_info_s info;

  if (p->pwm < 0 || (p->pwm_started && heat == p->heat && fan == p->fan))
    {
      return;
    }

  /* Duty is the fraction of time the load is on (the driver handles the
   * active low outputs); 0 and 100 % drive the pins as plain GPIO.
   */

  memset(&info, 0, sizeof(info));
  info.frequency = CONFIG_T962_OVEN_PWM_HZ;
  info.channels[0].channel = T962_PWM_HEATER;
  info.channels[0].duty = (ub16_t)((uint32_t)heat * 65536u / 1000u);
  info.channels[1].channel = T962_PWM_FAN;
  info.channels[1].duty = (ub16_t)((uint32_t)fan * 65536u / 1000u);

  if (ioctl(p->pwm, PWMIOC_SETCHARACTERISTICS, (unsigned long)&info) < 0)
    {
      return;
    }

  if (!p->pwm_started && ioctl(p->pwm, PWMIOC_START, 0) >= 0)
    {
      p->pwm_started = true;
    }

  p->heat = heat;
  p->fan = fan;
}

static void gpio_set(int fd, bool *state, bool on)
{
  if (fd >= 0 && *state != on)
    {
      ioctl(fd, GPIOC_WRITE, (unsigned long)on);
      *state = on;
    }
}

static void hal_buzzer(void *ctx, bool on)
{
  struct port_s *p = ctx;

  gpio_set(p->buzzer, &p->buzzer_on, on);
}

static void hal_sysfan(void *ctx, bool on)
{
  struct port_s *p = ctx;

  gpio_set(p->sysfan, &p->sysfan_on, on);
}

static void hal_wdt_feed(void *ctx)
{
  struct port_s *p = ctx;

  if (p->wdt >= 0)
    {
      ioctl(p->wdt, WDIOC_KEEPALIVE, 0);
    }
}

static int hal_nv_read(void *ctx, uint8_t offset, void *buf, size_t len)
{
  struct port_s *p = ctx;

  if (p->eeprom < 0 || lseek(p->eeprom, offset, SEEK_SET) != offset ||
      read(p->eeprom, buf, len) != (ssize_t)len)
    {
      return -EIO;
    }

  return 0;
}

static int hal_nv_write(void *ctx, uint8_t offset, const void *buf,
                        size_t len)
{
  struct port_s *p = ctx;

  if (p->eeprom < 0 || lseek(p->eeprom, offset, SEEK_SET) != offset ||
      write(p->eeprom, buf, len) != (ssize_t)len)
    {
      return -EIO;
    }

  return 0;
}

static void hal_console(void *ctx, const char *str, size_t len)
{
  (void)ctx;
  write(STDOUT_FILENO, str, len);
}

static const struct oven_hal_s g_hal =
{
  .ctx         = &g_port,
  .read_temp   = hal_read_temp,
  .set_outputs = hal_set_outputs,
  .buzzer      = hal_buzzer,
  .sysfan      = hal_sysfan,
  .wdt_feed    = hal_wdt_feed,
  .nv_read     = hal_nv_read,
  .nv_write    = hal_nv_write,
  .console     = hal_console,
};

static const struct oven_limits_s g_limits =
{
  .overtemp_c      = CONFIG_T962_OVEN_OVERTEMP,
  .peak_margin_c   = CONFIG_T962_OVEN_PEAK_MARGIN,
  .spread_c        = CONFIG_T962_OVEN_SPREAD,
  .norise_heat_pct = CONFIG_T962_OVEN_NORISE_PCT,
  .norise_s        = CONFIG_T962_OVEN_NORISE_S,
  .norise_c        = CONFIG_T962_OVEN_NORISE_C,
  .stuck_s         = CONFIG_T962_OVEN_STUCK_S,
  .stuck_c         = CONFIG_T962_OVEN_STUCK_C,
  .stale_ms        = CONFIG_T962_OVEN_STALE_MS,
  .heartbeat_ms    = CONFIG_T962_OVEN_HEARTBEAT_MS,
  .bad_reads       = CONFIG_T962_OVEN_BAD_READS,
  .manual_heat_pct = CONFIG_T962_OVEN_MANUAL_PCT,
  .manual_s        = CONFIG_T962_OVEN_MANUAL_S,
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t now_ms(void)
{
  struct timespec ts;

  clock_gettime(OVEN_CLOCK, &ts);
  return (uint32_t)ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000);
}

static void sleep_until(uint32_t t)
{
  int32_t left = (int32_t)(t - now_ms());

  if (left > 0)
    {
      usleep((useconds_t)left * 1000);
    }
}

static void lock(void)
{
  while (sem_wait(&g_lock) < 0)
    {
    }
}

static bool lock_timeout(uint32_t ms)
{
  struct timespec ts;

  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += ms / 1000;
  ts.tv_nsec += (long)(ms % 1000) * 1000000;
  if (ts.tv_nsec >= 1000000000)
    {
      ts.tv_sec++;
      ts.tv_nsec -= 1000000000;
    }

  while (sem_timedwait(&g_lock, &ts) < 0)
    {
      if (errno == ETIMEDOUT)
        {
          return false;
        }
    }

  return true;
}

static void unlock(void)
{
  sem_post(&g_lock);
}

static int open_dev(const char *path, int flags)
{
  int fd = open(path, flags);

  if (fd < 0)
    {
      printf("oven: cannot open %s: %d\n", path, errno);
    }

  return fd;
}

#ifdef CONFIG_T962_OVEN_DEBUG
static void debug_point(volatile uint8_t *what)
{
  if (*what == DBG_HANG)
    {
      lock();
      for (; ; )
        {
          sleep(1);
        }
    }
  else if (*what == DBG_STALL)
    {
      for (; ; )
        {
          sleep(1);
        }
    }
}

static bool debug_command(const char *line)
{
  char verb[8];
  char task[12];
  volatile uint8_t *what;

  if (sscanf(line, "debug %7s %11s", verb, task) != 2)
    {
      return strncmp(line, "debug", 5) == 0 ?
             (printf("debug hang|stall supervisor|control|ui\n"), true) :
             false;
    }

  what = strcmp(task, "supervisor") == 0 ? &g_dbg_sup :
         strcmp(task, "control") == 0 ? &g_dbg_ctl :
         strcmp(task, "ui") == 0 ? &g_dbg_ui : NULL;

  if (what == NULL || (strcmp(verb, "hang") != 0 &&
                       strcmp(verb, "stall") != 0))
    {
      printf("debug hang|stall supervisor|control|ui\n");
      return true;
    }

  printf("debug: %s %s\n", verb, task);
  *what = strcmp(verb, "hang") == 0 ? DBG_HANG : DBG_STALL;
  return true;
}
#  define DEBUG_POINT(w) debug_point(&(w))
#else
#  define DEBUG_POINT(w)
#endif

/****************************************************************************
 * Tasks
 ****************************************************************************/

static int supervisor_task(int argc, char *argv[])
{
  uint32_t next = now_ms();

  for (; ; )
    {
      next += OVEN_PERIOD_MS;
      DEBUG_POINT(g_dbg_sup);

      if (lock_timeout(LOCK_TIMEOUT_MS))
        {
          oven_supervise(&g_oven, now_ms());
          unlock();
          sem_post(&g_tick);
        }
      else
        {
          /* Something holds the lock: be safe, and let the watchdog
           * reset the board unless it comes back.
           */

          hal_set_outputs(&g_port, 0, 0);
        }

      sleep_until(next);
    }

  return 0;
}

static int control_task(int argc, char *argv[])
{
  for (; ; )
    {
      uint32_t ev;

      while (sem_wait(&g_tick) < 0)
        {
        }

      DEBUG_POINT(g_dbg_ctl);
      lock();
      oven_control(&g_oven, now_ms());
      ev = g_oven.events;
      g_oven.events = 0;
      oven_report_events(&g_oven, ev);
      oven_log_line(&g_oven);
      unlock();
    }

  return 0;
}

static int ui_task(int argc, char *argv[])
{
  struct port_s *p = &g_port;
  struct fb_area_s all =
  {
    0, 0, OVEN_LCD_W, OVEN_LCD_H
  };

  uint32_t next = now_ms();

  for (; ; )
    {
      btn_buttonset_t keys = 0;
      bool changed;

      next += UI_PERIOD_MS;
      DEBUG_POINT(g_dbg_ui);
      if (p->buttons >= 0)
        {
          read(p->buttons, &keys, sizeof(keys));
        }

      lock();
      changed = oven_ui_step(&g_ui, &g_oven, (uint8_t)keys, now_ms());
      unlock();

      if (changed && p->fb >= 0)
        {
          ioctl(p->fb, FBIO_UPDATE, (unsigned long)&all);
        }

      sleep_until(next);
    }

  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct port_s *p = &g_port;
  uint8_t *fbmem = NULL;
  char line[160];

  printf("\nT-962 reflow oven controller\n");

  p->temp    = open_dev("/dev/temp", O_RDONLY);
  p->pwm     = open_dev("/dev/pwm0", O_RDONLY);
  p->buzzer  = open_dev("/dev/buzzer", O_RDWR);
  p->sysfan  = open_dev("/dev/sysfan", O_RDWR);
  p->wdt     = open_dev("/dev/watchdog0", O_RDONLY);
  p->eeprom  = open_dev("/dev/eeprom", O_RDWR);
  p->buttons = open_dev("/dev/buttons", O_RDONLY | O_NONBLOCK);
  p->fb      = open_dev("/dev/fb0", O_RDWR);

  /* The UI draws straight into the frame buffer driver's memory */

  if (p->fb >= 0 &&
      ioctl(p->fb, FBIOGET_PLANEINFO, (unsigned long)&p->pinfo) >= 0 &&
      p->pinfo.stride == OVEN_LCD_STRIDE &&
      p->pinfo.fblen >= OVEN_LCD_SIZE)
    {
      fbmem = p->pinfo.fbmem;
    }
  else if (p->fb >= 0)
    {
      printf("oven: unexpected frame buffer layout\n");
      close(p->fb);
      p->fb = -1;
    }

  if (fbmem == NULL)
    {
      fbmem = calloc(1, OVEN_LCD_SIZE);   /* Draw anyway, show nothing */
    }

  /* The UI and the command line hold the lock too: without priority
   * inheritance the control task could keep the supervisor waiting
   * behind a preempted UI step.
   */

  sem_init(&g_lock, 0, 1);
#ifdef CONFIG_PRIORITY_INHERITANCE
  sem_setprotocol(&g_lock, SEM_PRIO_INHERIT);
#endif
  sem_init(&g_tick, 0, 0);
  sem_setprotocol(&g_tick, SEM_PRIO_NONE);

  oven_init(&g_oven, &g_hal, &g_limits);
  oven_ui_init(&g_ui, &g_oven, fbmem);
  oven_supervise(&g_oven, now_ms());   /* Outputs to a known state */

  if (p->wdt >= 0)
    {
      ioctl(p->wdt, WDIOC_SETTIMEOUT, CONFIG_T962_OVEN_WATCHDOG_MS);
      ioctl(p->wdt, WDIOC_START, 0);
    }

  if (task_create("oven_sup", SUPERVISOR_PRIO,
                  CONFIG_T962_OVEN_TASK_STACKSIZE, supervisor_task,
                  NULL) < 0 ||
      task_create("oven_ctl", CONTROL_PRIO,
                  CONFIG_T962_OVEN_TASK_STACKSIZE, control_task,
                  NULL) < 0 ||
      task_create("oven_ui", UI_PRIO,
                  CONFIG_T962_OVEN_TASK_STACKSIZE, ui_task, NULL) < 0)
    {
      /* Without the supervisor nothing feeds the watchdog: it resets */

      printf("oven: cannot start tasks: %d\n", errno);
    }

  printf("Type help for the commands.\n");

  /* The command line.  The console is canonical: read returns lines. */

  for (; ; )
    {
      ssize_t n = read(STDIN_FILENO, line, sizeof(line) - 1);

      if (n <= 0)
        {
          usleep(100000);
          continue;
        }

      line[n] = '\0';
#ifdef CONFIG_T962_OVEN_DEBUG
      if (debug_command(line))
        {
          continue;
        }
#endif

      lock();
      oven_cli_line(&g_oven, line);
      unlock();
    }

  return 0;
}

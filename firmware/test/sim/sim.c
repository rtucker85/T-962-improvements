/****************************************************************************
 * test/sim/sim.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every OVEN_PERIOD_MS: oven_supervise, oven_control, report events, log
 * line (the order the NuttX tasks run in).  Every SIM_UI_MS: the UI.
 *
 ****************************************************************************/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim.h"

/****************************************************************************
 * HAL
 ****************************************************************************/

static int hal_read_temp(void *ctx, struct t962_temp_s *temp)
{
  struct sim_s *s = ctx;

  return plant_read(&s->plant, temp);
}

static void hal_set_outputs(void *ctx, uint16_t heat, uint16_t fan)
{
  struct sim_s *s = ctx;

  s->plant.heat = heat / 1000.0;
  s->plant.fan = fan / 1000.0;
}

static void hal_buzzer(void *ctx, bool on)
{
  ((struct sim_s *)ctx)->buzzer = on;
}

static void hal_sysfan(void *ctx, bool on)
{
  ((struct sim_s *)ctx)->sysfan = on;
}

static void hal_wdt_feed(void *ctx)
{
  struct sim_s *s = ctx;

  s->wdt_fed_ms = s->now_ms;
}

static int hal_nv_read(void *ctx, uint8_t off, void *buf, size_t len)
{
  struct sim_s *s = ctx;

  if (off + len > OVEN_NV_SIZE)
    {
      return -1;
    }

  memcpy(buf, s->eeprom + off, len);
  return 0;
}

static void eeprom_save(struct sim_s *s)
{
  FILE *f;

  if (s->eeprom_path == NULL)
    {
      return;
    }

  f = fopen(s->eeprom_path, "wb");
  if (f != NULL)
    {
      fwrite(s->eeprom, 1, sizeof(s->eeprom), f);
      fclose(f);
    }
}

static int hal_nv_write(void *ctx, uint8_t off, const void *buf, size_t len)
{
  struct sim_s *s = ctx;

  if (off + len > OVEN_NV_SIZE)
    {
      return -1;
    }

  memcpy(s->eeprom + off, buf, len);
  eeprom_save(s);
  return 0;
}

static void hal_console(void *ctx, const char *str, size_t len)
{
  struct sim_s *s = ctx;

  if (s->console != NULL)
    {
      s->console(s->console_ctx, str, len);
    }
}

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static float t16f(int16_t t)
{
  return t == T962_TEMP_INVALID ? NAN : t / 16.0f;
}

static void record(struct sim_s *s)
{
  const struct oven_s *o = &s->oven;
  struct sim_sample_s *h = &s->hist[s->nhist % SIM_HIST];
  struct sim_stats_s *st = &s->stats;
  double pv = t16f(o->temps.control);
  double sp = t16f(o->ctl.setpoint);

  h->t = s->now_ms / 1000.0f;
  for (int i = 0; i < T962_NTC; i++)
    {
      h->tc[i] = (o->temps.ok & (1 << i)) ? t16f(o->temps.tc[i]) : NAN;
    }

  h->pv = (float)pv;
  h->sp = o->ctl.mode == OVEN_IDLE ? NAN : (float)sp;
  h->pcb = (float)s->plant.t[2];
  h->heat = (uint8_t)(o->safety.heat / 10);
  h->fan = (uint8_t)(o->safety.fan / 10);
  h->mode = o->ctl.mode;
  s->nhist++;

  /* Statistics */

  if (!isnan(pv) && pv > st->peak)
    {
      st->peak = pv;
    }

  if (s->plant.t[2] > st->pcbpeak)
    {
      st->pcbpeak = s->plant.t[2];
    }

  if (s->plant.t[2] > st->liquidus)
    {
      st->tal += OVEN_PERIOD_MS / 1000.0;
    }

  if (o->ctl.mode == OVEN_REFLOW && !isnan(pv) && !isnan(sp))
    {
      if (pv - sp > st->overshoot)
        {
          st->overshoot = pv - sp;
        }

      if (sp < st->last_sp)
        {
          st->coolerr = fmax(st->coolerr, fabs(pv - sp));
        }
      else if (o->ctl.run_ms > 30000)
        {
          st->maxerr = fmax(st->maxerr, fabs(pv - sp));
        }

      st->last_sp = sp;
    }

  st->energy_wh = s->plant.energy / 3600.0;
}

static void tick(struct sim_s *s)
{
  struct oven_s *o = &s->oven;
  uint32_t ev;

  if (!s->supervisor_hang)
    {
      oven_supervise(o, s->now_ms);
    }

  if (!s->control_hang)
    {
      oven_control(o, s->now_ms);
    }

  ev = o->events;
  o->events = 0;
  oven_report_events(o, ev);
  if (!s->control_hang)
    {
      oven_log_line(o);
    }

  record(s);

  /* The LPC2134's watchdog: reset when not fed in time */

  if (s->now_ms - s->wdt_fed_ms > SIM_WDT_MS)
    {
      s->wdt_resets++;
      hal_console(s, "\n*** WATCHDOG RESET ***\n", 24);
      sim_reset_controller(s);
      oven_watchdog_reset(&s->oven);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void sim_init(struct sim_s *s, uint8_t source, uint8_t ntc,
              const char *eeprom_path)
{
  void (*console)(void *, const char *, size_t) = s->console;
  void *console_ctx = s->console_ctx;
  FILE *f;

  memset(s, 0, sizeof(*s));
  s->console = console;
  s->console_ctx = console_ctx;
  s->hist = calloc(SIM_HIST, sizeof(*s->hist));
  plant_init(&s->plant, source, ntc);
  oven_limits_default(&s->lim);
  memset(s->eeprom, 0xff, sizeof(s->eeprom));
  s->eeprom_path = eeprom_path;
  if (eeprom_path != NULL && (f = fopen(eeprom_path, "rb")) != NULL)
    {
      if (fread(s->eeprom, 1, sizeof(s->eeprom), f) != sizeof(s->eeprom))
        {
          memset(s->eeprom, 0xff, sizeof(s->eeprom));
        }

      fclose(f);
    }

  s->hal.ctx = s;
  s->hal.read_temp = hal_read_temp;
  s->hal.set_outputs = hal_set_outputs;
  s->hal.buzzer = hal_buzzer;
  s->hal.sysfan = hal_sysfan;
  s->hal.wdt_feed = hal_wdt_feed;
  s->hal.nv_read = hal_nv_read;
  s->hal.nv_write = hal_nv_write;
  s->hal.console = hal_console;

  sim_stats_reset(s);
  sim_reset_controller(s);
}

void sim_free(struct sim_s *s)
{
  free(s->hist);
  s->hist = NULL;
}

void sim_reset_controller(struct sim_s *s)
{
  /* Board reset: PWM pins idle high = heater and fan off */

  s->plant.heat = 0;
  s->plant.fan = 0;
  s->buzzer = false;
  oven_init(&s->oven, &s->hal, &s->lim);
  oven_ui_init(&s->ui, &s->oven, s->lcd);
  s->wdt_fed_ms = s->now_ms;
  s->next_tick = s->now_ms + OVEN_PERIOD_MS;
  s->next_ui = s->now_ms;
  s->lcd_changed = true;
}

void sim_run(struct sim_s *s, uint32_t ms)
{
  uint32_t end = s->now_ms + ms;

  while ((int32_t)(end - s->now_ms) > 0)
    {
      s->now_ms += SIM_STEP_MS;
      plant_step(&s->plant, SIM_STEP_MS / 1000.0);

      if ((int32_t)(s->now_ms - s->next_tick) >= 0)
        {
          s->next_tick += OVEN_PERIOD_MS;
          tick(s);
        }

      if ((int32_t)(s->now_ms - s->next_ui) >= 0)
        {
          s->next_ui += SIM_UI_MS;
          if (!s->supervisor_hang)
            {
              s->lcd_changed |= oven_ui_step(&s->ui, &s->oven, s->keys,
                                             s->now_ms);
            }
        }
    }
}

void sim_cli(struct sim_s *s, const char *line)
{
  char buf[256];

  snprintf(buf, sizeof(buf), "%s", line);
  oven_cli_line(&s->oven, buf);
}

void sim_stats_reset(struct sim_s *s)
{
  memset(&s->stats, 0, sizeof(s->stats));
  s->stats.liquidus = 217.0;
  s->plant.energy = 0;
}

const struct sim_sample_s *sim_sample(const struct sim_s *s, uint32_t i)
{
  if (i >= s->nhist || s->nhist - i > SIM_HIST)
    {
      return NULL;
    }

  return &s->hist[i % SIM_HIST];
}

void sim_eeprom_blank(struct sim_s *s)
{
  memset(s->eeprom, 0xff, sizeof(s->eeprom));
  eeprom_save(s);
}

/* What the legacy firmware leaves behind: settings at 0x62 with gain and
 * offset calibrated on the left TC, profile 2 selected, and custom
 * profile 1 written (big endian, 10 s steps).
 */

void sim_eeprom_legacy(struct sim_s *s)
{
  static const uint16_t prof1[] =
  {
    50, 50, 60, 80, 100, 120, 140, 150, 155, 160, 165, 170, 175, 180, 190,
    200, 210, 220, 230, 235, 230, 220, 200, 180, 160, 140, 120, 100, 80
  };

  uint8_t *e = s->eeprom;

  memset(e, 0xff, OVEN_NV_SIZE);
  memset(e + 0x02, 0, 96);
  for (size_t i = 0; i < sizeof(prof1) / sizeof(prof1[0]); i++)
    {
      e[0x02 + 2 * i] = (uint8_t)(prof1[i] >> 8);
      e[0x02 + 2 * i + 1] = (uint8_t)prof1[i];
    }

  e[0x62] = 'J';
  e[0x63] = 'W';
  e[0x64] = 9;          /* items */
  e[0x65] = 20;         /* beep 2.0 s */
  e[0x66] = 2;          /* profile 2 */
  e[0x67] = 105;        /* left gain 1.05 */
  e[0x68] = 92;         /* left offset -2.00 C */
  e[0x69] = 100;        /* right gain 1.00 */
  e[0x6a] = 100;        /* right offset 0 */
  e[0x6b] = 16;         /* min fan 16/255 */
  e[0x6c] = 0;          /* bake 150 C */
  e[0x6d] = 150;
  eeprom_save(s);
}

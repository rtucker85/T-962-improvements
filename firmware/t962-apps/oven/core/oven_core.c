/****************************************************************************
 * t962-apps/oven/core/oven_core.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Mode state machine, control step and commands.
 *
 *   IDLE    heater off; the fan cools the oven down to OVEN_STANDBY_C
 *   REFLOW  follow the selected profile, then back to IDLE with a beep
 *   BAKE    hold a setpoint, optionally for a time counted from when the
 *           oven first gets within 2 C of it (the preheat before that)
 *   MANUAL  fixed heater and fan, heater capped and time limited
 *   FAULT   heater off, latched until cleared (oven_safety.c)
 *
 * The control step only computes the requested outputs.  The supervisor
 * (oven_safety.c) applies them, and has the last word.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "oven.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char *const g_custom_names[OVEN_NCUSTOM] =
{
  "CUSTOM #1", "CUSTOM #2"
};

static const char *const g_fault_names[OVEN_F_COUNT] =
{
  "TC FAULT", "NO READINGS", "OVERTEMP", "OVER PEAK", "NO RISE",
  "HEATER STUCK", "TC SPREAD", "CONTROL HUNG", "IDLE HEAT", "NO TC"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool running(const struct oven_s *o)
{
  return o->ctl.mode == OVEN_REFLOW || o->ctl.mode == OVEN_BAKE ||
         o->ctl.mode == OVEN_MANUAL;
}

static void set_mode(struct oven_s *o, uint8_t mode)
{
  struct oven_ctl_s *c = &o->ctl;

  c->mode = mode;
  c->start_ms = o->now_ms;
  c->run_ms = 0;
  c->preheat = false;
  c->out = 0;
  c->heat = 0;
  oven_pid_reset(&c->pid);
  o->events |= OVEN_EV_MODE;
}

static void finish(struct oven_s *o)
{
  set_mode(o, OVEN_IDLE);
  o->events |= OVEN_EV_DONE;
  o->beep_until = o->now_ms + o->set.beep_len * 100u;
  o->beep = o->set.beep_len > 0;
}

/* Starting checks shared by the run commands */

static int can_start(const struct oven_s *o)
{
  if (o->ctl.mode == OVEN_FAULT)
    {
      return -EPERM;
    }

  if (o->ctl.mode != OVEN_IDLE)
    {
      return -EBUSY;
    }

  /* Every selected TC must read: a faulty one would trip the run */

  if (!o->temps.valid || o->temps.control == T962_TEMP_INVALID ||
      (o->temps.ok & o->temps.selected) != o->temps.selected)
    {
      return -ENODEV;
    }

  return 0;
}

/* PID output to heater and fan.  The fan runs at least at min_fan
 * while heating and the PID's negative range adds cooling above that.
 */

static void apply_pid(struct oven_s *o, int32_t out)
{
  struct oven_ctl_s *c = &o->ctl;
  uint16_t minfan = o->set.min_fan * 10u;

  c->out = out;
  if (out >= 0)
    {
      c->heat = (uint16_t)(out / 100);
      c->fan = minfan;
    }
  else
    {
      c->heat = 0;
      c->fan = (uint16_t)(minfan +
                          (uint32_t)(-out / 100) * (1000u - minfan) / 1000u);
    }
}

static void control_pid(struct oven_s *o, int16_t sp, int32_t slope,
                        uint32_t dt)
{
  struct oven_ctl_s *c = &o->ctl;
  int16_t pv = o->temps.control;

  c->target = sp;
  if (pv == T962_TEMP_INVALID)
    {
      /* No reading this tick: heater off, keep the PID state */

      c->out = 0;
      c->heat = 0;
      c->fan = o->set.min_fan * 10u;
      return;
    }

  apply_pid(o, oven_pid_step(&c->pid, &o->set, sp, pv, slope, dt));
}

static void control_reflow(struct oven_s *o, uint32_t dt)
{
  struct oven_ctl_s *c = &o->ctl;
  const struct oven_profile_s *p = &o->profiles[c->profile];
  int16_t sp;
  int16_t ahead;
  int32_t slope;
  int32_t dummy;

  c->run_ms = o->now_ms - c->start_ms;
  if (!oven_profile_at(p, c->run_ms, &sp, &slope))
    {
      finish(o);
      return;
    }

  c->setpoint = sp;

  /* On rising ramps aim at where the profile will be lead_s from now:
   * the oven lags (the legacy firmware used the next 10 s point).
   */

  if (o->set.lead_s > 0)
    {
      if (!oven_profile_at(p, c->run_ms + o->set.lead_s * 1000u, &ahead,
                           &dummy))
        {
          ahead = (int16_t)OVEN_T16(p->pts[p->n - 1].c);
        }

      if (ahead > sp)
        {
          sp = ahead;
        }
    }

  control_pid(o, sp, slope, dt);
}

static void control_bake(struct oven_s *o, uint32_t dt)
{
  struct oven_ctl_s *c = &o->ctl;
  int16_t sp = (int16_t)OVEN_T16(c->bake_c);

  c->setpoint = sp;
  if (c->preheat)
    {
      /* Within 2 C: the PID may settle just below the setpoint */

      if (o->temps.control != T962_TEMP_INVALID &&
          o->temps.control >= sp - OVEN_T16(2))
        {
          c->preheat = false;
          c->start_ms = o->now_ms;
        }
    }
  else
    {
      c->run_ms = o->now_ms - c->start_ms;
      if (c->bake_s > 0 && c->run_ms >= c->bake_s * 1000u)
        {
          finish(o);
          return;
        }
    }

  control_pid(o, sp, 0, dt);
}

static void control_idle(struct oven_s *o)
{
  struct oven_ctl_s *c = &o->ctl;
  int32_t t = o->temps.control;

  c->setpoint = (int16_t)OVEN_T16(OVEN_STANDBY_C);
  c->target = c->setpoint;
  c->heat = 0;
  c->out = 0;
  c->fan = 0;

  /* Full fan from 10 C above standby, proportional below */

  if (t != T962_TEMP_INVALID && t > c->setpoint)
    {
      int32_t fan = (t - c->setpoint) * 100 / 16;

      c->fan = (uint16_t)(fan > 1000 ? 1000 : fan);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_limits_default(struct oven_limits_s *lim)
{
  lim->overtemp_c = 300;
  lim->peak_margin_c = 25;
  lim->spread_c = 30;
  lim->norise_heat_pct = 90;
  lim->norise_s = 60;
  lim->norise_c = 5;
  lim->stuck_s = 45;
  lim->stuck_c = 10;
  lim->stale_ms = 2000;
  lim->heartbeat_ms = 1000;
  lim->bad_reads = 3;
  lim->manual_heat_pct = 50;
  lim->manual_s = 300;
}

/* Loads the settings, so hal->nv_read must work by now.  Returns with
 * the oven IDLE and the outputs not yet driven: call oven_supervise.
 */

void oven_init(struct oven_s *o, const struct oven_hal_s *hal,
               const struct oven_limits_s *lim)
{
  memset(o, 0, sizeof(*o));
  o->hal = hal;
  if (lim != NULL)
    {
      o->lim = *lim;
    }
  else
    {
      oven_limits_default(&o->lim);
    }

  for (int i = 0; i < g_oven_nbuiltin; i++)
    {
      o->profiles[i] = g_oven_builtin[i];
    }

  for (int n = 0; n < OVEN_NCUSTOM; n++)
    {
      struct oven_profile_s *p = &o->profiles[g_oven_nbuiltin + n];

      p->name = g_custom_names[n];
      p->n = 0;
      p->pts = o->custom[n].pts;
    }

  o->nprofiles = (uint8_t)(g_oven_nbuiltin + OVEN_NCUSTOM);
  o->temps.control = T962_TEMP_INVALID;
  o->temps.hottest = T962_TEMP_INVALID;
  o->temps.cj = T962_TEMP_INVALID;
  for (int i = 0; i < T962_NTC; i++)
    {
      o->temps.tc[i] = T962_TEMP_INVALID;
    }

  oven_settings_load(o);
  if (o->set.profile >= o->nprofiles)
    {
      o->set.profile = 0;
    }

  o->ctl.mode = OVEN_IDLE;
  o->events = OVEN_EV_MODE;
}

void oven_control(struct oven_s *o, uint32_t now_ms)
{
  struct oven_ctl_s *c = &o->ctl;
  uint32_t dt = c->steps ? now_ms - c->last_ms : OVEN_PERIOD_MS;

  o->now_ms = now_ms;
  c->last_ms = now_ms;
  c->steps++;

  switch (c->mode)
    {
      case OVEN_REFLOW:
        control_reflow(o, dt);
        break;

      case OVEN_BAKE:
        control_bake(o, dt);
        break;

      case OVEN_MANUAL:
        c->run_ms = now_ms - c->start_ms;
        c->setpoint = T962_TEMP_INVALID;
        c->heat = c->man_heat;
        c->fan = c->man_fan;
        if (c->run_ms >= o->lim.manual_s * 1000u)
          {
            set_mode(o, OVEN_IDLE);
            o->events |= OVEN_EV_TIMEOUT;
            control_idle(o);
          }
        break;

      case OVEN_FAULT:
        c->setpoint = T962_TEMP_INVALID;
        c->heat = 0;
        c->fan = 0;
        break;

      default:
        control_idle(o);
        break;
    }

  if (c->mode == OVEN_IDLE)
    {
      oven_nv_flush(o, now_ms, false);
    }
}

void oven_watchdog_reset(struct oven_s *o)
{
  o->reset_wdt = true;
  oven_printf(o, "Restarted by the watchdog: the controller had stopped "
                 "responding.\nThe heater was off from the reset.\n");
}

void oven_mark_dirty(struct oven_s *o)
{
  o->nv_dirty = true;
  o->nv_dirty_ms = o->now_ms;
}

/* Settings are written 2 s after the last change, and only while not
 * running (an EEPROM write takes a few ms per 8 byte page).
 */

bool oven_nv_flush(struct oven_s *o, uint32_t now_ms, bool force)
{
  bool wrote = false;

  if (o->nv_raw || running(o) || (!o->nv_dirty && o->custom_dirty == 0) ||
      (!force && now_ms - o->nv_dirty_ms < 2000))
    {
      return false;
    }

  /* First save after a legacy import: the new layout replaces all of
   * the old one, custom profiles included.
   */

  if (o->nv_legacy)
    {
      o->nv_dirty = true;
      o->custom_dirty = (1 << OVEN_NCUSTOM) - 1;
      o->nv_legacy = false;
    }

  if (o->nv_dirty && oven_settings_save(o) >= 0)
    {
      wrote = true;
    }

  for (int n = 0; n < OVEN_NCUSTOM; n++)
    {
      if ((o->custom_dirty & (1 << n)) != 0 && oven_custom_save(o, n) >= 0)
        {
          wrote = true;
        }
    }

  /* Give up on a failing EEPROM until the next change */

  o->nv_dirty = false;
  o->custom_dirty = 0;
  return wrote;
}

int oven_setpoint_max(const struct oven_s *o)
{
  return o->lim.overtemp_c - o->lim.peak_margin_c;
}

int oven_reflow(struct oven_s *o, int profile)
{
  const struct oven_profile_s *p;
  int ret = can_start(o);

  if (ret < 0)
    {
      return ret;
    }

  if (profile < 0)
    {
      profile = o->set.profile;
    }

  if (profile >= o->nprofiles)
    {
      return -EINVAL;
    }

  p = &o->profiles[profile];
  if (p->n < 2)
    {
      return -EINVAL;
    }

  if (oven_profile_peak(p) > oven_setpoint_max(o))
    {
      return -ERANGE;
    }

  set_mode(o, OVEN_REFLOW);
  o->ctl.profile = (uint8_t)profile;
  o->ctl.peak = oven_profile_peak(p);
  oven_profile_at(p, 0, &o->ctl.setpoint, &(int32_t){0});
  o->beep = false;
  return 0;
}

int oven_bake(struct oven_s *o, int setpoint_c, uint32_t seconds)
{
  int ret = can_start(o);

  if (ret < 0)
    {
      return ret;
    }

  if (setpoint_c < OVEN_SETPOINT_MIN || setpoint_c > oven_setpoint_max(o) ||
      seconds > OVEN_BAKE_TIME_MAX)
    {
      return -ERANGE;
    }

  set_mode(o, OVEN_BAKE);
  o->ctl.bake_c = (uint16_t)setpoint_c;
  o->ctl.bake_s = seconds;
  o->ctl.peak = (int16_t)setpoint_c;
  o->ctl.preheat = seconds > 0;
  o->ctl.setpoint = (int16_t)OVEN_T16(setpoint_c);
  o->beep = false;

  if (o->set.bake_setpoint != setpoint_c)
    {
      o->set.bake_setpoint = (uint16_t)setpoint_c;
      oven_mark_dirty(o);
    }

  return 0;
}

/* Starts manual mode, or changes the outputs if already in it */

int oven_manual(struct oven_s *o, int heat_pct, int fan_pct)
{
  if (heat_pct < 0 || heat_pct > o->lim.manual_heat_pct ||
      fan_pct < 0 || fan_pct > 100)
    {
      return -ERANGE;
    }

  if (o->ctl.mode != OVEN_MANUAL)
    {
      int ret = can_start(o);

      if (ret < 0)
        {
          return ret;
        }

      set_mode(o, OVEN_MANUAL);
      o->ctl.peak = 0;
    }

  o->ctl.man_heat = (uint16_t)(heat_pct * 10);
  o->ctl.man_fan = (uint16_t)(fan_pct * 10);
  return 0;
}

void oven_stop(struct oven_s *o)
{
  if (running(o))
    {
      set_mode(o, OVEN_IDLE);
    }
}

/* Leave FAULT.  Refused (-EBUSY) while a fault condition is present. */

int oven_fault_clear(struct oven_s *o)
{
  if ((o->safety.active & ~(OVEN_F_NOTC | OVEN_F_TC | OVEN_F_SPREAD |
                            OVEN_F_NORISE | OVEN_F_OVERPEAK)) != 0)
    {
      return -EBUSY;
    }

  o->safety.faults = 0;
  o->alarm_quiet = false;
  if (o->ctl.mode == OVEN_FAULT)
    {
      set_mode(o, OVEN_IDLE);
    }

  return 0;
}

void oven_trip(struct oven_s *o, uint16_t faults)
{
  uint16_t new = faults & ~o->safety.faults;

  o->safety.faults |= faults;
  if (o->ctl.mode != OVEN_FAULT)
    {
      set_mode(o, OVEN_FAULT);
      o->alarm_quiet = false;
      o->beep = false;
    }

  if (new != 0)
    {
      o->events |= OVEN_EV_FAULT;
    }
}

int oven_select_profile(struct oven_s *o, int profile)
{
  if (profile < 0 || profile >= o->nprofiles)
    {
      return -EINVAL;
    }

  if (o->set.profile != profile)
    {
      o->set.profile = (uint8_t)profile;
      oven_mark_dirty(o);
    }

  return 0;
}

/* Any key silences the done beep and the fault alarm */

void oven_keys(struct oven_s *o, uint8_t pressed, uint8_t held)
{
  o->keys = held;
  if (pressed != 0)
    {
      o->beep = false;
      if (o->ctl.mode == OVEN_FAULT)
        {
          o->alarm_quiet = true;
        }
    }
}

const char *oven_mode_name(const struct oven_s *o)
{
  switch (o->ctl.mode)
    {
      case OVEN_REFLOW:
        return "REFLOW";

      case OVEN_BAKE:
        return o->ctl.preheat ? "BAKE-PREHEAT" : "BAKE";

      case OVEN_MANUAL:
        return "MANUAL";

      case OVEN_FAULT:
        return "FAULT";

      default:
        return "STANDBY";   /* The legacy name, serial-control.py uses it */
    }
}

const char *oven_fault_name(int bit)
{
  return (bit >= 0 && bit < OVEN_F_COUNT) ? g_fault_names[bit] : "?";
}

/****************************************************************************
 * t962-apps/oven/core/oven_safety.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The supervisor tick: read the sensors, check, drive the outputs.
 *
 * It does not trust the control step.  Every tick it checks
 *
 *   always
 *     OVERTEMP      any usable TC above lim.overtemp_c
 *     STUCK         heater off for lim.stuck_s, then rising lim.stuck_c
 *                   above the lowest reading since (heater stuck on)
 *     HEARTBEAT     the control step has not run for lim.heartbeat_ms
 *     IDLEHEAT      heat requested while idle or faulted
 *
 *   while running (reflow, bake, manual)
 *     TC            a selected TC bad for lim.bad_reads reads in a row
 *     STALE         no new readings for lim.stale_ms
 *     NOTC          no TC to control on
 *     OVERPEAK      any usable TC lim.peak_margin_c above the run's peak
 *     SPREAD        selected TCs more than lim.spread_c apart
 *     NORISE        heater at lim.norise_heat_pct or more for
 *                   lim.norise_s without lim.norise_c of rise
 *
 * and any of them latches FAULT: heater off, fan on while hot, alarm.
 * The heater duty it applies is also capped in manual mode and forced
 * to zero whenever there is no reading to control on.
 *
 * It feeds the watchdog every tick, so the watchdog catches a hung or
 * crashed supervisor; a hung control step trips HEARTBEAT instead.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define RUN_ONLY  (OVEN_F_TC | OVEN_F_STALE | OVEN_F_NOTC | OVEN_F_OVERPEAK | \
                   OVEN_F_SPREAD | OVEN_F_NORISE)

#define SYSFAN_CJ_C     40   /* Electronics fan above this board temp */
#define SYSFAN_OVEN_C   60   /* ... or this oven temperature */
#define FAULT_FAN_C     50   /* Faulted: cool down to this */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool running(const struct oven_s *o)
{
  return o->ctl.mode == OVEN_REFLOW || o->ctl.mode == OVEN_BAKE ||
         o->ctl.mode == OVEN_MANUAL;
}

/* The DS18B20 is the analog thermocouples' cold junction.  It sits on
 * the controller board, whose temperature moves by a few degrees over a
 * whole run, so a reading it misses is replaced by the last good one
 * rather than stopping a reflow.  Only a DS18B20 that has never been read
 * leaves the analog path on its assumed 25 degrees.
 */

static void hold_cj(struct oven_s *o, struct t962_temp_s *raw)
{
  struct oven_safety_s *s = &o->safety;

  if (raw->ds18b20 != T962_TEMP_INVALID)
    {
      s->cj_have = true;
      s->cj_good = raw->ds18b20;
      s->cj_bad = 0;
      return;
    }

  if (!s->cj_have)
    {
      return;
    }

  raw->ds18b20 = s->cj_good;
  for (int i = 0; i < T962_NTC; i++)
    {
      if (raw->tc[i].source == T962_TC_ANALOG &&
          raw->tc[i].cold == T962_TEMP_INVALID)
        {
          raw->tc[i].cold = s->cj_good;
        }
    }

  if (s->cj_bad < UINT32_MAX)
    {
      s->cj_bad++;
    }
}

static void read_sensors(struct oven_s *o)
{
  struct t962_temp_s raw;
  struct oven_temps_s *t = &o->temps;

  if (o->hal->read_temp(o->hal->ctx, &raw) >= 0)
    {
      bool had = o->safety.cj_have;
      bool held = had && raw.ds18b20 == T962_TEMP_INVALID;

      hold_cj(o, &raw);
      oven_temp_convert(&o->set, &raw, t);
      t->cj_held = held;
      return;
    }

  /* Read failed: nothing usable this tick, the sequence stands still */

  t->ok = 0;
  t->read_ok = false;
  t->control = T962_TEMP_INVALID;
  t->hottest = T962_TEMP_INVALID;
}

static uint16_t check(struct oven_s *o, uint32_t now)
{
  struct oven_safety_s *s = &o->safety;
  const struct oven_limits_s *lim = &o->lim;
  const struct oven_temps_s *t = &o->temps;
  int16_t pv = t->control;
  int16_t lo = INT16_MAX;
  int16_t hi = INT16_MIN;
  uint8_t nsel = 0;
  uint16_t f = 0;

  /* Sensors */

  if (t->seq != s->last_seq)
    {
      s->last_seq = t->seq;
      s->seq_ms = now;
    }

  if (now - s->seq_ms > lim->stale_ms)
    {
      f |= OVEN_F_STALE;
    }

  if (t->selected == 0)
    {
      f |= OVEN_F_NOTC;
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      uint8_t bit = (uint8_t)(1 << i);

      if ((t->selected & bit) == 0)
        {
          s->bad[i] = 0;
          continue;
        }

      /* A failed read says nothing about the TCs: STALE covers it */

      if (!t->read_ok)
        {
          continue;
        }

      if ((t->ok & bit) == 0)
        {
          if (s->bad[i] < UINT8_MAX)
            {
              s->bad[i]++;
            }

          if (s->bad[i] >= lim->bad_reads)
            {
              f |= OVEN_F_TC;
            }

          continue;
        }

      s->bad[i] = 0;
      nsel++;
      lo = t->tc[i] < lo ? t->tc[i] : lo;
      hi = t->tc[i] > hi ? t->tc[i] : hi;
    }

  if (nsel >= 2 && hi - lo > OVEN_T16(lim->spread_c))
    {
      f |= OVEN_F_SPREAD;
    }

  /* Temperature limits */

  if (t->hottest != T962_TEMP_INVALID)
    {
      if (t->hottest > OVEN_T16(lim->overtemp_c))
        {
          f |= OVEN_F_OVERTEMP;
        }

      if (o->ctl.peak > 0 &&
          t->hottest > OVEN_T16(o->ctl.peak + lim->peak_margin_c))
        {
          f |= OVEN_F_OVERPEAK;
        }
    }

  /* Heater on but no rise: a TC out of place or the heater dead */

  if (s->heat >= lim->norise_heat_pct * 10u && pv != T962_TEMP_INVALID)
    {
      if (pv > s->norise_ref + OVEN_T16(lim->norise_c))
        {
          s->norise_ref = pv;
          s->norise_ms = now;
        }
      else if (now - s->norise_ms > lim->norise_s * 1000u)
        {
          f |= OVEN_F_NORISE;
        }
    }
  else
    {
      s->norise_ref = pv;
      s->norise_ms = now;
    }

  /* Heater off but rising: the heater is on regardless.  The first
   * stuck_s after switching off are ignored (the oven overshoots).
   */

  if (s->heat > 0)
    {
      s->heater_was_on = true;
    }
  else if (pv != T962_TEMP_INVALID)
    {
      if (s->heater_was_on)
        {
          s->heater_was_on = false;
          s->stuck_ms = now;
        }

      if (now - s->stuck_ms <= lim->stuck_s * 1000u || pv < s->stuck_min ||
          s->stuck_min == T962_TEMP_INVALID)
        {
          s->stuck_min = pv;
        }
      else if (pv > s->stuck_min + OVEN_T16(lim->stuck_c))
        {
          f |= OVEN_F_STUCK;
        }
    }

  /* The control step */

  if (o->ctl.steps != s->hb_steps)
    {
      s->hb_steps = o->ctl.steps;
      s->hb_ms = now;
    }
  else if (now - s->hb_ms > lim->heartbeat_ms)
    {
      f |= OVEN_F_HEARTBEAT;
    }

  if (!running(o) && o->ctl.heat > 0)
    {
      f |= OVEN_F_IDLEHEAT;
    }

  return f;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_supervise(struct oven_s *o, uint32_t now)
{
  struct oven_safety_s *s = &o->safety;
  const struct oven_hal_s *hal = o->hal;
  const struct oven_temps_s *t = &o->temps;
  uint16_t heat = 0;
  uint16_t fan = 0;
  uint16_t trip;
  bool buzz;
  bool sysfan;

  o->now_ms = now;
  read_sensors(o);

  if (!s->started)
    {
      s->started = true;
      s->last_seq = t->seq;
      s->seq_ms = now;
      s->hb_steps = o->ctl.steps;
      s->hb_ms = now;
      s->norise_ref = t->control;
      s->norise_ms = now;
      s->stuck_min = t->control;
      s->stuck_ms = now;
    }

  s->active = check(o, now);
  trip = s->active & (running(o) ? 0xffff : (uint16_t)~RUN_ONLY);
  if (trip != 0)
    {
      oven_trip(o, trip);
    }

  /* Outputs */

  switch (o->ctl.mode)
    {
      case OVEN_REFLOW:
      case OVEN_BAKE:
      case OVEN_MANUAL:
        heat = o->ctl.heat > 1000 ? 1000 : o->ctl.heat;
        fan = o->ctl.fan > 1000 ? 1000 : o->ctl.fan;
        if (o->ctl.mode == OVEN_MANUAL &&
            heat > o->lim.manual_heat_pct * 10u)
          {
            heat = o->lim.manual_heat_pct * 10u;
          }

        if (t->control == T962_TEMP_INVALID)
          {
            heat = 0;
          }
        break;

      case OVEN_FAULT:

        /* Cool down, and keep cooling if there is nothing to go by */

        if (t->hottest == T962_TEMP_INVALID ||
            t->hottest > OVEN_T16(FAULT_FAN_C))
          {
            fan = 1000;
          }
        break;

      default:
        fan = o->ctl.fan > 1000 ? 1000 : o->ctl.fan;
        break;
    }

  s->heat = heat;
  s->fan = fan;
  hal->set_outputs(hal->ctx, heat, fan);

  /* Done beep, or the fault alarm: 0.5 s every 2 s until silenced */

  if (o->beep && (int32_t)(now - o->beep_until) >= 0)
    {
      o->beep = false;
    }

  buzz = o->beep;
  if (o->ctl.mode == OVEN_FAULT && !o->alarm_quiet)
    {
      buzz = (now / 500) % 4 == 0;
    }

  if (hal->buzzer != NULL)
    {
      hal->buzzer(hal->ctx, buzz);
    }

  /* Electronics fan: running, hot board or oven, or no way to tell */

  sysfan = running(o) || t->cj == T962_TEMP_INVALID ||
           t->cj > OVEN_T16(SYSFAN_CJ_C) ||
           (t->hottest != T962_TEMP_INVALID &&
            t->hottest > OVEN_T16(SYSFAN_OVEN_C));
  if (hal->sysfan != NULL)
    {
      hal->sysfan(hal->ctx, sysfan);
    }

  if (hal->wdt_feed != NULL)
    {
      hal->wdt_feed(hal->ctx);
    }
}

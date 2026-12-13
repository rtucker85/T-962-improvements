/****************************************************************************
 * t962-apps/oven/core/oven_temp.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Raw /dev/temp readings to calibrated temperatures.
 *
 *   MAX318xx  T = hot * gain + offset
 *   analog    T = adc * gain + cold junction + offset
 *
 * The analog path's ADC count is nominally 1/16 degree C of thermocouple
 * voltage above the cold junction (the legacy firmware's scaling), so
 * gain and offset are the same calibration the legacy setup menu had.
 *
 * The analog path reads 0 (T962_TC_RANGE) when the oven is colder than
 * the controller board: that is taken as the cold junction temperature.
 *
 * The control temperature is the hottest usable selected channel.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "oven.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int16_t clamp16(int32_t v)
{
  if (v > INT16_MAX)
    {
      return INT16_MAX;
    }

  if (v <= INT16_MIN)
    {
      return INT16_MIN + 1;
    }

  return (int16_t)v;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_temp_convert(const struct oven_settings_s *set,
                       const struct t962_temp_s *raw,
                       struct oven_temps_s *out)
{
  int16_t cj = T962_TEMP_INVALID;

  memset(out, 0, sizeof(*out));
  out->seq = raw->seq;
  out->valid = true;
  out->read_ok = true;
  out->control = T962_TEMP_INVALID;
  out->hottest = T962_TEMP_INVALID;

  /* Cold junction to show: the DS18B20, else the first MAX318xx */

  if (raw->ds18b20 != T962_TEMP_INVALID)
    {
      cj = raw->ds18b20;
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      const struct t962_tc_s *tc = &raw->tc[i];
      uint8_t bit = (uint8_t)(1 << i);
      int32_t t;

      out->source[i] = tc->source;
      out->fault[i] = tc->fault;
      out->tc[i] = T962_TEMP_INVALID;
      out->hot[i] = tc->hot;

      if (tc->source == T962_TC_NONE)
        {
          continue;
        }

      out->present |= bit;

      if (cj == T962_TEMP_INVALID && tc->source != T962_TC_ANALOG)
        {
          cj = tc->cold;
        }

      /* Analog at its lower rail: the oven is at or below the cold
       * junction (a cold oven next to a warm controller), which is a
       * reading, not a fault.
       */

      if ((tc->fault & ~(tc->source == T962_TC_ANALOG ? T962_TC_RANGE : 0))
          != 0 || tc->hot == T962_TEMP_INVALID)
        {
          continue;
        }

      t = (int32_t)tc->hot * set->tc_gain[i] / 1000 + set->tc_offset[i];

      if (tc->source == T962_TC_ANALOG)
        {
          if (tc->hot < 0)
            {
              out->fault[i] |= T962_TC_COMM;
              continue;
            }

          if (tc->cold != T962_TEMP_INVALID)
            {
              t += tc->cold;
            }
          else
            {
              t += OVEN_T16(OVEN_CJ_ASSUMED_C);
              out->cj_assumed = true;
            }
        }

      out->tc[i] = clamp16(t);
      out->ok |= bit;
    }

  out->cj = cj;

  /* Fall back to every channel there is if none of the chosen ones are */

  out->selected = set->tc_mask & out->present;
  if (out->selected == 0)
    {
      out->selected = out->present;
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      uint8_t bit = (uint8_t)(1 << i);

      if ((out->ok & bit) == 0)
        {
          continue;
        }

      if (out->hottest == T962_TEMP_INVALID || out->tc[i] > out->hottest)
        {
          out->hottest = out->tc[i];
        }

      if ((out->selected & bit) != 0 &&
          (out->control == T962_TEMP_INVALID || out->tc[i] > out->control))
        {
          out->control = out->tc[i];
        }
    }
}

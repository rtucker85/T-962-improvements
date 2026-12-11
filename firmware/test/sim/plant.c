/****************************************************************************
 * test/sim/plant.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "plant.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* xorshift32: deterministic noise, so test runs repeat exactly */

static double rnd(struct plant_s *pl)
{
  uint32_t x = pl->rng;

  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  pl->rng = x;
  return (x >> 8) / 16777216.0;       /* 0 .. 1 */
}

static double noise(struct plant_s *pl, double amp)
{
  return (rnd(pl) * 2.0 - 1.0) * amp;
}

static int16_t q16(double c, int step)
{
  long v = lround(c * 16.0 / step) * step;

  return (int16_t)(v > 32000 ? 32000 : v < -32000 ? -32000 : v);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void plant_init(struct plant_s *pl, uint8_t source, uint8_t ntc)
{
  static const double ir[T962_NTC] =
  {
    0.06, 0.03, 0.04, 0.05             /* Left runs a little hotter */
  };

  static const double gerr[T962_NTC] =
  {
    1.03, 0.98, 1.00, 1.01
  };

  memset(pl, 0, sizeof(*pl));
  pl->p.p_heater = 800.0;
  pl->p.c[0] = 50.0;
  pl->p.c[1] = 320.0;
  pl->p.c[2] = 15.0;
  pl->p.g01 = 15.0;
  pl->p.g12 = 0.6;
  pl->p.g02 = 0.08;
  pl->p.g0a = 0.3;
  pl->p.g1a = 2.4;
  pl->p.g_fan = 2.0;
  pl->p.g_door = 10.0;
  pl->p.ambient = 25.0;
  pl->p.tc_lag = 3.0;
  pl->p.cj_rise = 0.04;

  pl->source = source;
  pl->ntc = ntc > T962_NTC ? T962_NTC : ntc;
  pl->ds18b20 = true;
  pl->rng = 0x12345678;
  for (int i = 0; i < T962_NTC; i++)
    {
      pl->ir_tc[i] = ir[i];
      pl->gain_err[i] = gerr[i];
    }

  /* The stock analog board has two channels */

  if (source == T962_TC_ANALOG && pl->ntc > 2)
    {
      pl->ntc = 2;
    }

  plant_reset_temps(pl, pl->p.ambient);
}

void plant_reset_temps(struct plant_s *pl, double c)
{
  for (int i = 0; i < 3; i++)
    {
      pl->t[i] = c;
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      pl->tc[i] = c;
    }
}

double plant_cj(const struct plant_s *pl)
{
  return pl->p.ambient + 3.0 + pl->p.cj_rise * (pl->t[1] - pl->p.ambient);
}

void plant_step(struct plant_s *pl, double dt)
{
  const struct plant_params_s *p = &pl->p;
  double a = p->ambient;
  double heat = pl->heater_stuck ? 1.0 : pl->heater_dead ? 0.0 : pl->heat;
  double fan = pl->fan_dead ? 0.0 : pl->fan;
  double q_h = heat * p->p_heater;
  double q01 = p->g01 * (pl->t[0] - pl->t[1]);
  double q12 = p->g12 * (pl->t[1] - pl->t[2]);
  double g1 = p->g1a + fan * p->g_fan + (pl->door ? p->g_door : 0.0);

  double q02 = p->g02 * (pl->t[0] - pl->t[2]);

  pl->t[0] += dt * (q_h - q01 - q02 - p->g0a * (pl->t[0] - a)) / p->c[0];
  pl->t[1] += dt * (q01 - q12 - g1 * (pl->t[1] - a)) / p->c[1];
  pl->t[2] += dt * (q12 + q02) / p->c[2];
  pl->energy += q_h * dt;

  /* Thermocouple beads: first order lag towards where they sit */

  for (int i = 0; i < T962_NTC; i++)
    {
      double target;
      double lag = p->tc_lag;

      if (pl->tcfault[i] == TCF_LOOSE)
        {
          target = a + 0.15 * (pl->t[1] - a);
          lag = 30.0;
        }
      else if (i == 2 && pl->tc3_pcb)
        {
          target = pl->t[2];
        }
      else
        {
          target = pl->t[1] + pl->ir_tc[i] * (pl->t[0] - pl->t[1]);
        }

      pl->tc[i] += (target - pl->tc[i]) * (dt / (lag + dt));
    }
}

int plant_read(struct plant_s *pl, struct t962_temp_s *out)
{
  double cj = plant_cj(pl);

  if (pl->read_fail)
    {
      return -EIO;
    }

  memset(out, 0, sizeof(*out));
  pl->seq++;
  out->seq = pl->seq;
  out->ds18b20 = T962_TEMP_INVALID;

  if (pl->source == T962_TC_ANALOG && pl->ds18b20)
    {
      out->ds18b20 = q16(cj + noise(pl, 0.1), 8);   /* 9 bit: 0.5 C */
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      struct t962_tc_s *tc = &out->tc[i];
      uint8_t f = pl->tcfault[i];

      tc->source = i < pl->ntc ? pl->source : T962_TC_NONE;
      tc->hot = T962_TEMP_INVALID;
      tc->cold = T962_TEMP_INVALID;
      if (tc->source == T962_TC_NONE)
        {
          continue;
        }

      if (f == TCF_STUCK && pl->frozen[i].source != T962_TC_NONE)
        {
          *tc = pl->frozen[i];
          continue;
        }

      if (pl->source == T962_TC_ANALOG)
        {
          /* TLC272 + ADC: no fault detection.  An open input drives
           * the amplifier to its rail: a huge reading.
           */

          double counts = (pl->tc[i] - cj) * 16.0 * pl->gain_err[i] +
                          noise(pl, 2.0);

          if (f == TCF_OPEN)
            {
              counts = 16368;
            }
          else if (f == TCF_SHORT)
            {
              counts = noise(pl, 2.0) + 2;
            }

          counts = counts < 0 ? 0 : counts > 16368 ? 16368 : counts;
          tc->hot = (int16_t)lround(counts);
          tc->cold = out->ds18b20;
          tc->fault = tc->hot == 0 ? T962_TC_RANGE : 0;
        }
      else
        {
          tc->hot = q16(pl->tc[i] + noise(pl, 0.2), 4);  /* 0.25 C */
          tc->cold = q16(cj + noise(pl, 0.05), 1);
          if (f == TCF_OPEN)
            {
              tc->fault = T962_TC_OPEN;
            }
          else if (f == TCF_SHORT)
            {
              tc->fault = T962_TC_SHORT_GND;
            }
          else if (f == TCF_COMM && rnd(pl) < 0.5)
            {
              tc->fault = T962_TC_COMM;
            }
        }

      pl->frozen[i] = *tc;
    }

  return 0;
}

int plant_param(struct plant_s *pl, const char *name, double v)
{
  static const struct
  {
    const char *name;
    size_t off;
  }
  params[] =
  {
#define P(n, f) { n, offsetof(struct plant_params_s, f) }
    P("p_heater", p_heater), P("c0", c[0]), P("c1", c[1]), P("c2", c[2]),
    P("g01", g01), P("g12", g12), P("g02", g02), P("g0a", g0a),
    P("g1a", g1a), P("g_fan", g_fan), P("g_door", g_door),
    P("ambient", ambient), P("tc_lag", tc_lag), P("cj_rise", cj_rise),
#undef P
  };

  for (size_t i = 0; i < sizeof(params) / sizeof(params[0]); i++)
    {
      if (strcmp(name, params[i].name) == 0)
        {
          *(double *)((char *)&pl->p + params[i].off) = v;
          return 0;
        }
    }

  return -1;
}

const char *plant_source_name(uint8_t source)
{
  switch (source)
    {
      case T962_TC_ANALOG:
        return "analog";

      case T962_TC_MAX31850:
        return "max31850";

      case T962_TC_MAX31855:
        return "max31855";

      default:
        return "none";
    }
}

const char *plant_tcfault_name(uint8_t f)
{
  static const char *const names[] =
  {
    "ok", "open", "short", "loose", "comm", "stuck"
  };

  return f < sizeof(names) / sizeof(names[0]) ? names[f] : "?";
}

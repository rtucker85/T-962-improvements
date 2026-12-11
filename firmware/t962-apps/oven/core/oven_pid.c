/****************************************************************************
 * t962-apps/oven/core/oven_pid.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Fixed-point PID with feed-forward.  The output is -100 % .. +100 %
 * (in milli percent): positive drives the heater, negative the fan.
 *
 *   P   kp * error
 *   I   ki * integral of error, clamped to +-100 %, and not integrated
 *       further while the output is saturated in the same direction
 *   D   -kd * d(measurement)/dt, so setpoint steps do not kick the
 *       output, low-pass filtered over about four steps because the
 *       MAX318xx readings move in 0.25 C steps
 *   FF  kff * slope of the setpoint, for the profile's ramps
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OUT_MAX      100000              /* milli % */
#define INTEG_MAX    ((int32_t)OUT_MAX * 1000)
#define DFILT_SHIFT  2                   /* 1/4 per step */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int32_t clamp32(int64_t v, int32_t lim)
{
  return v > lim ? lim : v < -lim ? -lim : (int32_t)v;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_pid_reset(struct oven_pid_s *pid)
{
  pid->integ = 0;
  pid->dfilt = 0;
  pid->last_pv = 0;
  pid->primed = false;
  pid->p = pid->d = pid->ff = 0;
}

/* sp, pv in t16, slope in t16/s.  Returns milli percent. */

int32_t oven_pid_step(struct oven_pid_s *pid,
                      const struct oven_settings_s *set,
                      int16_t sp, int16_t pv, int32_t slope,
                      uint32_t dt_ms)
{
  int32_t e = (int32_t)sp - pv;
  int64_t u;

  if (dt_ms < 50 || dt_ms > 2000)
    {
      dt_ms = OVEN_PERIOD_MS;
    }

  /* kp: 0.01 %/C, e: 1/16 C  ->  kp * e / 16 * 10 milli % */

  pid->p = clamp32((int64_t)set->kp * e * 10 / 16, 4 * OUT_MAX);

  /* kff: 0.1 %/(C/s), slope: 1/16 C/s  ->  kff * slope / 16 * 100 */

  pid->ff = clamp32((int64_t)set->kff * slope * 100 / 16, 4 * OUT_MAX);

  /* kd: 0.01 %/(C/s), dpv / dt: 1/16 C per dt_ms
   *   -> kd * dpv / 16 * 1000 / dt_ms * 10 = kd * dpv * 625 / dt_ms
   */

  if (pid->primed)
    {
      int32_t draw = clamp32(-(int64_t)set->kd * (pv - pid->last_pv) *
                             625 / (int32_t)dt_ms, 4 * OUT_MAX);

      pid->dfilt += (draw - pid->dfilt) >> DFILT_SHIFT;
    }

  pid->d = pid->dfilt;
  pid->last_pv = pv;
  pid->primed = true;

  /* ki: 0.0001 %/(C s), e: 1/16 C, dt: ms, integ: 1e-6 %
   *   -> ki * e / 16 * dt / 1000 * 100 = ki * e * dt / 160
   */

  u = (int64_t)pid->p + pid->d + pid->ff + pid->integ / 1000;
  if (!((u >= OUT_MAX && e > 0) || (u <= -OUT_MAX && e < 0)))
    {
      int64_t di = (int64_t)set->ki * e * (int32_t)dt_ms / 160;

      pid->integ = clamp32((int64_t)pid->integ + di, INTEG_MAX);
    }

  u = (int64_t)pid->p + pid->d + pid->ff + pid->integ / 1000;
  return clamp32(u, OUT_MAX);
}

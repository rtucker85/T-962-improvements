/****************************************************************************
 * t962-apps/oven/core/oven_profile.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Reflow profiles: a list of (time, temperature) points with straight
 * lines between them.  The run ends at the last point.
 *
 * The built-in profiles are the legacy firmware's 10 s tables with the
 * collinear points removed, so they produce exactly the same setpoints.
 *
 * EEPROM format of a custom profile (OVEN_NV_PROFILE_SIZE bytes):
 *
 *   [0]     number of points (0xff: never written)
 *   [1]     format version (1)
 *   [2..3]  CRC-16 of bytes 0, 1 and the points, little endian
 *   [4..]   points, 16 bits little endian each:
 *             bits 15..9  seconds since the previous point / 5
 *             bits  8..0  temperature, degree C
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PACK_VERSION   1
#define PACK_HDR       4
#define PACK_TSTEP     5
#define PACK_DTMAX     (127 * PACK_TSTEP)
#define PACK_CMAX      511

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Amtech SynTECH-LF, normal temperature lead free (peak 245 C) */

static const struct oven_point_s g_syntech[] =
{
  {0, 50}, {30, 50}, {120, 140}, {140, 158}, {150, 166}, {180, 193},
  {190, 201}, {210, 219}, {220, 230}, {230, 240}, {240, 245}, {250, 240},
  {260, 230}, {270, 219}, {330, 177}, {390, 57}
};

/* NC-31 low temperature lead free (peak 160 C) */

static const struct oven_point_s g_nc31[] =
{
  {0, 50}, {30, 50}, {40, 55}, {60, 85}, {90, 100}, {100, 102},
  {110, 105}, {120, 107}, {130, 110}, {140, 112}, {150, 115}, {160, 117},
  {170, 120}, {180, 122}, {200, 132}, {210, 138}, {230, 158}, {240, 160},
  {250, 158}, {270, 138}, {370, 58}
};

/* Amtech 4300 63Sn/37Pb leaded (peak 215 C) */

static const struct oven_point_s g_am4300[] =
{
  {0, 50}, {20, 50}, {30, 60}, {50, 86}, {60, 100}, {80, 126}, {90, 140},
  {100, 143}, {110, 147}, {120, 150}, {130, 154}, {140, 157}, {150, 161},
  {160, 164}, {170, 168}, {180, 171}, {210, 183}, {230, 207}, {240, 215},
  {250, 207}, {270, 183}, {280, 168}, {300, 140}, {310, 125}, {330, 97},
  {340, 82}, {360, 54}
};

/* Ramp speed test: step to 245 C and back */

static const struct oven_point_s g_ramptest[] =
{
  {0, 50}, {30, 50}, {40, 245}, {240, 245}, {250, 50}, {390, 50}
};

/* PID test: 5 % setpoint steps around 171 C */

static const struct oven_point_s g_pidtest[] =
{
  {0, 171}, {150, 171}, {160, 180}, {230, 180}, {240, 171}, {310, 171}
};

#define PROFILE(name, pts) { name, sizeof(pts) / sizeof(pts[0]), pts }

/* Same order as the legacy firmware, so "select profile <n>" and the
 * imported profile index keep their meaning.  The custom profiles follow.
 */

const struct oven_profile_s g_oven_builtin[] =
{
  PROFILE("AMTECH SYNTECH-LF", g_syntech),
  PROFILE("NC-31 LOW-TEMP LF", g_nc31),
  PROFILE("4300 63SN/37PB", g_am4300),
  PROFILE("RAMP SPEED TEST", g_ramptest),
  PROFILE("PID CONTROL TEST", g_pidtest),
};

const uint8_t g_oven_nbuiltin =
  sizeof(g_oven_builtin) / sizeof(g_oven_builtin[0]);

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* Setpoint (t16) and its slope (t16 per second) at t_ms into the run.
 * Returns false when the profile has ended.
 */

bool oven_profile_at(const struct oven_profile_s *p, uint32_t t_ms,
                     int16_t *sp, int32_t *slope)
{
  int i;

  if (p == NULL || p->n == 0 || t_ms >= p->pts[p->n - 1].t * 1000ul)
    {
      return false;
    }

  if (t_ms < p->pts[0].t * 1000ul)
    {
      *sp = (int16_t)OVEN_T16(p->pts[0].c);
      *slope = 0;
      return true;
    }

  for (i = 0; i < p->n - 1; i++)
    {
      uint32_t t0 = p->pts[i].t * 1000ul;
      uint32_t t1 = p->pts[i + 1].t * 1000ul;

      if (t_ms < t1)
        {
          int32_t c0 = OVEN_T16(p->pts[i].c);
          int32_t dc = OVEN_T16(p->pts[i + 1].c) - c0;
          int32_t dt = (int32_t)(t1 - t0);

          *sp = (int16_t)(c0 + (int32_t)((int64_t)dc * (int32_t)(t_ms - t0)
                                         / dt));
          *slope = (int32_t)((int64_t)dc * 1000 / dt);
          return true;
        }
    }

  return false;
}

int16_t oven_profile_peak(const struct oven_profile_s *p)
{
  int16_t peak = 0;

  for (int i = 0; p != NULL && i < p->n; i++)
    {
      if (p->pts[i].c > peak)
        {
          peak = p->pts[i].c;
        }
    }

  return peak;
}

uint16_t oven_profile_end(const struct oven_profile_s *p)
{
  return (p == NULL || p->n == 0) ? 0 : p->pts[p->n - 1].t;
}

/* Convert a legacy 10 s table (ends at the first 0) into points, without
 * the collinear ones.  If more than maxpts remain, the points that move
 * the curve least are dropped and *lossy is set.  Returns the number of
 * points (0 for an empty or unwritten table).
 */

int oven_profile_from_legacy(const uint16_t *table, int ntable,
                             struct oven_point_s *pts, int maxpts,
                             bool *lossy)
{
  struct oven_point_s tmp[OVEN_LEGACY_NTEMPS];
  int n = 0;

  *lossy = false;
  if (ntable > OVEN_LEGACY_NTEMPS)
    {
      ntable = OVEN_LEGACY_NTEMPS;
    }

  for (int i = 0; i < ntable; i++)
    {
      uint16_t c = table[i];

      if (c == 0 || c > 300)
        {
          break;
        }

      /* Drop the previous point if it is on the line from the one
       * before it to this one.
       */

      if (n >= 2 &&
          (c - tmp[n - 1].c) * (tmp[n - 1].t - tmp[n - 2].t) ==
          (tmp[n - 1].c - tmp[n - 2].c) * (i * 10 - tmp[n - 1].t))
        {
          n--;
        }

      tmp[n].t = (uint16_t)(i * 10);
      tmp[n].c = (int16_t)c;
      n++;
    }

  /* Too many: drop the interior point closest to the line through its
   * neighbours, until they fit.
   */

  while (n > maxpts && n > 2)
    {
      int best = 1;
      int32_t besterr = INT32_MAX;

      for (int j = 1; j < n - 1; j++)
        {
          int32_t dt = tmp[j + 1].t - tmp[j - 1].t;
          int32_t line = tmp[j - 1].c * dt +
                         (tmp[j + 1].c - tmp[j - 1].c) *
                         (tmp[j].t - tmp[j - 1].t);
          int32_t err = abs(tmp[j].c * dt - line);

          if (err < besterr)
            {
              besterr = err;
              best = j;
            }
        }

      memmove(&tmp[best], &tmp[best + 1], (n - best - 1) * sizeof(tmp[0]));
      n--;
      *lossy = true;
    }

  memcpy(pts, tmp, n * sizeof(tmp[0]));
  return n;
}

/* Can these points be run and stored?  Returns 0 or -EINVAL. */

int oven_profile_check(const struct oven_point_s *pts, int n, int maxc)
{
  if (n < 2 || n > OVEN_PROFILE_MAXPTS)
    {
      return -EINVAL;
    }

  for (int i = 0; i < n; i++)
    {
      int prev = i > 0 ? pts[i - 1].t : 0;

      if (pts[i].c < 0 || pts[i].c > maxc ||
          pts[i].t > OVEN_PROFILE_TMAX ||
          pts[i].t % PACK_TSTEP != 0 ||
          (i > 0 && pts[i].t <= prev) ||
          pts[i].t - prev > PACK_DTMAX)
        {
          return -EINVAL;
        }
    }

  return 0;
}

int oven_profile_pack(const struct oven_point_s *pts, int n,
                      uint8_t *buf, size_t len)
{
  uint16_t prev = 0;
  uint16_t crc;

  if (n < 0 || n > OVEN_PROFILE_MAXPTS || len < PACK_HDR + 2u * n)
    {
      return -EINVAL;
    }

  memset(buf, 0xff, len);
  buf[0] = (uint8_t)n;
  buf[1] = PACK_VERSION;

  for (int i = 0; i < n; i++)
    {
      uint16_t dt = pts[i].t - prev;
      uint16_t w;

      if (pts[i].t < prev || dt % PACK_TSTEP != 0 || dt > PACK_DTMAX ||
          pts[i].c < 0 || pts[i].c > PACK_CMAX)
        {
          return -EINVAL;
        }

      w = (uint16_t)((dt / PACK_TSTEP) << 9 | pts[i].c);
      buf[PACK_HDR + 2 * i] = (uint8_t)w;
      buf[PACK_HDR + 2 * i + 1] = (uint8_t)(w >> 8);
      prev = pts[i].t;
    }

  crc = oven_crc16(buf, 2, 0xffff);
  crc = oven_crc16(buf + PACK_HDR, 2u * n, crc);
  buf[2] = (uint8_t)crc;
  buf[3] = (uint8_t)(crc >> 8);
  return 0;
}

/* Returns the number of points, or -EINVAL if the data is not a valid
 * profile (never written, corrupt or from a newer firmware).
 */

int oven_profile_unpack(const uint8_t *buf, size_t len,
                        struct oven_point_s *pts, int maxpts)
{
  int n = buf[0];
  uint16_t prev = 0;
  uint16_t crc;

  if (buf[1] != PACK_VERSION || n > maxpts || len < PACK_HDR + 2u * n)
    {
      return -EINVAL;
    }

  crc = oven_crc16(buf, 2, 0xffff);
  crc = oven_crc16(buf + PACK_HDR, 2u * n, crc);
  if (buf[2] != (uint8_t)crc || buf[3] != (uint8_t)(crc >> 8))
    {
      return -EINVAL;
    }

  for (int i = 0; i < n; i++)
    {
      uint16_t w = buf[PACK_HDR + 2 * i] | buf[PACK_HDR + 2 * i + 1] << 8;

      prev = (uint16_t)(prev + (w >> 9) * PACK_TSTEP);
      pts[i].t = prev;
      pts[i].c = (int16_t)(w & 0x1ff);
    }

  return n;
}

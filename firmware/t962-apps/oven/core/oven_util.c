/****************************************************************************
 * t962-apps/oven/core/oven_util.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * CRC, fixed-point formatting and parsing (the oven has no FPU and the
 * firmware is built without floating point printf), console output.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdarg.h>
#include <stdio.h>

#include "oven.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int64_t pow10i(int n)
{
  int64_t v = 1;

  while (n-- > 0)
    {
      v *= 10;
    }

  return v;
}

/* Divide rounding half away from zero */

static int64_t div_round(int64_t num, int64_t den)
{
  if ((num < 0) != (den < 0))
    {
      return (num - den / 2) / den;
    }

  return (num + den / 2) / den;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* CRC-16/CCITT (polynomial 0x1021), bitwise: small and fast enough for
 * a few dozen bytes.
 */

uint16_t oven_crc16(const void *buf, size_t len, uint16_t crc)
{
  const uint8_t *p = buf;

  while (len-- > 0)
    {
      crc ^= (uint16_t)*p++ << 8;
      for (int i = 0; i < 8; i++)
        {
          crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021)
                               : (uint16_t)(crc << 1);
        }
    }

  return crc;
}

/* Print value / den with dec decimals, rounded */

int oven_fmt_fixed(char *buf, size_t len, int32_t value, uint16_t den,
                   uint8_t dec)
{
  int64_t scale = pow10i(dec);
  int64_t v = div_round((int64_t)value * scale, den);
  const char *sign = "";

  if (v < 0)
    {
      sign = "-";
      v = -v;
    }

  if (dec == 0)
    {
      return snprintf(buf, len, "%s%ld", sign, (long)v);
    }

  return snprintf(buf, len, "%s%ld.%0*ld", sign, (long)(v / scale),
                  (int)dec, (long)(v % scale));
}

/* A temperature in t16 with one decimal */

int oven_fmt_t16(char *buf, size_t len, int32_t t16)
{
  if (t16 == T962_TEMP_INVALID)
    {
      return snprintf(buf, len, "---");
    }

  return oven_fmt_fixed(buf, len, t16, 16, 1);
}

/* Parse "[-+]digits[.digits]" into round(value * den).  Returns 0, or
 * -1 if there are no digits.
 */

int oven_parse_fixed(const char *str, uint16_t den, int32_t *value,
                     const char **end)
{
  const char *p = str;
  bool neg = false;
  bool digits = false;
  int64_t num = 0;
  int frac = 0;

  while (*p == ' ' || *p == '\t')
    {
      p++;
    }

  if (*p == '-' || *p == '+')
    {
      neg = *p++ == '-';
    }

  while (*p >= '0' && *p <= '9')
    {
      if (num < 100000000)
        {
          num = num * 10 + (*p - '0');
        }

      p++;
      digits = true;
    }

  if (*p == '.')
    {
      p++;
      while (*p >= '0' && *p <= '9')
        {
          if (frac < 6)
            {
              num = num * 10 + (*p - '0');
              frac++;
            }

          p++;
          digits = true;
        }
    }

  if (end != NULL)
    {
      *end = p;
    }

  if (!digits)
    {
      return -1;
    }

  num = div_round(num * den, pow10i(frac));
  if (num > INT32_MAX)
    {
      num = INT32_MAX;
    }

  *value = (int32_t)(neg ? -num : num);
  return 0;
}

void oven_printf(struct oven_s *o, const char *fmt, ...)
{
  char buf[120];
  va_list ap;
  int n;

  if (o->hal == NULL || o->hal->console == NULL)
    {
      return;
    }

  va_start(ap, fmt);
  n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  if (n > 0)
    {
      if ((size_t)n >= sizeof(buf))
        {
          n = sizeof(buf) - 1;
        }

      o->hal->console(o->hal->ctx, buf, n);
    }
}

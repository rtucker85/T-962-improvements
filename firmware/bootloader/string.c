/****************************************************************************
 * bootloader/string.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The string functions the boot loader (and GCC) use, as there is no C
 * library.  Built with -fno-tree-loop-distribute-patterns, so GCC does not
 * turn these loops back into calls to themselves.
 *
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dst, const void *src, size_t n)
{
  uint8_t *d = dst;
  const uint8_t *s = src;

  while (n-- > 0)
    {
      *d++ = *s++;
    }

  return dst;
}

void *memset(void *dst, int c, size_t n)
{
  uint8_t *d = dst;

  while (n-- > 0)
    {
      *d++ = (uint8_t)c;
    }

  return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
  const uint8_t *p = a;
  const uint8_t *q = b;

  for (; n > 0; n--, p++, q++)
    {
      if (*p != *q)
        {
          return *p - *q;
        }
    }

  return 0;
}

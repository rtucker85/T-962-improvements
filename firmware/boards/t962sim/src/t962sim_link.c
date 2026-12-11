/****************************************************************************
 * boards/t962sim/src/t962sim_link.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Line protocol to firmware/test's t962-nxsim over a simulated UART (a
 * host pseudo terminal).  Every request carries the NuttX time, so the
 * simulator advances the oven model to it before answering.
 *
 ****************************************************************************/

#include <nuttx/config.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <nuttx/clock.h>
#include <nuttx/fs/fs.h>
#include <nuttx/mutex.h>
#include <nuttx/signal.h>

#include "t962sim.h"

#define T962SIM_LINE_MAX  2400            /* An LCD frame is "L " + 2048 hex */

static struct file g_link;
static bool g_link_open;
static mutex_t g_link_lock = NXMUTEX_INITIALIZER;
static char g_tx[T962SIM_LINE_MAX];
static char g_rx[T962SIM_LINE_MAX];
static size_t g_rxlen;

static uint32_t now_ms(void)
{
  return (uint32_t)TICK2MSEC(clock_systime_ticks());
}

static int link_write(FAR const char *buf, size_t len)
{
  uint32_t start = now_ms();

  while (len > 0)
    {
      ssize_t n = file_write(&g_link, buf, len);

      if (n > 0)
        {
          buf += n;
          len -= n;
        }
      else if (n == -EAGAIN || n == 0)
        {
          if (now_ms() - start > CONFIG_T962SIM_LINK_TIMEOUT_MS)
            {
              return -ETIMEDOUT;
            }

          nxsig_usleep(1000);
        }
      else
        {
          return (int)n;
        }
    }

  return OK;
}

/* Read up to the next newline into reply.  Lines that do not start with
 * '=' are not replies and are skipped.
 */

static int link_readline(FAR char *reply, size_t size)
{
  uint32_t start = now_ms();

  for (; ; )
    {
      FAR char *nl = memchr(g_rx, '\n', g_rxlen);
      ssize_t n;

      if (nl != NULL)
        {
          size_t len = nl - g_rx;
          bool ours = len > 0 && g_rx[0] == '=';

          if (ours && reply != NULL && size > 0)
            {
              size_t c = len - 1 < size - 1 ? len - 1 : size - 1;

              memcpy(reply, g_rx + 1, c);
              reply[c] = '\0';
            }

          g_rxlen -= len + 1;
          memmove(g_rx, nl + 1, g_rxlen);

          if (ours)
            {
              return OK;
            }

          continue;
        }

      if (g_rxlen == sizeof(g_rx))
        {
          g_rxlen = 0;              /* Garbage: drop it */
        }

      n = file_read(&g_link, g_rx + g_rxlen, sizeof(g_rx) - g_rxlen);
      if (n > 0)
        {
          g_rxlen += n;
        }
      else if (n == -EAGAIN || n == 0)
        {
          if (now_ms() - start > CONFIG_T962SIM_LINK_TIMEOUT_MS)
            {
              return -ETIMEDOUT;
            }

          nxsig_usleep(1000);
        }
      else
        {
          return (int)n;
        }
    }
}

int t962sim_link_initialize(void)
{
  int ret = file_open(&g_link, CONFIG_T962SIM_LINK, O_RDWR | O_NONBLOCK);

  if (ret < 0)
    {
      return ret;
    }

  g_link_open = true;
  return OK;
}

int t962sim_request(FAR char *reply, size_t size, FAR const char *fmt, ...)
{
  va_list ap;
  int len;
  int ret;

  if (!g_link_open)
    {
      return -ENODEV;
    }

  nxmutex_lock(&g_link_lock);

  len = snprintf(g_tx, sizeof(g_tx), "@%lu ", (unsigned long)now_ms());
  va_start(ap, fmt);
  len += vsnprintf(g_tx + len, sizeof(g_tx) - len - 1, fmt, ap);
  va_end(ap);

  if (len >= (int)sizeof(g_tx) - 1)
    {
      nxmutex_unlock(&g_link_lock);
      return -E2BIG;
    }

  g_tx[len++] = '\n';
  ret = link_write(g_tx, len);
  if (ret >= 0)
    {
      ret = link_readline(reply, size);
    }

  nxmutex_unlock(&g_link_lock);
  return ret;
}

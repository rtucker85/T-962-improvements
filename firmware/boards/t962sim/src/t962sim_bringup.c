/****************************************************************************
 * boards/t962sim/src/t962sim_bringup.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <nuttx/board.h>

#include "t962sim.h"

bool g_t962sim_reset_by_wdt;

void board_late_initialize(void)
{
  char reply[32];
  int ret = t962sim_link_initialize();

  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: no simulator link on %s: %d\n",
             CONFIG_T962SIM_LINK, ret);
      return;
    }

  /* Tell the simulator we are up (and wait until it is listening) */

  ret = t962sim_request(reply, sizeof(reply), "H");
  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: simulator not answering: %d\n", ret);
    }
  else
    {
      g_t962sim_reset_by_wdt = strstr(reply, "watchdog") != NULL;
    }

  ret = t962sim_devices_initialize();
  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: devices: %d\n", ret);
    }
}

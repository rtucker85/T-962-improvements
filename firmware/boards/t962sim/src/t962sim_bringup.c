/****************************************************************************
 * boards/t962sim/src/t962sim_bringup.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdio.h>
#include <syslog.h>

#include <nuttx/board.h>

#include "t962sim.h"

void board_late_initialize(void)
{
  int ret = t962sim_link_initialize();

  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: no simulator link on %s: %d\n",
             CONFIG_T962SIM_LINK, ret);
      return;
    }

  /* Tell the simulator we are up (and wait until it is listening) */

  ret = t962sim_request(NULL, 0, "H");
  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: simulator not answering: %d\n", ret);
    }

  ret = t962sim_devices_initialize();
  if (ret < 0)
    {
      syslog(LOG_ERR, "t962sim: devices: %d\n", ret);
    }
}

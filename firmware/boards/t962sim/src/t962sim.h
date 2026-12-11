/****************************************************************************
 * boards/t962sim/src/t962sim.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

#ifndef __BOARDS_T962SIM_SRC_T962SIM_H
#define __BOARDS_T962SIM_SRC_T962SIM_H

#include <nuttx/config.h>

#include <stddef.h>

/* Exit status of the process when the watchdog fires: the simulator
 * restarts it, as the reset would restart the real controller.
 */

#define T962SIM_EXIT_WATCHDOG  42

/* The link to the simulator (t962sim_link.c).  A request is one line,
 * "@<ms> <body>\n"; the reply is one line, without its newline.
 * Safe from any task, never from interrupt or timer context.
 */

int t962sim_link_initialize(void);
int t962sim_request(FAR char *reply, size_t size, FAR const char *fmt, ...)
    printf_like(3, 4);

/* Devices (t962sim_devices.c) */

int t962sim_devices_initialize(void);

/* True if the simulator says the last reset was the watchdog */

extern bool g_t962sim_reset_by_wdt;

#endif /* __BOARDS_T962SIM_SRC_T962SIM_H */

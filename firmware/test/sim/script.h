/****************************************************************************
 * test/sim/script.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Scenario scripts: drive the simulator and check what it does.  One
 * command per line, # starts a comment.
 *
 *   Setup (before anything runs)
 *     sensor analog|max31850|max31855 [ntc]
 *     eeprom blank|legacy|keep
 *     ds18b20 on|off           analog cold junction sensor fitted
 *     tc3 pcb|tray             where TC3 sits
 *     ambient <C>
 *     heater <W>
 *     preheat <C>              start with the whole oven at this temperature
 *     param <name> <value>     a thermal model parameter (plant.h)
 *
 *   Running
 *     wait <s>                 run for s seconds
 *     until <s>                run until simulated time s
 *     waitfor <check> <s>      run until check passes, fail after s seconds
 *     cli <command line>       type a command on the serial port
 *     press <F1..F4|S> [<s>]   press a key (held s seconds, default 0.2)
 *     inject <what> <state>    tc1..tc4 ok|open|short|loose|comm|stuck
 *                              heater ok|stuck|dead     fan ok|dead
 *                              door open|closed         read ok|fail
 *                              control ok|hang          supervisor ok|hang
 *     reset                    reset the controller (as after power up)
 *     stats reset              restart the run statistics
 *     mark                     forget the console output so far
 *     lcd [file.pbm]           print the LCD as text, or save it
 *     echo <text>
 *
 *   Checks (count a failure, carry on)
 *     expect mode <MODE>       STANDBY REFLOW BAKE BAKE-PREHEAT MANUAL FAULT
 *     expect fault <NAME>      latched, spaces as _: NO_RISE, TC_FAULT ...
 *     expect nofault
 *     expect console <text>    printed since the last mark
 *     expect <value> <op> <n>  op: < <= > >= == !=, value:
 *       temp setpoint heat fan pcb (C or %), maxerr (|error| while
 *       the setpoint is not falling, after 30 s), coolerr (|error| while
 *       it falls), overshoot peak pcbpeak tal energy (run statistics),
 *       wdt (watchdog resets), buzzer (0/1),
 *       profile (selected), setting<id>
 *
 ****************************************************************************/

#ifndef __TEST_SIM_SCRIPT_H
#define __TEST_SIM_SCRIPT_H

#include <stdio.h>

#include "sim.h"

struct script_s
{
  struct sim_s *sim;
  const char *name;
  int line;
  int failures;
  int checks;
  bool started;                     /* Something ran: setup is over */
  bool verbose;
  char *console;                    /* Captured output since "mark" */
  size_t nconsole;
  size_t szconsole;
};

void script_init(struct script_s *sc, struct sim_s *sim, const char *name);
void script_free(struct script_s *sc);

/* Feed console output into the capture buffer */

void script_console(struct script_s *sc, const char *s, size_t n);

/* Run one line.  Returns -1 on a syntax error (counted as a failure). */

int  script_line(struct script_s *sc, const char *line);
int  script_file(struct script_s *sc, FILE *f);

/* Draw the LCD with text characters */

void script_lcd_print(const struct oven_ui_s *ui, FILE *out);
int  script_lcd_pbm(const struct oven_ui_s *ui, const char *path);

#endif /* __TEST_SIM_SCRIPT_H */

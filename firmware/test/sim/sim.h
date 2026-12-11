/****************************************************************************
 * test/sim/sim.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The oven firmware core running against the thermal model, in simulated
 * time.  Used by the SDL HMI simulator, the headless runner and the tests.
 *
 ****************************************************************************/

#ifndef __TEST_SIM_SIM_H
#define __TEST_SIM_SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oven.h"
#include "plant.h"

#define SIM_STEP_MS     10          /* Plant integration step */
#define SIM_UI_MS       50          /* UI and key polling period */
#define SIM_WDT_MS      2000        /* Watchdog timeout (as configured) */
#define SIM_HIST        65536       /* Samples kept (4.5 h at 4 Hz) */

struct sim_sample_s
{
  float   t;                        /* s */
  float   tc[T962_NTC];             /* C, NAN if not usable */
  float   pv;                       /* Control temperature */
  float   sp;                       /* Setpoint, NAN if none */
  float   pcb;                      /* Model PCB node */
  uint8_t heat;                     /* % */
  uint8_t fan;
  uint8_t mode;
};

struct sim_stats_s
{
  double maxerr;                    /* Max |pv - sp|, setpoint not falling */
  double coolerr;                   /* Max |pv - sp|, setpoint falling */
  double last_sp;
  double overshoot;                 /* Max pv - sp in REFLOW */
  double peak;                      /* Max control temperature */
  double pcbpeak;
  double tal;                       /* s with the PCB above liquidus */
  double liquidus;                  /* C, default 217 */
  double energy_wh;
};

struct sim_s
{
  struct plant_s plant;
  struct oven_limits_s lim;
  struct oven_s oven;
  struct oven_ui_s ui;
  uint8_t lcd[OVEN_LCD_SIZE];
  struct oven_hal_s hal;

  uint8_t  eeprom[OVEN_NV_SIZE];
  const char *eeprom_path;          /* NULL: not saved */

  uint32_t now_ms;
  uint32_t next_tick;
  uint32_t next_ui;
  uint8_t  keys;                    /* Keys held */
  bool     buzzer;
  bool     sysfan;
  bool     lcd_changed;

  /* Watchdog and stalls */

  uint32_t wdt_fed_ms;
  uint32_t wdt_resets;
  bool     control_hang;            /* Skip the control step */
  bool     supervisor_hang;         /* Skip the supervisor (and feeding) */

  /* Console sink */

  void   (*console)(void *ctx, const char *s, size_t n);
  void    *console_ctx;

  /* History and statistics */

  struct sim_sample_s *hist;
  uint32_t nhist;                   /* Total recorded (index % SIM_HIST) */
  struct sim_stats_s stats;
};

void sim_init(struct sim_s *s, uint8_t source, uint8_t ntc,
              const char *eeprom_path);
void sim_free(struct sim_s *s);

/* Restart the controller as after a reset: outputs off, settings
 * reloaded from the EEPROM.  The oven keeps its temperature.
 */

void sim_reset_controller(struct sim_s *s);

/* Advance simulated time */

void sim_run(struct sim_s *s, uint32_t ms);

void sim_cli(struct sim_s *s, const char *line);
void sim_stats_reset(struct sim_s *s);

const struct sim_sample_s *sim_sample(const struct sim_s *s, uint32_t i);

/* EEPROM images for tests */

void sim_eeprom_blank(struct sim_s *s);
void sim_eeprom_legacy(struct sim_s *s);

#endif /* __TEST_SIM_SIM_H */

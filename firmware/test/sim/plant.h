/****************************************************************************
 * test/sim/plant.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A thermal model of the T-962 and its temperature sensors, for the
 * simulator and the closed-loop tests.
 *
 *   node 0  heater elements (IR tubes and reflectors), fast
 *   node 1  chamber, tray and air, where the thermocouples are
 *   node 2  a PCB on the tray, slower (shown, and TC3 if fitted there)
 *
 *   heater power -> node 0 -> node 1 -> ambient (+ fan, + open door)
 *                                    -> node 2
 *
 * The parameters are estimates, not measurements: about 2 C/s at full
 * power from cold, under 1 C/s near 230 C, about 320 C at 100 % steady
 * state, 1-2 C/s cooling with the fan.  Fit them to logs from the oven
 * (script command "param") before trusting absolute numbers.
 *
 ****************************************************************************/

#ifndef __TEST_SIM_PLANT_H
#define __TEST_SIM_PLANT_H

#include <stdbool.h>
#include <stdint.h>

#include <arch/board/t962_io.h>

/* Thermocouple faults that can be injected */

enum plant_tcfault_e
{
  TCF_NONE = 0,
  TCF_OPEN,          /* Wire broken */
  TCF_SHORT,         /* Shorted to GND (MAX318xx reports it) */
  TCF_LOOSE,         /* Fell off: drifts to ambient */
  TCF_COMM,          /* Bus errors on some reads */
  TCF_STUCK          /* Reading frozen (stale value, no fault flag) */
};

struct plant_params_s
{
  double p_heater;   /* W at 100 % */
  double c[3];       /* J/K */
  double g01;        /* W/K element -> chamber */
  double g12;        /* W/K chamber -> PCB */
  double g02;        /* W/K element -> PCB (radiation) */
  double g0a;        /* W/K element -> ambient */
  double g1a;        /* W/K chamber -> ambient */
  double g_fan;      /* W/K chamber -> ambient extra at 100 % fan */
  double g_door;     /* W/K extra with the drawer open */
  double ambient;    /* C */
  double tc_lag;     /* s, thermocouple bead */
  double cj_rise;    /* Controller board warming, C per C of oven */
};

struct plant_s
{
  struct plant_params_s p;

  /* Hardware fitted */

  uint8_t source;    /* T962_TC_ANALOG, _MAX31850 or _MAX31855 */
  uint8_t ntc;       /* Thermocouples fitted, 1..4 */
  bool    ds18b20;   /* Analog: cold junction sensor fitted */
  bool    tc3_pcb;   /* TC3 taped to the PCB instead of the tray */
  double  ir_tc[T962_NTC];    /* Per-TC exposure to the elements */
  double  gain_err[T962_NTC]; /* Analog amplifier gain error */

  /* State */

  double  t[3];      /* Node temperatures, C */
  double  tc[T962_NTC];       /* Thermocouple bead temperatures */
  double  heat;      /* 0..1, as commanded */
  double  fan;       /* 0..1 */
  bool    door;
  uint8_t seq;
  uint32_t rng;
  double  energy;    /* J into the heater, for the stats */

  /* Faults */

  uint8_t tcfault[T962_NTC];  /* enum plant_tcfault_e */
  bool    heater_stuck;       /* SSR shorted: always full power */
  bool    heater_dead;        /* Open element or SSR */
  bool    fan_dead;
  bool    read_fail;          /* /dev/temp read returns an error */
  struct t962_tc_s frozen[T962_NTC];
};

void plant_init(struct plant_s *pl, uint8_t source, uint8_t ntc);
void plant_reset_temps(struct plant_s *pl, double c);

/* Advance by dt seconds with the current heat and fan */

void plant_step(struct plant_s *pl, double dt);

/* What /dev/temp would return now.  Returns 0 or -EIO. */

int  plant_read(struct plant_s *pl, struct t962_temp_s *out);

double plant_cj(const struct plant_s *pl);

/* Set a parameter by name (p_heater, c0, c1, c2, g01, g12, g02, g0a,
 * g1a, g_fan, g_door, ambient, tc_lag, cj_rise).  Returns 0 or -1.
 */

int  plant_param(struct plant_s *pl, const char *name, double v);
const char *plant_source_name(uint8_t source);
const char *plant_tcfault_name(uint8_t f);

#endif /* __TEST_SIM_PLANT_H */

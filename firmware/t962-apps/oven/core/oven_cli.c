/****************************************************************************
 * t962-apps/oven/core/oven_cli.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Serial command line and run log.
 *
 * The legacy firmware's commands and messages are kept, so
 * legacy/serial-control.py keeps working: it parses "Starting reflow with
 * profile: ", "Selected profile N: " and the comma separated log lines
 *
 *   Time, Temp0, Temp1, Temp2, Temp3, Set, Actual, Heat, Fan, ColdJ, Mode
 *
 * with Heat and Fan on the legacy 0..255 scale and Mode STANDBY, REFLOW,
 * BAKE or BAKE-PREHEAT (plus MANUAL and FAULT here).
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#ifndef OVEN_VERSION
#  define OVEN_VERSION "dev"
#endif

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char *const g_help[] =
{
  "Commands:",
  " about                   Version, sensors and faults",
  " bake <setpoint> [<s>]   Bake at setpoint (C), for <s> seconds after",
  "                         reaching it",
  " dump profile <n>        Show the points of a profile",
  " fault [clear]           Show or clear the latched faults",
  " help                    This text",
  " list profiles           List the reflow profiles",
  " list settings           List the settings",
  " manual <heat%> <fan%>   Fixed outputs (heater capped, time limited)",
  " pid <kp> <ki> <kd>      Set the PID gains (settings 10-12)",
  " profile set <1|2> <t:C> ...  Store a custom profile (t in s, steps of 5)",
  " profile clear <1|2>     Empty a custom profile",
  " quiet                   Toggle logging while idle",
  " reflow                  Run the selected profile",
  " select profile <n>      Select a profile",
  " setting <id> <value>    Change a setting",
  " stop                    End reflow, bake or manual",
  " values                  Show the measured values",
  " status                  One-line state for scripts",
  " update                  Start the boot loader to load new firmware",
  " bootloader [update]     Check or install the built-in boot loader",
  " eeprom dump             The EEPROM, as lines that restore it",
  NULL
};

static const char *const g_source[] =
{
  "none", "analog", "MAX31850", "MAX31855"
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static char *skip(char *p)
{
  while (*p == ' ' || *p == '\t')
    {
      p++;
    }

  return p;
}

/* Next word, NUL terminated in place */

static char *word(char **pp)
{
  char *p = skip(*pp);
  char *w = p;

  while (*p != '\0' && *p != ' ' && *p != '\t')
    {
      p++;
    }

  if (*p != '\0')
    {
      *p++ = '\0';
    }

  *pp = p;
  return w;
}

static bool number(char **pp, long *v)
{
  char *w = word(pp);
  char *end;

  if (*w == '\0')
    {
      return false;
    }

  *v = strtol(w, &end, 10);
  return *end == '\0';
}

static void error(struct oven_s *o, int ret)
{
  const char *msg;

  switch (ret)
    {
      case -EBUSY:
        msg = "Not now: the oven is busy (stop first)";
        break;

      case -EPERM:
        msg = "Not now: there is a fault (fault clear)";
        break;

      case -ENODEV:
        msg = "No thermocouple reading";
        break;

      case -ERANGE:
        msg = "Out of range";
        break;

      default:
        msg = "Invalid";
        break;
    }

  oven_printf(o, "%s\n", msg);
}

static void print_setting(struct oven_s *o, int id)
{
  char val[16];

  oven_setting_format(&o->set, id, val, sizeof(val));
  oven_printf(o, "%d: %s %s\n", id, g_oven_setting_items[id].name, val);
}

static void print_faults(struct oven_s *o, const char *what, uint16_t f)
{
  oven_printf(o, "%s:", what);
  if (f == 0)
    {
      oven_printf(o, " none");
    }

  for (int i = 0; i < OVEN_F_COUNT; i++)
    {
      if (f & (1 << i))
        {
          oven_printf(o, " %s", oven_fault_name(i));
        }
    }

  oven_printf(o, "\n");
}

static void cmd_values(struct oven_s *o)
{
  const struct oven_temps_s *t = &o->temps;
  char buf[12];
  char raw[12];

  oven_printf(o, "Actual measured values:\n");
  for (int i = 0; i < T962_NTC; i++)
    {
      if ((t->present & (1 << i)) == 0)
        {
          continue;
        }

      oven_fmt_t16(buf, sizeof(buf), t->tc[i]);
      oven_fmt_t16(raw, sizeof(raw), t->hot[i]);
      oven_printf(o, "  TC%d: %6sdegC  %s%s%s%s%s%s\n", i + 1,
                  (t->ok & (1 << i)) ? buf : "fault",
                  g_source[t->source[i] & 3],
                  (t->selected & (1 << i)) ? ", control" : "",
                  (t->fault[i] & T962_TC_OPEN) ? ", open" : "",
                  t->source[i] == T962_TC_ANALOG ? " (raw " : "",
                  t->source[i] == T962_TC_ANALOG ? raw : "",
                  t->source[i] == T962_TC_ANALOG ? ")" : "");
    }

  oven_fmt_t16(buf, sizeof(buf), t->cj);
  if (t->cj_held)
    {
      oven_printf(o, "  Cold junction: %sdegC (held: DS18B20 failed "
                     "%lu reads)\n", buf,
                  (unsigned long)o->safety.cj_bad);
    }
  else
    {
      oven_printf(o, "  Cold junction: %sdegC%s\n", buf,
                  t->cj_assumed ? " (analog TCs assume 25)" : "");
    }
  oven_fmt_t16(buf, sizeof(buf), t->control);
  oven_printf(o, "  Control: %sdegC  heater %u%%  fan %u%%\n", buf,
              o->safety.heat / 10, o->safety.fan / 10);
}

static int hexval(char c)
{
  return c >= '0' && c <= '9' ? c - '0' :
         c >= 'a' && c <= 'f' ? c - 'a' + 10 :
         c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* eeprom dump | eeprom write <offset, hex> <bytes, hex> */

static void cmd_eeprom(struct oven_s *o, char *args)
{
  char *sub = word(&args);
  uint8_t buf[32];
  size_t n = 0;
  char *end;
  unsigned long off;

  if (strcmp(sub, "dump") == 0)
    {
      oven_nv_dump(o);
      return;
    }

  if (strcmp(sub, "write") != 0)
    {
      oven_printf(o, "eeprom dump | eeprom write <offset> <hex bytes>\n");
      return;
    }

  if (o->ctl.mode != OVEN_IDLE)
    {
      oven_printf(o, "Only in standby\n");
      return;
    }

  off = strtoul(word(&args), &end, 16);
  while (*args == ' ')
    {
      args++;
    }

  while (n < sizeof(buf) && hexval(args[0]) >= 0 && hexval(args[1]) >= 0)
    {
      buf[n++] = (uint8_t)(hexval(args[0]) << 4 | hexval(args[1]));
      args += 2;
    }

  if (*end != '\0' || n == 0 || (*args != '\0' && *args != '\n' &&
                                 *args != '\r' && *args != ' ') ||
      oven_nv_write_raw(o, (uint8_t)off, buf, n) < 0)
    {
      oven_printf(o, "EEPROM write failed\n");
      return;
    }

  oven_printf(o, "Wrote %u bytes at %02lx.  Settings are not saved until "
                 "the oven restarts.\n", (unsigned)n, off);
}

/* One line for scripts: status mode=REFLOW faults=NONE temp=123.4 ... */

static void cmd_status(struct oven_s *o)
{
  char pv[12];
  char sp[12];
  char f[96];
  size_t n = 0;

  f[0] = '\0';
  for (int i = 0; i < OVEN_F_COUNT; i++)
    {
      if ((o->safety.faults & (1u << i)) != 0)
        {
          n += (size_t)snprintf(f + n, n < sizeof(f) ? sizeof(f) - n : 0,
                                "%s%s", n ? "," : "", oven_fault_name(i));
        }
    }

  for (char *c = f; *c; c++)
    {
      *c = *c == ' ' ? '_' : *c;
    }

  oven_fmt_t16(pv, sizeof(pv), o->temps.control);
  oven_fmt_t16(sp, sizeof(sp), o->ctl.setpoint);
  oven_printf(o, "status mode=%s faults=%s temp=%s set=%s heat=%u fan=%u "
                 "run=%lu profile=%u reset=%s\n",
              oven_mode_name(o), n ? f : "NONE", pv, sp,
              o->safety.heat / 10, o->safety.fan / 10,
              (unsigned long)(o->ctl.run_ms / 1000), o->set.profile,
              o->reset_wdt ? "watchdog" : "normal");
}

static void cmd_about(struct oven_s *o)
{
  oven_printf(o, "T-962 reflow oven controller %s\n", OVEN_VERSION);
  oven_printf(o, "NuttX firmware, https://github.com/UnifiedEngineering/"
                 "T-962-improvements\n");
  if (o->boot_version[0] != '\0')
    {
      oven_printf(o, "Boot loader %s\n", o->boot_version);
    }

  oven_printf(o, "Mode %s, profile %d: %s\n", oven_mode_name(o),
              o->set.profile, o->profiles[o->set.profile].name);
  oven_printf(o, "Limits: trip above %dC, setpoints up to %dC\n",
              o->lim.overtemp_c, oven_setpoint_max(o));
  cmd_values(o);
  print_faults(o, "Faults", o->safety.faults);
}

static void cmd_dump(struct oven_s *o, int n)
{
  const struct oven_profile_s *p;

  if (n < 0 || n >= o->nprofiles)
    {
      oven_printf(o, "No profile with id: %d\n", n);
      return;
    }

  p = &o->profiles[n];
  oven_printf(o, "Dumping profile %d: %s (%d points, %us, peak %dC)\n",
              n, p->name, p->n, oven_profile_end(p), oven_profile_peak(p));
  for (int i = 0; i < p->n; i++)
    {
      oven_printf(o, " %u:%d%s", p->pts[i].t, p->pts[i].c,
                  (i % 8 == 7 || i == p->n - 1) ? "\n" : "");
    }
}

/* profile set <1|2> t:C ...   /   profile clear <1|2> */

static void cmd_profile(struct oven_s *o, char *args)
{
  struct oven_point_s pts[OVEN_PROFILE_MAXPTS];
  char *sub = word(&args);
  long n;
  int npts = 0;

  if (!number(&args, &n) || n < 1 || n > OVEN_NCUSTOM)
    {
      oven_printf(o, "Custom profile number is 1 or 2\n");
      return;
    }

  if (o->ctl.mode == OVEN_REFLOW &&
      o->ctl.profile == g_oven_nbuiltin + n - 1)
    {
      error(o, -EBUSY);
      return;
    }

  if (strcmp(sub, "set") == 0)
    {
      for (char *w = word(&args); *w != '\0'; w = word(&args))
        {
          char *c = strchr(w, ':');

          if (c == NULL || npts >= OVEN_PROFILE_MAXPTS)
            {
              oven_printf(o, "Points are <seconds>:<C>, at most %d\n",
                          OVEN_PROFILE_MAXPTS);
              return;
            }

          pts[npts].t = (uint16_t)strtol(w, NULL, 10);
          pts[npts].c = (int16_t)strtol(c + 1, NULL, 10);
          npts++;
        }

      if (oven_profile_check(pts, npts, oven_setpoint_max(o)) < 0)
        {
          oven_printf(o, "Need 2-%d points, times rising in steps of 5 s "
                         "(at most 635 s apart), 0-%dC\n",
                      OVEN_PROFILE_MAXPTS, oven_setpoint_max(o));
          return;
        }
    }
  else if (strcmp(sub, "clear") != 0)
    {
      oven_printf(o, "profile set|clear <1|2> ...\n");
      return;
    }

  memcpy(o->custom[n - 1].pts, pts, npts * sizeof(pts[0]));
  o->profiles[g_oven_nbuiltin + n - 1].n = (uint8_t)npts;
  o->custom_dirty |= 1 << (n - 1);
  o->nv_dirty_ms = o->now_ms;
  oven_printf(o, "Custom profile %ld: %d points\n", n, npts);
}

static void put_temp(char *buf, size_t len, int16_t t16)
{
  oven_fmt_t16(buf, len, t16 == T962_TEMP_INVALID ? 0 : t16);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_cli_line(struct oven_s *o, char *line)
{
  char *args = line;
  char *cmd;
  long a;
  long b;
  int ret;

  /* Strip the line end */

  for (char *p = line; *p != '\0'; p++)
    {
      if (*p == '\r' || *p == '\n')
        {
          *p = '\0';
          break;
        }
    }

  cmd = word(&args);
  if (*cmd == '\0')
    {
      return;
    }

  if (strcmp(cmd, "about") == 0)
    {
      cmd_about(o);
    }
  else if (strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0)
    {
      for (int i = 0; g_help[i] != NULL; i++)
        {
          oven_printf(o, "%s\n", g_help[i]);
        }
    }
  else if (strcmp(cmd, "list") == 0)
    {
      char *what = word(&args);

      if (strcmp(what, "profiles") == 0)
        {
          oven_printf(o, "Reflow profiles available:\n");
          for (int i = 0; i < o->nprofiles; i++)
            {
              oven_printf(o, "%d: %s%s\n", i, o->profiles[i].name,
                          o->profiles[i].n < 2 ? " (empty)" : "");
            }
        }
      else if (strcmp(what, "settings") == 0)
        {
          oven_printf(o, "Current settings:\n");
          for (int i = 0; i < g_oven_nsetting_items; i++)
            {
              print_setting(o, i);
            }
        }
      else
        {
          oven_printf(o, "list profiles|settings\n");
        }
    }
  else if (strcmp(cmd, "select") == 0)
    {
      if (strcmp(word(&args), "profile") != 0 || !number(&args, &a) ||
          oven_select_profile(o, (int)a) < 0)
        {
          oven_printf(o, "select profile <0-%d>\n", o->nprofiles - 1);
          return;
        }

      oven_printf(o, "Selected profile %ld: %s\n", a, o->profiles[a].name);
    }
  else if (strcmp(cmd, "reflow") == 0)
    {
      ret = oven_reflow(o, -1);
      if (ret < 0)
        {
          error(o, ret);
          return;
        }

      oven_printf(o, "Starting reflow with profile: %s\n",
                  o->profiles[o->ctl.profile].name);
    }
  else if (strcmp(cmd, "bake") == 0)
    {
      if (!number(&args, &a))
        {
          oven_printf(o, "bake <setpoint> [<seconds>]\n");
          return;
        }

      if (!number(&args, &b))
        {
          b = 0;
        }

      ret = b < 0 ? -ERANGE : oven_bake(o, (int)a, (uint32_t)b);
      if (ret < 0)
        {
          if (ret == -ERANGE)
            {
              oven_printf(o, "Setpoint %d-%ddegC, time 0-%lus\n",
                          OVEN_SETPOINT_MIN, oven_setpoint_max(o),
                          (unsigned long)OVEN_BAKE_TIME_MAX);
            }
          else
            {
              error(o, ret);
            }

          return;
        }

      if (b > 0)
        {
          oven_printf(o, "Starting bake with setpoint %lddegC for %lds "
                         "after reaching setpoint\n", a, b);
        }
      else
        {
          oven_printf(o, "Starting bake with setpoint %lddegC\n", a);
        }
    }
  else if (strcmp(cmd, "stop") == 0)
    {
      oven_printf(o, "Stopping bake/reflow\n");
      oven_stop(o);
    }
  else if (strcmp(cmd, "manual") == 0)
    {
      if (!number(&args, &a) || !number(&args, &b))
        {
          oven_printf(o, "manual <heat 0-%d%%> <fan 0-100%%>\n",
                      o->lim.manual_heat_pct);
          return;
        }

      ret = oven_manual(o, (int)a, (int)b);
      if (ret < 0)
        {
          error(o, ret);
          return;
        }

      oven_printf(o, "Manual: heater %ld%% fan %ld%% (stops after %us)\n",
                  a, b, o->lim.manual_s);
    }
  else if (strcmp(cmd, "setting") == 0)
    {
      int32_t raw;

      if (!number(&args, &a) || oven_setting_parse((int)a, args, &raw) < 0)
        {
          oven_printf(o, "setting <id> <value>, see list settings\n");
          return;
        }

      ret = oven_setting_set(&o->set, (int)a, raw);
      if (ret < 0)
        {
          error(o, ret);
          return;
        }

      oven_mark_dirty(o);
      oven_printf(o, "Adjusted setting: ");
      print_setting(o, (int)a);
    }
  else if (strcmp(cmd, "pid") == 0)
    {
      static const int ids[3] =
      {
        10, 11, 12
      };

      struct oven_settings_s set = o->set;

      for (int i = 0; i < 3; i++)
        {
          int32_t raw;
          char *w = word(&args);

          if (oven_setting_parse(ids[i], w, &raw) < 0 ||
              oven_setting_set(&set, ids[i], raw) < 0)
            {
              oven_printf(o, "pid <kp> <ki> <kd>, see list settings\n");
              return;
            }
        }

      o->set = set;
      oven_mark_dirty(o);
      for (int i = 0; i < 3; i++)
        {
          print_setting(o, ids[i]);
        }
    }
  else if (strcmp(cmd, "dump") == 0)
    {
      if (strcmp(word(&args), "profile") != 0 || !number(&args, &a))
        {
          oven_printf(o, "dump profile <n>\n");
          return;
        }

      cmd_dump(o, (int)a);
    }
  else if (strcmp(cmd, "profile") == 0)
    {
      cmd_profile(o, args);
    }
  else if (strcmp(cmd, "fault") == 0)
    {
      char *w = word(&args);

      if (strcmp(w, "clear") == 0)
        {
          ret = oven_fault_clear(o);
          if (ret < 0)
            {
              print_faults(o, "Still present", o->safety.active);
              return;
            }

          oven_printf(o, "Faults cleared\n");
          return;
        }

      print_faults(o, "Faults", o->safety.faults);
      print_faults(o, "Present", o->safety.active);
    }
  else if (strcmp(cmd, "values") == 0)
    {
      cmd_values(o);
    }
  else if (strcmp(cmd, "status") == 0)
    {
      cmd_status(o);
    }
  else if (strcmp(cmd, "eeprom") == 0)
    {
      cmd_eeprom(o, args);
    }
  else if (strcmp(cmd, "quiet") == 0)
    {
      o->standby_log = !o->standby_log;
      oven_printf(o, "Toggled standby logging\n");
    }
  else
    {
      oven_printf(o, "Cannot understand command, ? for help\n");
    }
}

void oven_log_header(struct oven_s *o)
{
  oven_printf(o, "# Time,  Temp0, Temp1, Temp2, Temp3,  Set,Actual, "
                 "Heat, Fan,  ColdJ, Mode\n");
}

/* One log line per control step while running (or idle with logging) */

void oven_log_line(struct oven_s *o)
{
  const struct oven_temps_s *t = &o->temps;
  char tm[10];
  char tc[T962_NTC][10];
  char act[10];
  char cj[10];
  int sp;

  if (o->ctl.mode == OVEN_IDLE && !o->standby_log)
    {
      return;
    }

  oven_fmt_fixed(tm, sizeof(tm),
                 (int32_t)(o->ctl.mode == OVEN_IDLE ?
                           o->now_ms - o->ctl.start_ms : o->ctl.run_ms),
                 1000, 1);
  for (int i = 0; i < T962_NTC; i++)
    {
      put_temp(tc[i], sizeof(tc[i]),
               (t->ok & (1 << i)) ? t->tc[i] : T962_TEMP_INVALID);
    }

  put_temp(act, sizeof(act), t->control);
  put_temp(cj, sizeof(cj), t->cj);
  sp = o->ctl.setpoint == T962_TEMP_INVALID ? 0 : o->ctl.setpoint / 16;

  oven_printf(o, "%6s,  %5s, %5s, %5s, %5s,  %3d, %5s,  %3u, %3u,  %5s, %s\n",
              tm, tc[0], tc[1], tc[2], tc[3], sp, act,
              (o->safety.heat * 255u + 500) / 1000,
              (o->safety.fan * 255u + 500) / 1000, cj, oven_mode_name(o));
}

void oven_report_events(struct oven_s *o, uint32_t ev)
{
  if (ev & OVEN_EV_FAULT)
    {
      print_faults(o, "FAULT, heater off", o->safety.faults);
    }

  if (ev & OVEN_EV_TIMEOUT)
    {
      oven_printf(o, "Manual mode time limit reached\n");
    }

  if (ev & OVEN_EV_KEYSTOP)
    {
      oven_printf(o, "Stopped by keypress\n");
    }

  if (ev & OVEN_EV_DONE)
    {
      oven_printf(o, "Done\n");
    }

  if ((ev & OVEN_EV_MODE) &&
      (o->ctl.mode != OVEN_IDLE || o->standby_log))
    {
      oven_log_header(o);
    }
}

/****************************************************************************
 * test/sim/script.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 ****************************************************************************/

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "script.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#define MAXTOK 32

static int split(char *line, char **tok)
{
  int n = 0;
  char *p = line;

  while (*p != '\0' && n < MAXTOK)
    {
      while (isspace((unsigned char)*p))
        {
          p++;
        }

      if (*p == '\0' || *p == '#')
        {
          break;
        }

      tok[n++] = p;
      while (*p != '\0' && !isspace((unsigned char)*p))
        {
          p++;
        }

      if (*p != '\0')
        {
          *p++ = '\0';
        }
    }

  return n;
}

static void fail(struct script_s *sc, const char *fmt, const char *a,
                 const char *b)
{
  fprintf(stderr, "%s:%d: FAIL at t=%.2fs: ", sc->name, sc->line,
          sc->sim->now_ms / 1000.0);
  fprintf(stderr, fmt, a, b);
  fprintf(stderr, "\n");
  sc->failures++;
}

static double c16(int16_t t)
{
  return t == T962_TEMP_INVALID ? NAN : t / 16.0;
}

static bool value(struct script_s *sc, const char *name, double *v)
{
  struct sim_s *s = sc->sim;
  struct oven_s *o = &s->oven;

  if (strcmp(name, "temp") == 0)
    {
      *v = c16(o->temps.control);
    }
  else if (strcmp(name, "setpoint") == 0)
    {
      *v = c16(o->ctl.setpoint);
    }
  else if (strcmp(name, "heat") == 0)
    {
      *v = o->safety.heat / 10.0;
    }
  else if (strcmp(name, "fan") == 0)
    {
      *v = o->safety.fan / 10.0;
    }
  else if (strcmp(name, "pcb") == 0)
    {
      *v = s->plant.t[2];
    }
  else if (strcmp(name, "maxerr") == 0)
    {
      *v = s->stats.maxerr;
    }
  else if (strcmp(name, "coolerr") == 0)
    {
      *v = s->stats.coolerr;
    }
  else if (strcmp(name, "overshoot") == 0)
    {
      *v = s->stats.overshoot;
    }
  else if (strcmp(name, "peak") == 0)
    {
      *v = s->stats.peak;
    }
  else if (strcmp(name, "pcbpeak") == 0)
    {
      *v = s->stats.pcbpeak;
    }
  else if (strcmp(name, "tal") == 0)
    {
      *v = s->stats.tal;
    }
  else if (strcmp(name, "energy") == 0)
    {
      *v = s->stats.energy_wh;
    }
  else if (strcmp(name, "buzzer") == 0)
    {
      *v = s->buzzer;
    }
  else if (strcmp(name, "wdt") == 0)
    {
      *v = s->wdt_resets;
    }
  else if (strcmp(name, "profile") == 0)
    {
      *v = o->set.profile;
    }
  else if (strncmp(name, "setting", 7) == 0 && isdigit((unsigned char)name[7]))
    {
      int id = atoi(name + 7);

      if (id >= g_oven_nsetting_items)
        {
          return false;
        }

      *v = (double)oven_setting_get(&o->set, id) /
           g_oven_setting_items[id].den;
    }
  else
    {
      return false;
    }

  return true;
}

static bool compare(double a, const char *op, double b, bool *ok)
{
  if (strcmp(op, "<") == 0)
    {
      *ok = a < b;
    }
  else if (strcmp(op, "<=") == 0)
    {
      *ok = a <= b;
    }
  else if (strcmp(op, ">") == 0)
    {
      *ok = a > b;
    }
  else if (strcmp(op, ">=") == 0)
    {
      *ok = a >= b;
    }
  else if (strcmp(op, "==") == 0)
    {
      *ok = fabs(a - b) < 1e-6;
    }
  else if (strcmp(op, "!=") == 0)
    {
      *ok = fabs(a - b) >= 1e-6;
    }
  else
    {
      return false;
    }

  return true;
}

static int fault_bit(const char *name)
{
  char buf[32];

  for (int i = 0; i < OVEN_F_COUNT; i++)
    {
      snprintf(buf, sizeof(buf), "%s", oven_fault_name(i));
      for (char *p = buf; *p; p++)
        {
          *p = *p == ' ' ? '_' : *p;
        }

      if (strcasecmp(buf, name) == 0)
        {
          return i;
        }
    }

  return -1;
}

/* Evaluate a check.  Returns 1 pass, 0 fail, -1 syntax error.  desc gets
 * what was seen.
 */

static int check(struct script_s *sc, char **tok, int n, char *desc,
                 size_t len)
{
  struct oven_s *o = &sc->sim->oven;
  double v;
  bool ok;

  if (n == 2 && strcmp(tok[0], "mode") == 0)
    {
      snprintf(desc, len, "mode %s", oven_mode_name(o));
      return strcasecmp(oven_mode_name(o), tok[1]) == 0;
    }

  if (n == 2 && strcmp(tok[0], "fault") == 0)
    {
      int bit = fault_bit(tok[1]);

      if (bit < 0)
        {
          return -1;
        }

      snprintf(desc, len, "faults 0x%03x", o->safety.faults);
      return (o->safety.faults & (1 << bit)) != 0;
    }

  if (n == 1 && strcmp(tok[0], "nofault") == 0)
    {
      snprintf(desc, len, "faults 0x%03x", o->safety.faults);
      return o->safety.faults == 0;
    }

  if (n >= 2 && strcmp(tok[0], "console") == 0)
    {
      char want[256] = "";

      for (int i = 1; i < n; i++)
        {
          strncat(want, tok[i], sizeof(want) - strlen(want) - 2);
          if (i < n - 1)
            {
              strcat(want, " ");
            }
        }

      snprintf(desc, len, "console without \"%s\"", want);
      return sc->console != NULL && strstr(sc->console, want) != NULL;
    }

  if (n == 3 && value(sc, tok[0], &v) && compare(v, tok[1], atof(tok[2]),
                                                 &ok))
    {
      snprintf(desc, len, "%s = %.2f", tok[0], v);
      return ok;
    }

  return -1;
}

static uint8_t key_bit(const char *k)
{
  static const char *const names[] =
  {
    "F1", "F2", "F3", "F4", "S"
  };

  for (int i = 0; i < 5; i++)
    {
      if (strcasecmp(k, names[i]) == 0)
        {
          return (uint8_t)(1 << i);
        }
    }

  return 0;
}

static int inject(struct script_s *sc, const char *what, const char *state)
{
  struct sim_s *s = sc->sim;
  struct plant_s *pl = &s->plant;

  if (strncmp(what, "tc", 2) == 0 && what[2] >= '1' && what[2] <= '4')
    {
      int i = what[2] - '1';

      for (uint8_t f = TCF_NONE; f <= TCF_STUCK; f++)
        {
          if (strcmp(state, plant_tcfault_name(f)) == 0)
            {
              pl->tcfault[i] = f;
              return 0;
            }
        }

      return -1;
    }

  if (strcmp(what, "heater") == 0)
    {
      pl->heater_stuck = strcmp(state, "stuck") == 0;
      pl->heater_dead = strcmp(state, "dead") == 0;
      return (pl->heater_stuck || pl->heater_dead ||
              strcmp(state, "ok") == 0) ? 0 : -1;
    }

  if (strcmp(what, "fan") == 0)
    {
      pl->fan_dead = strcmp(state, "dead") == 0;
      return 0;
    }

  if (strcmp(what, "door") == 0)
    {
      pl->door = strcmp(state, "open") == 0;
      return 0;
    }

  if (strcmp(what, "read") == 0)
    {
      pl->read_fail = strcmp(state, "fail") == 0;
      return 0;
    }

  if (strcmp(what, "control") == 0)
    {
      s->control_hang = strcmp(state, "hang") == 0;
      return 0;
    }

  if (strcmp(what, "supervisor") == 0)
    {
      s->supervisor_hang = strcmp(state, "hang") == 0;
      return 0;
    }

  return -1;
}

static uint8_t source(const char *name)
{
  if (strcmp(name, "analog") == 0)
    {
      return T962_TC_ANALOG;
    }

  if (strcmp(name, "max31850") == 0)
    {
      return T962_TC_MAX31850;
    }

  if (strcmp(name, "max31855") == 0)
    {
      return T962_TC_MAX31855;
    }

  return T962_TC_NONE;
}

static void run(struct script_s *sc, double secs)
{
  if (secs > 0)
    {
      sc->started = true;
      sim_run(sc->sim, (uint32_t)lround(secs * 1000.0));
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void script_init(struct script_s *sc, struct sim_s *sim, const char *name)
{
  memset(sc, 0, sizeof(*sc));
  sc->sim = sim;
  sc->name = name;
}

void script_free(struct script_s *sc)
{
  free(sc->console);
  sc->console = NULL;
}

void script_console(struct script_s *sc, const char *s, size_t n)
{
  if (sc->nconsole + n + 1 > sc->szconsole)
    {
      size_t sz = (sc->nconsole + n + 1) * 2;
      char *p = realloc(sc->console, sz);

      if (p == NULL)
        {
          return;
        }

      sc->console = p;
      sc->szconsole = sz;
    }

  memcpy(sc->console + sc->nconsole, s, n);
  sc->nconsole += n;
  sc->console[sc->nconsole] = '\0';
}

int script_line(struct script_s *sc, const char *text)
{
  struct sim_s *s = sc->sim;
  char line[512];
  char *tok[MAXTOK];
  char desc[128];
  int n;
  int r;

  sc->line++;
  snprintf(line, sizeof(line), "%s", text);
  n = split(line, tok);
  if (n == 0)
    {
      return 0;
    }

  if (sc->verbose)
    {
      fprintf(stderr, "[%8.2f] %s", s->now_ms / 1000.0, text);
      if (text[strlen(text) - 1] != '\n')
        {
          fputc('\n', stderr);
        }
    }

  /* Setup */

  if (strcmp(tok[0], "sensor") == 0 && n >= 2)
    {
      uint8_t src = source(tok[1]);

      if (sc->started || src == T962_TC_NONE)
        {
          goto syntax;
        }

      sim_free(s);
      sim_init(s, src, (uint8_t)(n >= 3 ? atoi(tok[2]) : 2),
               s->eeprom_path);
      return 0;
    }

  if (strcmp(tok[0], "eeprom") == 0 && n == 2 && !sc->started)
    {
      if (strcmp(tok[1], "blank") == 0)
        {
          sim_eeprom_blank(s);
        }
      else if (strcmp(tok[1], "legacy") == 0)
        {
          sim_eeprom_legacy(s);
        }
      else if (strcmp(tok[1], "keep") != 0)
        {
          goto syntax;
        }

      sim_reset_controller(s);
      return 0;
    }

  if (strcmp(tok[0], "ds18b20") == 0 && n == 2)
    {
      s->plant.ds18b20 = strcmp(tok[1], "on") == 0;
      return 0;
    }

  if (strcmp(tok[0], "tc3") == 0 && n == 2)
    {
      s->plant.tc3_pcb = strcmp(tok[1], "pcb") == 0;
      return 0;
    }

  if (strcmp(tok[0], "ambient") == 0 && n == 2)
    {
      s->plant.p.ambient = atof(tok[1]);
      if (!sc->started)
        {
          plant_reset_temps(&s->plant, s->plant.p.ambient);
        }

      return 0;
    }

  if (strcmp(tok[0], "heater") == 0 && n == 2)
    {
      s->plant.p.p_heater = atof(tok[1]);
      return 0;
    }

  if (strcmp(tok[0], "param") == 0 && n == 3)
    {
      if (plant_param(&s->plant, tok[1], atof(tok[2])) < 0)
        {
          goto syntax;
        }

      return 0;
    }

  if (strcmp(tok[0], "preheat") == 0 && n == 2)
    {
      plant_reset_temps(&s->plant, atof(tok[1]));
      return 0;
    }

  /* Running */

  if (strcmp(tok[0], "wait") == 0 && n == 2)
    {
      run(sc, atof(tok[1]));
      return 0;
    }

  if (strcmp(tok[0], "until") == 0 && n == 2)
    {
      run(sc, atof(tok[1]) - s->now_ms / 1000.0);
      return 0;
    }

  if (strcmp(tok[0], "waitfor") == 0 && n >= 3)
    {
      uint32_t end = s->now_ms + (uint32_t)(atof(tok[n - 1]) * 1000.0);

      sc->checks++;
      for (; ; )
        {
          r = check(sc, tok + 1, n - 2, desc, sizeof(desc));
          if (r < 0)
            {
              goto syntax;
            }

          if (r > 0)
            {
              return 0;
            }

          if ((int32_t)(s->now_ms - end) >= 0)
            {
              fail(sc, "waitfor timed out (%s)%s", desc, "");
              return 0;
            }

          run(sc, OVEN_PERIOD_MS / 1000.0);
        }
    }

  if (strcmp(tok[0], "expect") == 0 && n >= 2)
    {
      sc->checks++;
      r = check(sc, tok + 1, n - 1, desc, sizeof(desc));
      if (r < 0)
        {
          goto syntax;
        }

      if (r == 0)
        {
          fail(sc, "expected %s, got %s", text + (tok[1] - line), desc);
        }

      return 0;
    }

  if (strcmp(tok[0], "cli") == 0 && n >= 2)
    {
      sim_cli(s, text + (tok[1] - line));
      return 0;
    }

  if (strcmp(tok[0], "press") == 0 && n >= 2)
    {
      uint8_t k = key_bit(tok[1]);

      if (k == 0)
        {
          goto syntax;
        }

      s->keys |= k;
      run(sc, n >= 3 ? atof(tok[2]) : 0.2);
      s->keys &= (uint8_t)~k;
      run(sc, 0.1);
      return 0;
    }

  if (strcmp(tok[0], "inject") == 0 && n == 3)
    {
      if (inject(sc, tok[1], tok[2]) < 0)
        {
          goto syntax;
        }

      return 0;
    }

  if (strcmp(tok[0], "reset") == 0)
    {
      sim_reset_controller(s);
      return 0;
    }

  if (strcmp(tok[0], "stats") == 0)
    {
      sim_stats_reset(s);
      return 0;
    }

  if (strcmp(tok[0], "mark") == 0)
    {
      sc->nconsole = 0;
      if (sc->console != NULL)
        {
          sc->console[0] = '\0';
        }

      return 0;
    }

  if (strcmp(tok[0], "lcd") == 0)
    {
      if (n >= 2)
        {
          return script_lcd_pbm(&s->ui, tok[1]);
        }

      script_lcd_print(&s->ui, stdout);
      return 0;
    }

  if (strcmp(tok[0], "echo") == 0)
    {
      printf("%s\n", n >= 2 ? text + (tok[1] - line) : "");
      return 0;
    }

syntax:
  fail(sc, "cannot run \"%s\"%s", tok[0], "");
  return -1;
}

int script_file(struct script_s *sc, FILE *f)
{
  char line[512];

  while (fgets(line, sizeof(line), f) != NULL)
    {
      script_line(sc, line);
    }

  return sc->failures;
}

void script_lcd_print(const struct oven_ui_s *ui, FILE *out)
{
  /* Two pixel rows per text line: upper and lower half blocks */

  for (int y = 0; y < OVEN_LCD_H; y += 2)
    {
      for (int x = 0; x < OVEN_LCD_W; x++)
        {
          int a = (ui->fb[y * OVEN_LCD_STRIDE + x / 8] >> (7 - x % 8)) & 1;
          int b = (ui->fb[(y + 1) * OVEN_LCD_STRIDE + x / 8] >>
                   (7 - x % 8)) & 1;

          fputs(a && b ? "█" : a ? "▀" : b ? "▄" : " ", out);
        }

      fputc('\n', out);
    }
}

int script_lcd_pbm(const struct oven_ui_s *ui, const char *path)
{
  FILE *f = fopen(path, "wb");

  if (f == NULL)
    {
      return -1;
    }

  fprintf(f, "P4\n%d %d\n", OVEN_LCD_W, OVEN_LCD_H);
  fwrite(ui->fb, 1, OVEN_LCD_SIZE, f);
  fclose(f);
  return 0;
}

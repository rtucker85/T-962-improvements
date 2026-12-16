/****************************************************************************
 * t962-apps/oven/core/oven_ui.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The LCD and keys.  Draws into a 128x64 1 bit framebuffer in the
 * /dev/fb0 format (row major, MSB = leftmost pixel, 1 = dark).
 *
 * Screens (keys as on the oven's front panel):
 *
 *   HOME     F1 about, F2 setup, F3 bake, F4 select profile,
 *            S run the selected profile
 *   ABOUT    any key back
 *   SETUP    F1/F2 row up/down, F3/F4 value -/+, S back.  The last row
 *            opens MANUAL.
 *   BAKE     F1/F2 setpoint -/+, F3/F4 timer -/+, hold S to start,
 *            S back.  Running: S stops.
 *   MANUAL   F1/F2 heater -/+, F3/F4 fan -/+, hold S to start, S back.
 *            Running: F1-F4 adjust, S stops.
 *   PROFILE  F1/F2 previous/next, F3 edit (custom profiles), S back
 *   EDIT     F1/F2 time -/+ 10 s, F3/F4 temperature -/+, S save
 *   REFLOW   profile and measured temperature; S stops; any key back
 *            once it has ended
 *
 * Whatever the screen, a fault shows the fault screen: any key silences
 * the alarm, holding S for 2 s clears the fault once the cause is gone.
 * The UI follows mode changes from the serial command line.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

enum
{
  UI_HOME = 0,
  UI_ABOUT,
  UI_SETUP,
  UI_BAKE,
  UI_MANUAL,
  UI_PROFILE,
  UI_EDIT,
  UI_REFLOW,
  UI_SPLASH
};

#define CW            6           /* Character cell */
#define CH            7
#define LINE(n)       ((n) * 8)
#define BOTTOM        (OVEN_LCD_H - CH)

#define REPEAT_DELAY  400         /* ms before a held key repeats */
#define REPEAT_EVERY  100
#define HOLD_START    1000        /* Hold S this long to start */
#define HOLD_CLEAR    2000        /* ... or to clear a fault */
#define SPLASH_MS     2500        /* Boot splash, any key skips it */

/* Plot area */

#define PX0           12          /* Y axis */
#define PY0           57          /* X axis, as in the legacy grid */
#define PX1           108         /* Right end, the column right of it */
#define PCOL          110         /* holds values or key legends */
#define PC_PER_PX     5           /* Degree C per pixel */

/****************************************************************************
 * Private Data
 ****************************************************************************/

extern const uint8_t g_oven_font[];
extern const uint8_t g_oven_font_nchars;

/****************************************************************************
 * Drawing
 ****************************************************************************/

static void px(struct oven_ui_s *ui, int x, int y, bool on)
{
  uint8_t *b;

  if (x < 0 || x >= OVEN_LCD_W || y < 0 || y >= OVEN_LCD_H)
    {
      return;
    }

  b = &ui->fb[y * OVEN_LCD_STRIDE + x / 8];
  if (on)
    {
      *b |= (uint8_t)(0x80 >> (x & 7));
    }
  else
    {
      *b &= (uint8_t)~(0x80 >> (x & 7));
    }
}

/* Draws a string; inverted text is light on a dark cell.  Returns the x
 * after the last character.
 */

static int text(struct oven_ui_s *ui, int x, int y, const char *s, bool inv)
{
  for (; *s != '\0' && x < OVEN_LCD_W; s++, x += CW)
    {
      int c = (unsigned char)*s;
      const uint8_t *g;

      if (c >= 'a' && c <= 'z')
        {
          c -= 'a' - 'A';
        }

      c = c == '`' ? 0x60 : (c < 0x20 || c > 0x5f) ? '?' : c;
      c -= 0x20;
      if (c >= g_oven_font_nchars)
        {
          c = '?' - 0x20;
        }

      g = &g_oven_font[c * CW];
      for (int col = 0; col < CW; col++)
        {
          uint8_t bits = inv ? (uint8_t)(g[col] ^ 0x7f) : g[col];

          for (int row = 0; row < CH; row++)
            {
              if (bits & (1 << row))
                {
                  px(ui, x + col, y + row, true);
                }
              else if (inv)
                {
                  px(ui, x + col, y + row, false);
                }
            }
        }
    }

  return x;
}

static int textf(struct oven_ui_s *ui, int x, int y, bool inv,
                 const char *fmt, ...) __attribute__((format(printf, 5, 6)));

static int textf(struct oven_ui_s *ui, int x, int y, bool inv,
                 const char *fmt, ...)
{
  char buf[24];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  if (x < 0)  /* Centred */
    {
      x = (OVEN_LCD_W - (int)strlen(buf) * CW) / 2;
      if (x < 0)
        {
          x = 0;
        }
    }

  return text(ui, x, y, buf, inv);
}

/* Temperature as whole degrees, or "---" */

static const char *deg(char *buf, size_t len, int16_t t16)
{
  if (t16 == T962_TEMP_INVALID)
    {
      snprintf(buf, len, "---");
    }
  else
    {
      snprintf(buf, len, "%d", (t16 + (t16 >= 0 ? 8 : -8)) / 16);
    }

  return buf;
}

/****************************************************************************
 * Profile plot
 ****************************************************************************/

static int plot_y(int32_t t16)
{
  int y = PY0 - (int)(t16 / (16 * PC_PER_PX));

  return y < 0 ? 0 : y > PY0 ? PY0 : y;
}

static void plot_setup(struct oven_ui_s *ui, const struct oven_profile_s *p)
{
  int end = oven_profile_end(p);
  int spp = (end + (PX1 - PX0) - 1) / (PX1 - PX0);

  ui->spp = (uint8_t)(spp < 5 ? 5 : spp > 255 ? 255 : spp);
}

/* Draw rows [0, rows) of a bitmap at x, y.  Transparent draws only its
 * set pixels; opaque also clears, as the legacy LCD_BMPDisplay did.
 */

static void blit_mode(struct oven_ui_s *ui, const struct oven_bitmap_s *b,
                      int x, int y, int rows, bool opaque)
{
  int stride = (b->w + 7) / 8;

  for (int r = 0; r < rows && r < b->h; r++)
    {
      for (int c = 0; c < b->w; c++)
        {
          bool on = (b->data[r * stride + c / 8] & (0x80 >> (c % 8))) != 0;

          if (on || opaque)
            {
              px(ui, x + c, y + r, on);
            }
        }
    }
}

static void blit(struct oven_ui_s *ui, const struct oven_bitmap_s *b, int x,
                 int y, int rows)
{
  blit_mode(ui, b, x, y, rows, false);
}

/* The key legend strip at the right edge, over the end of the grid */

static void legend(struct oven_ui_s *ui, const struct oven_bitmap_s *b)
{
  blit_mode(ui, b, PCOL, 0, OVEN_LCD_H, true);
}

/* The legacy grid: 50 C rows, and minutes when the plot is at its
 * native 5 s per pixel.  Longer profiles are drawn compressed, so their
 * minute labels would be wrong: only ticks then.
 */

static void plot_axes(struct oven_ui_s *ui)
{
  if (ui->spp == 5)
    {
      blit(ui, &oven_bmp_graph, 0, 0, OVEN_LCD_H);
      return;
    }

  blit(ui, &oven_bmp_graph, 0, 0, PY0 + 1);
  for (int t = 60; (t / ui->spp) + PX0 <= PX1; t += 60)
    {
      px(ui, PX0 + t / ui->spp, PY0 + 1, true);
    }
}

static void plot_profile(struct oven_ui_s *ui, const struct oven_profile_s *p)
{
  int end = oven_profile_end(p);

  plot_axes(ui);
  for (int x = PX0; x <= PX1 && p->n > 0; x++)
    {
      uint32_t t = (uint32_t)(x - PX0) * ui->spp;
      int16_t sp;
      int32_t slope;

      if (t > (uint32_t)end)
        {
          break;
        }

      if (!oven_profile_at(p, t * 1000, &sp, &slope))
        {
          sp = (int16_t)OVEN_T16(p->pts[p->n - 1].c);
        }

      px(ui, x, plot_y(sp), true);
    }
}

static void plot_trace(struct oven_ui_s *ui)
{
  for (int x = PX0; x <= PX1; x++)
    {
      if (ui->plot[x] != 0)
        {
          int y = ui->plot[x] - 1;

          px(ui, x, y, true);
          px(ui, x, y + 1, true);
        }
    }
}

/****************************************************************************
 * Screens
 ****************************************************************************/

static void msg(struct oven_ui_s *ui, struct oven_s *o, const char *m)
{
  ui->msg = m;
  ui->msg_until = o->now_ms + 2000;
}

static const char *errmsg(int ret)
{
  switch (ret)
    {
      case -ENODEV:
        return "NO TEMPERATURE";

      default:
        return "CANNOT START";
    }
}

static void go(struct oven_ui_s *ui, uint8_t screen)
{
  ui->screen = screen;
  ui->sel = 0;
  ui->top = 0;
  ui->s_fired = true;  /* A held S must be let go first */
}

static void home(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  char t[8];

  text(ui, 0, 0, "MAIN MENU", false);
  text(ui, 0, LINE(1), "F1", true);
  text(ui, 14, LINE(1), "ABOUT", false);
  text(ui, 0, LINE(2), "F2", true);
  text(ui, 14, LINE(2), "SETUP", false);
  text(ui, 0, LINE(3), "F3", true);
  text(ui, 14, LINE(3), "BAKE/MANUAL MODE", false);
  text(ui, 0, LINE(4), "F4", true);
  text(ui, 14, LINE(4), "SELECT PROFILE", false);
  text(ui, 3, LINE(5), "S", true);
  text(ui, 14, LINE(5), "RUN REFLOW PROFILE", false);
  textf(ui, -1, LINE(6), true, "%s", o->profiles[o->set.profile].name);
  textf(ui, -1, BOTTOM, false, "OVEN TEMPERATURE %s`",
        deg(t, sizeof(t), o->temps.control));

  if (k & OVEN_KEY_F1)
    {
      go(ui, UI_ABOUT);
    }
  else if (k & OVEN_KEY_F2)
    {
      go(ui, UI_SETUP);
    }
  else if (k & OVEN_KEY_F3)
    {
      go(ui, UI_BAKE);
      ui->bake_c = (int16_t)o->set.bake_setpoint;
    }
  else if (k & OVEN_KEY_F4)
    {
      go(ui, UI_PROFILE);
    }
  else if (k & OVEN_KEY_S)
    {
      int ret = oven_reflow(o, -1);

      if (ret < 0)
        {
          msg(ui, o, ret == -ENODEV ? "NO TEMPERATURE" :
                     ret == -ERANGE ? "PEAK TOO HIGH" : "EMPTY PROFILE");
        }
    }
}

static void about(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  static const char *const src[] =
  {
    "-", "ANALOG", "MAX31850", "MAX31855"
  };

  char t[8];

  textf(ui, -1, 0, false, "T-962 CONTROLLER");
#ifdef OVEN_VERSION
  textf(ui, -1, LINE(1), false, "FW: %.17s", OVEN_VERSION);
#endif
  if (o->boot_version[0] != '\0')
    {
      textf(ui, -1, LINE(2), false, "BL: %.17s", o->boot_version);
    }

  for (int i = 0; i < T962_NTC; i++)
    {
      if (o->temps.present & (1 << i))
        {
          textf(ui, 0, LINE(3 + i), false, "TC%d %-8s %s`", i + 1,
                src[o->temps.source[i] & 3],
                (o->temps.ok & (1 << i)) ? deg(t, sizeof(t), o->temps.tc[i])
                                         : "ERR");
        }
    }

  textf(ui, 0, LINE(7), false, "COLD JUNCTION %s`%s",
        deg(t, sizeof(t), o->temps.cj), o->temps.cj_assumed || o->temps.cj_held ? "?" : "");

  if (k)
    {
      go(ui, UI_HOME);
    }
}

static int accel(struct oven_ui_s *ui, struct oven_s *o)
{
  uint32_t held = o->now_ms - ui->held_ms;
  int a = held < REPEAT_DELAY ? 1 : 1 + (int)((held - REPEAT_DELAY) / 500);

  return a > 10 ? 10 : a;
}

static void setup(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  int rows = g_oven_nsetting_items + 1;
  int shown = 6;

  if ((k & OVEN_KEY_F1) && ui->sel > 0)
    {
      ui->sel--;
    }

  if ((k & OVEN_KEY_F2) && ui->sel < rows - 1)
    {
      ui->sel++;
    }

  if (ui->sel < g_oven_nsetting_items && (k & (OVEN_KEY_F3 | OVEN_KEY_F4)))
    {
      const struct oven_setting_item_s *it = &g_oven_setting_items[ui->sel];
      int32_t v = oven_setting_get(&o->set, ui->sel);

      v += (k & OVEN_KEY_F4) ? accel(ui, o) : -accel(ui, o);
      v = v < it->min ? it->min : v > it->max ? it->max : v;
      if (oven_setting_set(&o->set, ui->sel, v) == 0)
        {
          oven_mark_dirty(o);
        }
    }
  else if (ui->sel == g_oven_nsetting_items &&
           (k & (OVEN_KEY_F3 | OVEN_KEY_F4)))
    {
      go(ui, UI_MANUAL);
      return;
    }

  if (ui->sel < ui->top)
    {
      ui->top = ui->sel;
    }

  if (ui->sel >= ui->top + shown)
    {
      ui->top = (uint8_t)(ui->sel - shown + 1);
    }

  textf(ui, -1, 0, false, "SETUP/CALIBRATION");
  for (int r = 0; r < shown && ui->top + r < rows; r++)
    {
      int id = ui->top + r;
      int y = LINE(1) + r * 8;
      bool inv = id == ui->sel;
      char val[12];

      if (id == g_oven_nsetting_items)
        {
          textf(ui, 0, y, inv, "%-21s", "MANUAL CONTROL    >");
          continue;
        }

      oven_setting_format(&o->set, id, val, sizeof(val));
      textf(ui, 0, y, inv, "%-14s%7s", g_oven_setting_items[id].name, val);
    }

  text(ui, 0, BOTTOM, " < ", true);
  text(ui, 20, BOTTOM, " > ", true);
  text(ui, 45, BOTTOM, " - ", true);
  text(ui, 65, BOTTOM, " + ", true);
  text(ui, 91, BOTTOM, " DONE ", true);

  if (k & OVEN_KEY_S)
    {
      go(ui, UI_HOME);
    }
}

/* Hold S to start: true once per hold, after HOLD_START */

static bool s_hold(struct oven_ui_s *ui, struct oven_s *o, uint8_t held,
                   uint32_t ms)
{
  if (held == OVEN_KEY_S && !ui->s_fired && o->now_ms - ui->held_ms >= ms)
    {
      ui->s_fired = true;
      return true;
    }

  return false;
}

/* Short S: released before the hold time (and not after a hold) */

static bool s_short(struct oven_ui_s *ui, struct oven_s *o, uint8_t held,
                    uint8_t released)
{
  (void)o;
  return (released & OVEN_KEY_S) && held == 0 && !ui->s_fired;
}

static void bake(struct oven_ui_s *ui, struct oven_s *o, uint8_t k,
                 uint8_t held, uint8_t released)
{
  bool run = o->ctl.mode == OVEN_BAKE;
  int spmax = oven_setpoint_max(o);
  char t[8];

  textf(ui, -1, 0, false, "BAKE MODE");

  if (!run)
    {
      if (k & (OVEN_KEY_F1 | OVEN_KEY_F2))
        {
          ui->bake_c = (int16_t)(ui->bake_c +
                                 ((k & OVEN_KEY_F2) ? 1 : -1) * accel(ui, o));
          ui->bake_c = (int16_t)(ui->bake_c < OVEN_SETPOINT_MIN ?
                                 OVEN_SETPOINT_MIN :
                                 ui->bake_c > spmax ? spmax : ui->bake_c);
        }

      if (k & (OVEN_KEY_F3 | OVEN_KEY_F4))
        {
          ui->bake_min += ((k & OVEN_KEY_F4) ? 1 : -1) * accel(ui, o);
          ui->bake_min = ui->bake_min < -1 ? -1 :
                         ui->bake_min > 36 * 60 ? 36 * 60 : ui->bake_min;
        }

      textf(ui, 0, LINE(2), false, "SETPOINT %3d`", ui->bake_c);
      text(ui, 92, LINE(2), "F1-F2+", false);
      if (ui->bake_min < 0)
        {
          textf(ui, 0, LINE(3), false, "TIMER    NONE");
        }
      else
        {
          textf(ui, 0, LINE(3), false, "TIMER %2ld:%02ld:00",
                (long)ui->bake_min / 60, (long)ui->bake_min % 60);
        }

      text(ui, 92, LINE(3), "F3-F4+", false);
      textf(ui, 0, LINE(5), false, "OVEN %s`", deg(t, sizeof(t),
                                                  o->temps.control));
      textf(ui, -1, BOTTOM, true, "HOLD S START  S BACK");

      if (s_hold(ui, o, held, HOLD_START))
        {
          int ret = oven_bake(o, ui->bake_c, ui->bake_min < 0 ? 0 :
                              (uint32_t)ui->bake_min * 60);

          if (ret < 0)
            {
              msg(ui, o, errmsg(ret));
            }
        }
      else if (s_short(ui, o, held, released))
        {
          go(ui, UI_HOME);
        }

      return;
    }

  textf(ui, 0, LINE(2), false, "SETPOINT %3d`", o->ctl.bake_c);
  textf(ui, 0, LINE(3), false, "ACTUAL   %s`",
        deg(t, sizeof(t), o->temps.control));
  if (o->ctl.preheat)
    {
      textf(ui, 0, LINE(4), false, "PREHEAT");
    }
  else if (o->ctl.bake_s > 0)
    {
      uint32_t left = o->ctl.bake_s - o->ctl.run_ms / 1000;

      textf(ui, 0, LINE(4), false, "LEFT %2lu:%02lu:%02lu",
            (unsigned long)left / 3600, (unsigned long)left / 60 % 60,
            (unsigned long)left % 60);
    }
  else
    {
      textf(ui, 0, LINE(4), false, "RUN  %2lu:%02lu:%02lu",
            (unsigned long)o->ctl.run_ms / 3600000,
            (unsigned long)o->ctl.run_ms / 60000 % 60,
            (unsigned long)o->ctl.run_ms / 1000 % 60);
    }

  textf(ui, 0, LINE(5), false, "HEAT %3u%%  FAN %3u%%",
        o->safety.heat / 10, o->safety.fan / 10);
  textf(ui, -1, BOTTOM, true, "S STOP");

  if (k & OVEN_KEY_S)
    {
      oven_stop(o);
      ui->s_fired = true;
    }
}

static void manual(struct oven_ui_s *ui, struct oven_s *o, uint8_t k,
                   uint8_t held, uint8_t released)
{
  bool run = o->ctl.mode == OVEN_MANUAL;
  int hmax = o->lim.manual_heat_pct;
  int h = ui->man_heat;
  int f = ui->man_fan;
  char t[8];

  if (k & OVEN_KEY_F1)
    {
      h -= 5;
    }

  if (k & OVEN_KEY_F2)
    {
      h += 5;
    }

  if (k & OVEN_KEY_F3)
    {
      f -= 10;
    }

  if (k & OVEN_KEY_F4)
    {
      f += 10;
    }

  ui->man_heat = (uint8_t)(h < 0 ? 0 : h > hmax ? hmax : h);
  ui->man_fan = (uint8_t)(f < 0 ? 0 : f > 100 ? 100 : f);
  if (run && (k & OVEN_KEY_ANY & ~OVEN_KEY_S))
    {
      oven_manual(o, ui->man_heat, ui->man_fan);
    }

  textf(ui, -1, 0, false, "MANUAL CONTROL");
  textf(ui, 0, LINE(2), false, "HEATER %3u%%", ui->man_heat);
  text(ui, 92, LINE(2), "F1-F2+", false);
  textf(ui, 0, LINE(3), false, "FAN    %3u%%", ui->man_fan);
  text(ui, 92, LINE(3), "F3-F4+", false);
  textf(ui, 0, LINE(4), false, "OVEN   %s`", deg(t, sizeof(t),
                                              o->temps.control));
  if (run)
    {
      textf(ui, 0, LINE(5), false, "STOPS IN %lus",
            (unsigned long)(o->lim.manual_s - o->ctl.run_ms / 1000));
      textf(ui, -1, BOTTOM, true, "S STOP");
      if (k & OVEN_KEY_S)
        {
          oven_stop(o);
          ui->s_fired = true;
        }

      return;
    }

  textf(ui, 0, LINE(5), false, "HEATER MAX %d%%", hmax);
  textf(ui, -1, BOTTOM, true, "HOLD S START  S BACK");
  if (s_hold(ui, o, held, HOLD_START))
    {
      int ret = oven_manual(o, ui->man_heat, ui->man_fan);

      if (ret < 0)
        {
          msg(ui, o, errmsg(ret));
        }
    }
  else if (s_short(ui, o, held, released))
    {
      go(ui, UI_SETUP);
      ui->sel = g_oven_nsetting_items;
    }
}

static void edit_load(struct oven_ui_s *ui, struct oven_s *o)
{
  const struct oven_profile_s *p = &o->profiles[g_oven_nbuiltin + ui->edit];
  int end = oven_profile_end(p);

  for (int i = 0; i < OVEN_LEGACY_NTEMPS; i++)
    {
      uint32_t t = i * 10u;
      int16_t sp;
      int32_t slope;

      ui->grid[i] = 0;
      if (p->n < 2 || t > (uint32_t)end)
        {
          continue;
        }

      if (!oven_profile_at(p, t * 1000, &sp, &slope))
        {
          sp = (int16_t)OVEN_T16(p->pts[p->n - 1].c);
        }

      ui->grid[i] = (uint16_t)((sp + 8) / 16);
    }
}

static void profile(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  int n = o->set.profile;
  bool custom = n >= g_oven_nbuiltin;

  if (k & OVEN_KEY_F1)
    {
      n = n > 0 ? n - 1 : o->nprofiles - 1;
    }

  if (k & OVEN_KEY_F2)
    {
      n = n < o->nprofiles - 1 ? n + 1 : 0;
    }

  if (n != o->set.profile)
    {
      oven_select_profile(o, n);
    }

  custom = n >= g_oven_nbuiltin;
  plot_setup(ui, &o->profiles[n]);
  plot_profile(ui, &o->profiles[n]);
  legend(ui, &oven_bmp_select);
  if (custom)
    {
      blit_mode(ui, &oven_bmp_f3edit, PCOL, 29, OVEN_LCD_H, true);
    }

  text(ui, PX0 + 1, 0, o->profiles[n].name, false);
  if (o->profiles[n].n < 2)
    {
      text(ui, 40, 28, "EMPTY", false);
    }

  if (custom && (k & OVEN_KEY_F3))
    {
      go(ui, UI_EDIT);
      ui->edit = (uint8_t)(n - g_oven_nbuiltin);
      edit_load(ui, o);
    }
  else if (k & OVEN_KEY_S)
    {
      go(ui, UI_HOME);
    }
}

static void edit(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  struct oven_profile_s *p = &o->profiles[g_oven_nbuiltin + ui->edit];
  struct oven_profile_s view;
  struct oven_point_s pts[OVEN_PROFILE_MAXPTS];
  int spmax = oven_setpoint_max(o);
  int c;
  bool lossy;

  if ((k & OVEN_KEY_F1) && ui->sel > 0)
    {
      ui->sel--;
    }

  if ((k & OVEN_KEY_F2) && ui->sel < OVEN_LEGACY_NTEMPS - 1)
    {
      ui->sel++;
    }

  c = ui->grid[ui->sel];
  if (k & OVEN_KEY_F3)
    {
      c -= accel(ui, o);
    }

  if (k & OVEN_KEY_F4)
    {
      c += accel(ui, o);
    }

  ui->grid[ui->sel] = (uint16_t)(c < 0 ? 0 : c > spmax ? spmax : c);

  /* Draw the grid as it would be saved */

  view.name = p->name;
  view.pts = pts;
  view.n = (uint8_t)oven_profile_from_legacy(ui->grid, OVEN_LEGACY_NTEMPS,
                                             pts, OVEN_PROFILE_MAXPTS,
                                             &lossy);
  ui->spp = 5;
  plot_profile(ui, &view);
  for (int d = -1; d <= 1; d += 2)
    {
      int x = PX0 + ui->sel * 10 / ui->spp;
      int y = plot_y(OVEN_T16(ui->grid[ui->sel]));

      px(ui, x + d, y + d, true);
      px(ui, x + d, y - d, true);
    }

  textf(ui, PX0 + 1, 0, false, "%3us %3u`", ui->sel * 10u,
        ui->grid[ui->sel]);
  legend(ui, &oven_bmp_edit);

  if (k & OVEN_KEY_S)
    {
      if (o->ctl.mode == OVEN_REFLOW &&
          o->ctl.profile == g_oven_nbuiltin + ui->edit)
        {
          msg(ui, o, "PROFILE IN USE");
          return;
        }

      memcpy(o->custom[ui->edit].pts, pts, view.n * sizeof(pts[0]));
      p->n = view.n;
      o->custom_dirty |= (uint8_t)(1 << ui->edit);
      o->nv_dirty_ms = o->now_ms;
      go(ui, UI_PROFILE);
    }
}

static void reflow(struct oven_ui_s *ui, struct oven_s *o, uint8_t k)
{
  const struct oven_profile_s *p = &o->profiles[o->ctl.profile];
  bool run = o->ctl.mode == OVEN_REFLOW;
  char t[8];

  if (run && o->temps.control != T962_TEMP_INVALID)
    {
      int x = PX0 + (int)(o->ctl.run_ms / 1000 / ui->spp);

      if (x <= PX1)
        {
          ui->plot[x] = (uint8_t)(plot_y(o->temps.control) + 1);
        }
    }

  plot_profile(ui, p);
  plot_trace(ui);
  if (run)
    {
      legend(ui, &oven_bmp_stop);
    }

  text(ui, PX0 + 1, 0, p->name, false);
  /* Values above the stop key's legend (rows 50..63) */

  text(ui, PCOL, 8, "SET", false);
  text(ui, PCOL, 14, deg(t, sizeof(t), run ? o->ctl.setpoint :
                         T962_TEMP_INVALID), false);
  text(ui, PCOL, 22, "ACT", false);
  text(ui, PCOL, 28, deg(t, sizeof(t), o->temps.control), false);
  text(ui, PCOL, 36, "RUN", false);
  textf(ui, PCOL, 42, false, "%03lu",
        (unsigned long)(o->ctl.run_ms / 1000 % 1000));

  if (run)
    {
      if (k & OVEN_KEY_S)
        {
          oven_stop(o);
          o->events |= OVEN_EV_KEYSTOP;
        }

      return;
    }

  text(ui, PX0 + 30, 20, ui->ended ? " DONE " : " STOPPED ", true);
  text(ui, PCOL - 6, BOTTOM, "OK ", true);
  if (k)
    {
      go(ui, UI_HOME);
    }
}

static void fault(struct oven_ui_s *ui, struct oven_s *o, uint8_t held)
{
  int y = LINE(1) + 2;
  char t[8];

  textf(ui, -1, 0, true, " FAULT - HEATER OFF ");
  for (int i = 0; i < OVEN_F_COUNT && y < LINE(5); i++)
    {
      if (o->safety.faults & (1 << i))
        {
          textf(ui, 0, y, false, "%s%s", oven_fault_name(i),
                (o->safety.active & (1 << i)) ? " (NOW)" : "");
          y += 8;
        }
    }

  textf(ui, 0, LINE(5) + 2, false, "OVEN %s`", deg(t, sizeof(t),
                                                  o->temps.hottest));
  textf(ui, -1, BOTTOM, true, "HOLD S 2S TO CLEAR");

  if (s_hold(ui, o, held, HOLD_CLEAR))
    {
      if (oven_fault_clear(o) < 0)
        {
          msg(ui, o, "CAUSE STILL PRESENT");
        }
      else
        {
          go(ui, UI_HOME);
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_ui_init(struct oven_ui_s *ui, struct oven_s *o, uint8_t *fb)
{
  memset(ui, 0, sizeof(*ui));
  ui->fb = fb;
  ui->screen = UI_SPLASH;
  ui->bake_c = (int16_t)o->set.bake_setpoint;
  ui->bake_min = -1;
  ui->man_fan = 0;
  ui->spp = 5;
  ui->last_mode = o->ctl.mode;
  ui->crc = 0xffff;
}

bool oven_ui_step(struct oven_ui_s *ui, struct oven_s *o, uint8_t held,
                  uint32_t now_ms)
{
  uint8_t pressed = held & (uint8_t)~ui->held;
  uint8_t released = ui->held & (uint8_t)~held;
  uint8_t k = pressed;
  uint8_t mode = o->ctl.mode;
  uint16_t crc;

  o->now_ms = now_ms;

  /* Key repeat for held F keys (S never repeats) */

  if (pressed != 0)
    {
      ui->held_ms = now_ms;
      ui->rep_ms = now_ms;
      ui->s_fired = false;
    }
  else if (held != 0 && now_ms - ui->held_ms >= REPEAT_DELAY &&
           now_ms - ui->rep_ms >= REPEAT_EVERY)
    {
      ui->rep_ms = now_ms;
      k = held & (uint8_t)~OVEN_KEY_S;
    }

  ui->held = held;
  oven_keys(o, pressed, held);

  /* Follow the oven */

  if (mode != ui->last_mode)
    {
      if (mode == OVEN_REFLOW)
        {
          go(ui, UI_REFLOW);
          memset(ui->plot, 0, sizeof(ui->plot));
          plot_setup(ui, &o->profiles[o->ctl.profile]);
          ui->ended = false;
        }
      else if (mode == OVEN_BAKE)
        {
          ui->bake_c = (int16_t)o->ctl.bake_c;
          go(ui, UI_BAKE);
        }
      else if (mode == OVEN_MANUAL)
        {
          ui->man_heat = (uint8_t)(o->ctl.man_heat / 10);
          ui->man_fan = (uint8_t)(o->ctl.man_fan / 10);
          go(ui, UI_MANUAL);
        }
      else if (ui->last_mode == OVEN_REFLOW)
        {
          ui->ended = (o->events & OVEN_EV_DONE) != 0 ||
                      o->ctl.run_ms + 1000 >=
                      oven_profile_end(&o->profiles[o->ctl.profile]) * 1000u;
        }
      else if (ui->last_mode == OVEN_FAULT)
        {
          go(ui, UI_HOME);
        }

      ui->last_mode = mode;
      k = 0;
    }

  /* Boot splash: until it times out, a key is pressed (and used up) or
   * the oven starts doing something.
   */

  if (ui->screen == UI_SPLASH)
    {
      if (ui->splash_until == 0)
        {
          ui->splash_until = (now_ms + SPLASH_MS) | 1;
        }

      if (pressed != 0 || mode != OVEN_IDLE ||
          (int32_t)(now_ms - ui->splash_until) >= 0)
        {
          go(ui, UI_HOME);

          k = 0;
          pressed = 0;
        }
    }

  /* After a watchdog reset: a notice until a key is pressed */

  if (o->reset_wdt && !ui->wdt_seen && ui->screen != UI_SPLASH &&
      pressed != 0)
    {
      ui->wdt_seen = true;
      k = 0;
      pressed = 0;
    }

  memset(ui->fb, 0, OVEN_LCD_SIZE);

  if (o->reset_wdt && !ui->wdt_seen && ui->screen != UI_SPLASH &&
      mode != OVEN_FAULT)
    {
      textf(ui, -1, 0, true, " WATCHDOG RESET ");
      textf(ui, -1, LINE(2), false, "THE CONTROLLER HUNG");
      textf(ui, -1, LINE(3), false, "AND WAS RESTARTED.");
      textf(ui, -1, LINE(4), false, "THE HEATER IS OFF.");
      textf(ui, -1, BOTTOM, true, "PRESS ANY KEY");
    }
  else if (ui->screen == UI_SPLASH && mode != OVEN_FAULT)
    {
      memcpy(ui->fb, oven_splash, OVEN_LCD_SIZE);
      textf(ui, -1, BOTTOM, false, "%.21s", OVEN_VERSION);
    }
  else if (mode == OVEN_FAULT)
    {
      fault(ui, o, held);
    }
  else
    {
      switch (ui->screen)
        {
          case UI_ABOUT:
            about(ui, o, pressed);
            break;

          case UI_SETUP:
            setup(ui, o, k);
            break;

          case UI_BAKE:
            bake(ui, o, k, held, released);
            break;

          case UI_MANUAL:
            manual(ui, o, k, held, released);
            break;

          case UI_PROFILE:
            profile(ui, o, pressed);
            break;

          case UI_EDIT:
            edit(ui, o, k);
            break;

          case UI_REFLOW:
            reflow(ui, o, pressed);
            break;

          default:
            home(ui, o, pressed);
            break;
        }

      /* Screens that changed during the step draw next time */
    }

  if (ui->msg != NULL)
    {
      if ((int32_t)(now_ms - ui->msg_until) < 0)
        {
          for (int y = BOTTOM - 1; y < OVEN_LCD_H; y++)
            {
              memset(&ui->fb[y * OVEN_LCD_STRIDE], 0, OVEN_LCD_STRIDE);
            }

          textf(ui, -1, BOTTOM, true, "%s", ui->msg);
        }
      else
        {
          ui->msg = NULL;
        }
    }

  crc = oven_crc16(ui->fb, OVEN_LCD_SIZE, 0xffff);
  if (crc != ui->crc)
    {
      ui->crc = crc;
      return true;
    }

  return false;
}

/****************************************************************************
 * test/sim/main_sdl.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * t962-sim: the HMI simulator.  The oven firmware core (control, safety,
 * UI, command line) runs against the thermal model in a window showing
 * the LCD and the keys, with a live chart.
 *
 *   t962-sim [-s analog|max31850|max31855] [-n tcs] [-E eeprom.bin]
 *            [-x speed] [--pcb] [--legacy-eeprom] [-e line]... [--shot file]
 *
 *   -e runs a scenario script line (script.h) before the window opens,
 *   e.g. -e "cli reflow" -e "wait 240".  --shot saves one frame as a BMP
 *   and exits (works with SDL_VIDEODRIVER=offscreen).
 *
 * The serial console is this terminal (type commands, see "help") and a
 * pseudo terminal whose name is printed at startup, for serial tools.
 *
 * Keys
 *   F1-F4 or 1-4, S/Space/Enter   the oven's keys (or click them)
 *   + / -                         simulation speed
 *   P                             pause
 *   [ / ]                         chart time window
 *   Shift+1..4                    cycle a thermocouple fault
 *   H                             heater ok / stuck on / dead
 *   F  D  R                       fan dead, door open, sensor read errors
 *   C  W                          hang the control step / the supervisor
 *   0                             reset the controller
 *   M                             mute the buzzer
 *   F12                           save a screenshot
 *   Esc                           quit
 *
 ****************************************************************************/

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <SDL.h>

#include "script.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WIN_W         1280
#define WIN_H         760

#define LCD_X         24
#define LCD_Y         44
#define LCD_SCALE     4

#define BTN_Y         (LCD_Y + OVEN_LCD_H * LCD_SCALE + 28)
#define BTN_W         88
#define BTN_H         52
#define BTN_GAP       18

#define CH_X          604
#define CH_Y          44
#define CH_W          656
#define CH_H          400
#define ST_Y          (CH_Y + CH_H + 26)
#define ST_H          90

#define CON_LINES     9
#define CON_COLS      96

#define AUDIO_RATE    22050

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct app_s
{
  struct sim_s sim;
  SDL_Window *win;
  SDL_Renderer *ren;
  SDL_AudioDeviceID audio;
  bool    muted;
  double  phase;

  int     speed;                    /* Index into g_speeds */
  bool    paused;
  int     window;                   /* Index into g_windows */
  uint8_t kbd_keys;
  uint8_t mouse_keys;
  int     shots;

  /* Serial: this terminal and a pty */

  int     pty;
  int     pty_slave;
  char    pty_name[64];
  char    line[256];
  size_t  nline;
  char    pline[256];
  size_t  npline;

  /* Console lines shown in the window */

  char    con[CON_LINES][CON_COLS + 1];
  int     con_head;
  size_t  con_col;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

extern const uint8_t g_oven_font[];
extern const uint8_t g_oven_font_nchars;

static const int g_speeds[] =
{
  1, 2, 5, 10, 20, 50, 100
};

static const int g_windows[] =
{
  120, 300, 480, 900, 1800, 3600, 7200
};

static const SDL_Color g_tc_color[T962_NTC] =
{
  { 255, 140, 40, 255 }, { 250, 220, 60, 255 },
  { 90, 220, 110, 255 }, { 80, 200, 240, 255 }
};

static const char *const g_keynames[5] =
{
  "F1", "F2", "F3", "F4", "S"
};

static struct app_s g_app;

/****************************************************************************
 * Drawing helpers
 ****************************************************************************/

static void color(struct app_s *a, int r, int g, int b)
{
  SDL_SetRenderDrawColor(a->ren, (Uint8)r, (Uint8)g, (Uint8)b, 255);
}

static void fill(struct app_s *a, int x, int y, int w, int h)
{
  SDL_Rect r = { x, y, w, h };

  SDL_RenderFillRect(a->ren, &r);
}

/* Text in the oven's own font, scaled */

static int text(struct app_s *a, int x, int y, int scale, const char *s)
{
  for (; *s != '\0'; s++, x += 6 * scale)
    {
      int c = (unsigned char)*s;

      if (c >= 'a' && c <= 'z')
        {
          c -= 'a' - 'A';
        }

      c = c == '`' ? 0x60 : (c < 0x20 || c > 0x5f) ? '?' : c;
      c -= 0x20;
      if (c >= g_oven_font_nchars)
        {
          continue;
        }

      for (int col = 0; col < 6; col++)
        {
          uint8_t bits = g_oven_font[c * 6 + col];

          for (int row = 0; row < 7; row++)
            {
              if (bits & (1 << row))
                {
                  fill(a, x + col * scale, y + row * scale, scale, scale);
                }
            }
        }
    }

  return x;
}

static int textf(struct app_s *a, int x, int y, int scale,
                 const char *fmt, ...) __attribute__((format(printf, 5, 6)));

static int textf(struct app_s *a, int x, int y, int scale,
                 const char *fmt, ...)
{
  char buf[160];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return text(a, x, y, scale, buf);
}

/****************************************************************************
 * Console
 ****************************************************************************/

static void con_put(struct app_s *a, const char *s, size_t n)
{
  for (size_t i = 0; i < n; i++)
    {
      char c = s[i];

      if (c == '\n')
        {
          a->con_head = (a->con_head + 1) % CON_LINES;
          a->con[a->con_head][0] = '\0';
          a->con_col = 0;
        }
      else if (c != '\r' && a->con_col < CON_COLS)
        {
          a->con[a->con_head][a->con_col++] = c;
          a->con[a->con_head][a->con_col] = '\0';
        }
    }
}

static void console(void *ctx, const char *s, size_t n)
{
  struct app_s *a = ctx;

  fwrite(s, 1, n, stdout);
  fflush(stdout);
  con_put(a, s, n);

  /* The pty is raw: add the CR the oven's console would send */

  if (a->pty >= 0)
    {
      for (size_t i = 0; i < n; i++)
        {
          if (s[i] == '\n')
            {
              (void)write(a->pty, "\r", 1);
            }

          (void)write(a->pty, &s[i], 1);
        }
    }
}

static void pty_open(struct app_s *a)
{
  struct termios t;

  a->pty = posix_openpt(O_RDWR | O_NOCTTY);
  if (a->pty < 0 || grantpt(a->pty) < 0 || unlockpt(a->pty) < 0)
    {
      a->pty = -1;
      return;
    }

  snprintf(a->pty_name, sizeof(a->pty_name), "%s", ptsname(a->pty));
  fcntl(a->pty, F_SETFL, O_NONBLOCK);

  /* Keep the slave open (no EIO while no tool is connected), raw like
   * a UART.
   */

  a->pty_slave = open(a->pty_name, O_RDWR | O_NOCTTY);
  if (a->pty_slave >= 0 && tcgetattr(a->pty_slave, &t) == 0)
    {
      cfmakeraw(&t);
      cfsetspeed(&t, B115200);
      tcsetattr(a->pty_slave, TCSANOW, &t);
    }
}

/* Collect characters into a line; echo like the NuttX console */

static void serial_in(struct app_s *a, char *buf, size_t *n, size_t sz,
                      char c, bool echo)
{
  if (c == '\r' || c == '\n')
    {
      if (echo)
        {
          (void)write(a->pty, "\r\n", 2);
        }

      if (*n > 0)
        {
          buf[*n] = '\0';
          con_put(a, "> ", 2);
          con_put(a, buf, *n);
          con_put(a, "\n", 1);
          sim_cli(&a->sim, buf);
          *n = 0;
        }
    }
  else if (c == 8 || c == 127)
    {
      if (*n > 0)
        {
          (*n)--;
          if (echo)
            {
              (void)write(a->pty, "\b \b", 3);
            }
        }
    }
  else if (*n < sz - 1 && c >= ' ')
    {
      buf[(*n)++] = c;
      if (echo)
        {
          (void)write(a->pty, &c, 1);
        }
    }
}

static void serial_poll(struct app_s *a)
{
  char buf[64];
  ssize_t r;

  while ((r = read(STDIN_FILENO, buf, sizeof(buf))) > 0)
    {
      for (ssize_t i = 0; i < r; i++)
        {
          serial_in(a, a->line, &a->nline, sizeof(a->line), buf[i], false);
        }
    }

  while (a->pty >= 0 && (r = read(a->pty, buf, sizeof(buf))) > 0)
    {
      for (ssize_t i = 0; i < r; i++)
        {
          serial_in(a, a->pline, &a->npline, sizeof(a->pline), buf[i], true);
        }
    }
}

/****************************************************************************
 * Buzzer
 ****************************************************************************/

static void audio_cb(void *ctx, Uint8 *stream, int len)
{
  struct app_s *a = ctx;
  int16_t *out = (int16_t *)stream;
  bool on = a->sim.buzzer && !a->muted && !a->paused;

  for (int i = 0; i < len / 2; i++)
    {
      a->phase += 1000.0 / AUDIO_RATE;
      if (a->phase >= 1.0)
        {
          a->phase -= 1.0;
        }

      out[i] = on ? (a->phase < 0.5 ? 2500 : -2500) : 0;
    }
}

static void audio_open(struct app_s *a)
{
  SDL_AudioSpec want;
  SDL_AudioSpec have;

  memset(&want, 0, sizeof(want));
  want.freq = AUDIO_RATE;
  want.format = AUDIO_S16SYS;
  want.channels = 1;
  want.samples = 512;
  want.callback = audio_cb;
  want.userdata = a;
  a->audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
  if (a->audio != 0)
    {
      SDL_PauseAudioDevice(a->audio, 0);
    }
}

/****************************************************************************
 * Window contents
 ****************************************************************************/

static bool lcd_px(const struct oven_ui_s *ui, int x, int y)
{
  return (ui->fb[y * OVEN_LCD_STRIDE + x / 8] >> (7 - x % 8)) & 1;
}

static void draw_lcd(struct app_s *a)
{
  const struct oven_ui_s *ui = &a->sim.ui;

  color(a, 40, 40, 44);
  fill(a, LCD_X - 14, LCD_Y - 14, OVEN_LCD_W * LCD_SCALE + 28,
       OVEN_LCD_H * LCD_SCALE + 28);
  color(a, 172, 192, 150);
  fill(a, LCD_X - 4, LCD_Y - 4, OVEN_LCD_W * LCD_SCALE + 8,
       OVEN_LCD_H * LCD_SCALE + 8);

  for (int y = 0; y < OVEN_LCD_H; y++)
    {
      for (int x = 0; x < OVEN_LCD_W; x++)
        {
          if (lcd_px(ui, x, y))
            {
              color(a, 28, 36, 30);
            }
          else
            {
              color(a, 160, 180, 140);
            }

          fill(a, LCD_X + x * LCD_SCALE, LCD_Y + y * LCD_SCALE,
               LCD_SCALE - 1, LCD_SCALE - 1);
        }
    }
}

static SDL_Rect button_rect(int i)
{
  SDL_Rect r;

  r.x = LCD_X + i * (BTN_W + BTN_GAP) + (i == 4 ? 10 : 0);
  r.y = BTN_Y;
  r.w = BTN_W;
  r.h = BTN_H;
  return r;
}

static void draw_buttons(struct app_s *a)
{
  for (int i = 0; i < 5; i++)
    {
      SDL_Rect r = button_rect(i);
      bool held = (a->sim.keys >> i) & 1;

      if (held)
        {
          color(a, 230, 230, 230);
        }
      else
        {
          color(a, 70, 72, 80);
        }

      SDL_RenderFillRect(a->ren, &r);
      color(a, 150, 150, 160);
      SDL_RenderDrawRect(a->ren, &r);
      if (held)
        {
          color(a, 20, 20, 20);
        }
      else
        {
          color(a, 235, 235, 235);
        }

      text(a, r.x + (BTN_W - (int)strlen(g_keynames[i]) * 18) / 2,
           r.y + 15, 3, g_keynames[i]);
    }
}

static void bar(struct app_s *a, int x, int y, const char *label, int pct,
                int r, int g, int b)
{
  color(a, 200, 200, 200);
  text(a, x, y + 3, 2, label);
  color(a, 50, 50, 56);
  fill(a, x + 84, y, 200, 18);
  color(a, r, g, b);
  fill(a, x + 84, y, pct * 2, 18);
  color(a, 200, 200, 200);
  textf(a, x + 294, y + 3, 2, "%3d%%", pct);
}

static void lamp(struct app_s *a, int x, int y, const char *label, bool on,
                 int r, int g, int b)
{
  if (on)
    {
      color(a, r, g, b);
    }
  else
    {
      color(a, 55, 55, 60);
    }

  fill(a, x, y, 18, 18);
  color(a, 200, 200, 200);
  text(a, x + 26, y + 3, 2, label);
}

static void draw_status(struct app_s *a)
{
  struct sim_s *s = &a->sim;
  struct oven_s *o = &s->oven;
  struct plant_s *pl = &s->plant;
  int x = LCD_X - 10;
  int y = BTN_Y + BTN_H + 22;
  char faults[96] = "";

  bar(a, x, y, "HEATER", o->safety.heat / 10, 230, 70, 50);
  bar(a, x, y + 24, "FAN", o->safety.fan / 10, 70, 140, 240);
  lamp(a, x + 380, y, "BUZZER", s->buzzer, 250, 220, 40);
  lamp(a, x + 380, y + 24, "SYS FAN", s->sysfan, 90, 220, 110);

  y += 56;
  color(a, 235, 235, 235);
  textf(a, x, y, 2, "MODE %s", oven_mode_name(o));
  for (int i = 0; i < OVEN_F_COUNT; i++)
    {
      if (o->safety.faults & (1 << i))
        {
          strncat(faults, oven_fault_name(i), sizeof(faults) - strlen(faults)
                  - 3);
          strcat(faults, ", ");
        }
    }

  if (faults[0] != '\0')
    {
      faults[strlen(faults) - 2] = '\0';
      color(a, 255, 90, 80);
      textf(a, x, y + 20, 2, "FAULT %.38s", faults);
    }

  /* Fault injection */

  y += 48;
  color(a, 140, 140, 150);
  text(a, x, y, 2, "INJECT (SHIFT+1-4 H F D R C W)");
  y += 20;
  color(a, 210, 210, 210);
  textf(a, x, y, 2, "TC1 %-5s TC2 %-5s TC3 %-5s TC4 %-5s",
        plant_tcfault_name(pl->tcfault[0]), plant_tcfault_name(pl->tcfault[1]),
        plant_tcfault_name(pl->tcfault[2]), plant_tcfault_name(pl->tcfault[3]));
  textf(a, x, y + 18, 2, "HEATER %-5s FAN %-4s DOOR %-6s",
        pl->heater_stuck ? "STUCK" : pl->heater_dead ? "DEAD" : "OK",
        pl->fan_dead ? "DEAD" : "OK", pl->door ? "OPEN" : "SHUT");
  textf(a, x, y + 36, 2, "READ %-4s CONTROL %-4s SUPERV %-4s",
        pl->read_fail ? "FAIL" : "OK", s->control_hang ? "HUNG" : "OK",
        s->supervisor_hang ? "HUNG" : "OK");

  /* Simulation */

  y += 62;
  color(a, 140, 140, 150);
  textf(a, x, y, 2, "%s X%d  T %02u:%02u:%02u  WDT RESETS %u",
        a->paused ? "PAUSED" : "SPEED", g_speeds[a->speed],
        (unsigned)(s->now_ms / 3600000), (unsigned)(s->now_ms / 60000 % 60),
        (unsigned)(s->now_ms / 1000 % 60), (unsigned)s->wdt_resets);
  textf(a, x, y + 18, 2, "%s %dTC  AMBIENT %.0f`  SERIAL %s",
        plant_source_name(pl->source), pl->ntc, pl->p.ambient,
        a->pty >= 0 ? a->pty_name : "-");
}

static int chart_y(double c, int y0, int h)
{
  return y0 + h - (int)lround(c * h / 300.0);
}

static void draw_chart(struct app_s *a)
{
  struct sim_s *s = &a->sim;
  int win = g_windows[a->window];
  double t1 = s->now_ms / 1000.0;
  double t0 = t1 > win ? t1 - win : 0;
  uint32_t first = s->nhist > SIM_HIST ? s->nhist - SIM_HIST : 0;
  int grid_s = win <= 300 ? 30 : win <= 900 ? 60 : win <= 1800 ? 300 : 600;

  t1 = t0 + win;

  color(a, 22, 24, 28);
  fill(a, CH_X, CH_Y, CH_W, CH_H);
  fill(a, CH_X, ST_Y, CH_W, ST_H);

  /* Grid: 50 C and the time steps */

  for (int c = 0; c <= 300; c += 50)
    {
      int y = chart_y(c, CH_Y, CH_H);

      color(a, 48, 52, 60);
      SDL_RenderDrawLine(a->ren, CH_X, y, CH_X + CH_W, y);
      color(a, 130, 130, 140);
      textf(a, CH_X - 40, y - 7, 2, "%3d", c);
    }

  for (int t = ((int)t0 / grid_s + 1) * grid_s; t < t1; t += grid_s)
    {
      int x = CH_X + (int)((t - t0) * CH_W / win);

      color(a, 48, 52, 60);
      SDL_RenderDrawLine(a->ren, x, CH_Y, x, CH_Y + CH_H);
      SDL_RenderDrawLine(a->ren, x, ST_Y, x, ST_Y + ST_H);
      color(a, 130, 130, 140);
      textf(a, x - 18, CH_Y + CH_H + 6, 2, "%d:%02d", t / 60, t % 60);
    }

  /* Traces.  One point per pixel column (the last sample in it). */

  int prev_x = -1;
  int py[8];
  bool pv[8] = { false };

  for (uint32_t i = first; i < s->nhist; i++)
    {
      const struct sim_sample_s *h = sim_sample(s, i);
      int x;
      double v[8];

      if (h == NULL || h->t < t0)
        {
          continue;
        }

      x = CH_X + (int)((h->t - t0) * CH_W / win);
      if (x == prev_x && i + 1 < s->nhist)
        {
          continue;
        }

      for (int k = 0; k < T962_NTC; k++)
        {
          v[k] = h->tc[k];
        }

      v[4] = h->sp;
      v[5] = h->pcb;
      v[6] = h->heat;
      v[7] = h->fan;

      for (int k = 0; k < 8; k++)
        {
          int y;

          if (isnan(v[k]))
            {
              pv[k] = false;
              continue;
            }

          y = k < 6 ? chart_y(v[k], CH_Y, CH_H) :
                      ST_Y + ST_H - 2 - (int)(v[k] * (ST_H - 4) / 100);
          y = y < CH_Y && k < 6 ? CH_Y : y;

          if (k < 4)
            {
              SDL_SetRenderDrawColor(a->ren, g_tc_color[k].r, g_tc_color[k].g,
                                     g_tc_color[k].b, 255);
            }
          else if (k == 4)
            {
              color(a, 240, 240, 240);
            }
          else if (k == 5)
            {
              color(a, 220, 90, 220);
            }
          else if (k == 6)
            {
              color(a, 230, 70, 50);
            }
          else
            {
              color(a, 70, 140, 240);
            }

          if (pv[k] && prev_x >= 0)
            {
              SDL_RenderDrawLine(a->ren, prev_x, py[k], x, y);
              if (k == 4)
                {
                  SDL_RenderDrawLine(a->ren, prev_x, py[k] + 1, x, y + 1);
                }
            }

          py[k] = y;
          pv[k] = true;
        }

      prev_x = x;
    }

  /* Legend with the latest values */

  const struct sim_sample_s *h = s->nhist ? sim_sample(s, s->nhist - 1) :
                                 NULL;
  int x = CH_X;

  if (h == NULL)
    {
      return;
    }

  for (int k = 0; k < T962_NTC; k++)
    {
      if (!(s->oven.temps.present & (1 << k)))
        {
          continue;
        }

      SDL_SetRenderDrawColor(a->ren, g_tc_color[k].r, g_tc_color[k].g,
                             g_tc_color[k].b, 255);
      x = isnan(h->tc[k]) ? textf(a, x, CH_Y - 22, 2, "TC%d ERR  ", k + 1)
                          : textf(a, x, CH_Y - 22, 2, "TC%d %.1f  ", k + 1,
                                  h->tc[k]);
    }

  color(a, 240, 240, 240);
  if (!isnan(h->sp))
    {
      x = textf(a, x, CH_Y - 22, 2, "SET %.0f  ", h->sp);
    }

  color(a, 220, 90, 220);
  textf(a, x, CH_Y - 22, 2, "PCB %.1f", h->pcb);
  color(a, 230, 70, 50);
  textf(a, CH_X + 6, ST_Y + 4, 2, "HEAT %d%%", h->heat);
  color(a, 70, 140, 240);
  textf(a, CH_X + 140, ST_Y + 4, 2, "FAN %d%%", h->fan);
  color(a, 130, 130, 140);
  textf(a, CH_X + CH_W - 300, ST_Y + 4, 2, "PEAK %.0f TAL %.0fS",
        s->stats.pcbpeak, s->stats.tal);
}

static void draw_console(struct app_s *a)
{
  int y = ST_Y + ST_H + 34;

  color(a, 16, 18, 20);
  fill(a, CH_X, y - 6, CH_W, WIN_H - y);
  color(a, 160, 220, 160);
  for (int i = 0; i < CON_LINES - 1; i++)
    {
      int line = (a->con_head + 2 + i) % CON_LINES;

      text(a, CH_X + 4, y + i * 10, 1, a->con[line]);
    }
}

static void draw(struct app_s *a)
{
  color(a, 32, 34, 40);
  SDL_RenderClear(a->ren);
  color(a, 200, 200, 210);
  text(a, LCD_X - 10, 12, 2, "T-962 HMI SIMULATOR");
  draw_lcd(a);
  draw_buttons(a);
  draw_status(a);
  draw_chart(a);
  draw_console(a);
  SDL_RenderPresent(a->ren);
}

static void screenshot(struct app_s *a)
{
  SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, WIN_W, WIN_H, 32,
                                                   SDL_PIXELFORMAT_ARGB8888);
  char name[64];

  if (sf == NULL)
    {
      return;
    }

  SDL_RenderReadPixels(a->ren, NULL, SDL_PIXELFORMAT_ARGB8888, sf->pixels,
                       sf->pitch);
  snprintf(name, sizeof(name), "t962-sim-%d.bmp", ++a->shots);
  SDL_SaveBMP(sf, name);
  SDL_FreeSurface(sf);
  printf("Saved %s\n", name);
}

/****************************************************************************
 * Input
 ****************************************************************************/

static uint8_t oven_key(SDL_Keycode k)
{
  switch (k)
    {
      case SDLK_F1:
      case SDLK_1:
        return OVEN_KEY_F1;

      case SDLK_F2:
      case SDLK_2:
        return OVEN_KEY_F2;

      case SDLK_F3:
      case SDLK_3:
        return OVEN_KEY_F3;

      case SDLK_F4:
      case SDLK_4:
        return OVEN_KEY_F4;

      case SDLK_s:
      case SDLK_SPACE:
      case SDLK_RETURN:
        return OVEN_KEY_S;

      default:
        return 0;
    }
}

static bool key_down(struct app_s *a, const SDL_KeyboardEvent *e)
{
  struct sim_s *s = &a->sim;
  struct plant_s *pl = &s->plant;
  SDL_Keycode k = e->keysym.sym;

  if ((e->keysym.mod & KMOD_SHIFT) && k >= SDLK_1 && k <= SDLK_4)
    {
      int i = k - SDLK_1;

      pl->tcfault[i] = (uint8_t)((pl->tcfault[i] + 1) % (TCF_STUCK + 1));
      return true;
    }

  if (!e->repeat)
    {
      a->kbd_keys |= oven_key(k);
    }

  switch (k)
    {
      case SDLK_ESCAPE:
        return false;

      case SDLK_PLUS:
      case SDLK_EQUALS:
      case SDLK_KP_PLUS:
        a->speed += a->speed < (int)(sizeof(g_speeds) / sizeof(int)) - 1;
        break;

      case SDLK_MINUS:
      case SDLK_KP_MINUS:
        a->speed -= a->speed > 0;
        break;

      case SDLK_p:
        a->paused = !a->paused;
        break;

      case SDLK_LEFTBRACKET:
        a->window -= a->window > 0;
        break;

      case SDLK_RIGHTBRACKET:
        a->window += a->window < (int)(sizeof(g_windows) / sizeof(int)) - 1;
        break;

      case SDLK_h:
        if (pl->heater_stuck)
          {
            pl->heater_stuck = false;
            pl->heater_dead = true;
          }
        else if (pl->heater_dead)
          {
            pl->heater_dead = false;
          }
        else
          {
            pl->heater_stuck = true;
          }
        break;

      case SDLK_f:
        pl->fan_dead = !pl->fan_dead;
        break;

      case SDLK_d:
        pl->door = !pl->door;
        break;

      case SDLK_r:
        pl->read_fail = !pl->read_fail;
        break;

      case SDLK_c:
        s->control_hang = !s->control_hang;
        break;

      case SDLK_w:
        s->supervisor_hang = !s->supervisor_hang;
        break;

      case SDLK_0:
        sim_reset_controller(s);
        break;

      case SDLK_m:
        a->muted = !a->muted;
        break;

      case SDLK_F12:
        screenshot(a);
        break;

      default:
        break;
    }

  return true;
}

static void mouse(struct app_s *a, int x, int y, bool down)
{
  a->mouse_keys = 0;
  if (!down)
    {
      return;
    }

  for (int i = 0; i < 5; i++)
    {
      SDL_Rect r = button_rect(i);
      SDL_Point p = { x, y };

      if (SDL_PointInRect(&p, &r))
        {
          a->mouse_keys = (uint8_t)(1 << i);
        }
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, char **argv)
{
  static const struct option opts[] =
  {
    { "sensor", required_argument, NULL, 's' },
    { "tc", required_argument, NULL, 'n' },
    { "eeprom", required_argument, NULL, 'E' },
    { "speed", required_argument, NULL, 'x' },
    { "pcb", no_argument, NULL, 'p' },
    { "legacy-eeprom", no_argument, NULL, 'L' },
    { "shot", required_argument, NULL, 'o' },
    { NULL, 0, NULL, 0 }
  };

  struct app_s *a = &g_app;
  uint8_t src = T962_TC_MAX31855;
  int ntc = 2;
  const char *eeprom = NULL;
  bool pcb = false;
  bool legacy = false;
  bool run = true;
  const char *lines[64];
  int nlines = 0;
  const char *shot = NULL;
  Uint32 last;
  int c;

  while ((c = getopt_long(argc, argv, "s:n:E:x:pLe:", opts, NULL)) != -1)
    {
      switch (c)
        {
          case 's':
            src = strcmp(optarg, "analog") == 0 ? T962_TC_ANALOG :
                  strcmp(optarg, "max31850") == 0 ? T962_TC_MAX31850 :
                  T962_TC_MAX31855;
            break;

          case 'n':
            ntc = atoi(optarg);
            break;

          case 'E':
            eeprom = optarg;
            break;

          case 'x':
            for (int i = 0; i < (int)(sizeof(g_speeds) / sizeof(int)); i++)
              {
                if (g_speeds[i] <= atoi(optarg))
                  {
                    a->speed = i;
                  }
              }
            break;

          case 'p':
            pcb = true;
            break;

          case 'L':
            legacy = true;
            break;

          case 'e':
            if (nlines < 64)
              {
                lines[nlines++] = optarg;
              }
            break;

          case 'o':
            shot = optarg;
            break;

          default:
            fprintf(stderr, "usage: %s [-s analog|max31850|max31855] "
                            "[-n tcs] [-E eeprom.bin] [-x speed] [--pcb] "
                            "[--legacy-eeprom]\n", argv[0]);
            return 2;
        }
    }

  a->pty = -1;
  a->pty_slave = -1;
  a->window = 2;
  pty_open(a);
  fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);

  a->sim.console = console;
  a->sim.console_ctx = a;
  sim_init(&a->sim, src, (uint8_t)ntc, eeprom);
  a->sim.plant.tc3_pcb = pcb;
  if (legacy)
    {
      sim_eeprom_legacy(&a->sim);
      sim_reset_controller(&a->sim);
    }

  if (nlines > 0)
    {
      struct script_s sc;

      script_init(&sc, &a->sim, "-e");
      for (int i = 0; i < nlines; i++)
        {
          script_line(&sc, lines[i]);
        }

      script_free(&sc);
    }

  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0 &&
      SDL_Init(SDL_INIT_VIDEO) < 0)
    {
      fprintf(stderr, "SDL: %s\n", SDL_GetError());
      return 1;
    }

  a->win = SDL_CreateWindow("T-962 HMI simulator", SDL_WINDOWPOS_CENTERED,
                            SDL_WINDOWPOS_CENTERED, WIN_W, WIN_H,
                            SDL_WINDOW_RESIZABLE);
  a->ren = a->win ? SDL_CreateRenderer(a->win, -1,
                                       SDL_RENDERER_PRESENTVSYNC) : NULL;
  if (a->ren == NULL)
    {
      fprintf(stderr, "SDL: %s\n", SDL_GetError());
      return 1;
    }

  SDL_RenderSetLogicalSize(a->ren, WIN_W, WIN_H);
  audio_open(a);

  printf("T-962 HMI simulator: %s, %d thermocouple(s)\n",
         plant_source_name(src), a->sim.plant.ntc);
  if (a->pty >= 0)
    {
      printf("Serial console: type here, or connect to %s\n", a->pty_name);
    }

  printf("Type help for the oven's commands.\n");

  if (shot != NULL)
    {
      SDL_Surface *sf;

      draw(a);
      sf = SDL_CreateRGBSurfaceWithFormat(0, WIN_W, WIN_H, 32,
                                          SDL_PIXELFORMAT_ARGB8888);
      SDL_RenderReadPixels(a->ren, NULL, SDL_PIXELFORMAT_ARGB8888,
                           sf->pixels, sf->pitch);
      SDL_SaveBMP(sf, shot);
      SDL_FreeSurface(sf);
      SDL_Quit();
      return 0;
    }

  last = SDL_GetTicks();
  while (run)
    {
      SDL_Event e;
      Uint32 now;
      uint32_t step;

      while (SDL_PollEvent(&e))
        {
          switch (e.type)
            {
              case SDL_QUIT:
                run = false;
                break;

              case SDL_KEYDOWN:
                run = key_down(a, &e.key);
                break;

              case SDL_KEYUP:
                a->kbd_keys &= (uint8_t)~oven_key(e.key.keysym.sym);
                break;

              case SDL_MOUSEBUTTONDOWN:
              case SDL_MOUSEBUTTONUP:
                mouse(a, e.button.x, e.button.y,
                      e.type == SDL_MOUSEBUTTONDOWN);
                break;

              default:
                break;
            }
        }

      serial_poll(a);
      a->sim.keys = a->kbd_keys | a->mouse_keys;

      now = SDL_GetTicks();
      step = (now - last) * (uint32_t)g_speeds[a->speed];
      last = now;
      if (!a->paused)
        {
          sim_run(&a->sim, step > 5000 ? 5000 : step);
        }

      draw(a);
    }

  if (a->audio != 0)
    {
      SDL_CloseAudioDevice(a->audio);
    }

  SDL_Quit();
  sim_free(&a->sim);
  return 0;
}

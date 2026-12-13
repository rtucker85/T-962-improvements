/****************************************************************************
 * test/sim/main_nxsim.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * t962-nxsim: runs the real NuttX oven firmware (the 'oven' config of
 * boards/t962sim, built by 'make sim' in firmware/) and simulates the oven
 * around it.  The firmware's devices talk to this program over a pseudo
 * terminal (boards/t962sim/src/t962sim_devices.c); its console is another.
 * The thermal model and the EEPROM live here, so when the watchdog resets
 * the controller (the process exits and is started again) the oven stays
 * hot and the settings stay saved.
 *
 *   t962-nxsim [options] [nuttx] [scenario.t962 ...]
 *
 * nuttx defaults to firmware/build/sim/nuttx/nuttx.
 *     -x <ratio>   NuttX time per real time, percent (default 2000: 20x)
 *     -s <src>     analog | max31850 | max31855 (default max31855)
 *     -n <tcs>     thermocouples fitted (default 2)
 *     -E <file>    keep the EEPROM in this file
 *     -v           echo the console
 *     -q           only the summary
 *
 * With no scenario it is interactive: lines go to the oven's console,
 * and lines starting with '!' are scenario commands (!press S, !inject
 * tc1 open, !lcd, !wait 10).
 *
 * Scenario commands, as for t962-simh where they mean the same thing:
 *   sensor <src> [n]  ds18b20 on|off  tc3 pcb|tray  ambient <C>
 *   param <name> <v>  preheat <C>  eeprom blank|legacy      (before boot)
 *   wait <s>  cli <line>  press <key> [s]  mark  lcd  echo <text>
 *   inject tc1..4 none|open|short|loose|comm|stuck
 *   inject heater|fan|door|read <state>
 *   waitfor <check> <timeout s>      expect <check>
 * checks:
 *   mode <MODE>  fault <NAME>  nofault  console <text>
 *   <value> <op> <number>, values: temp setpoint profile heat fan pcb
 *     peak buzzer sysfan wdt boots frames
 *
 * heat and fan are what /dev/pwm0 was last told, not what the
 * application thinks it asked for.
 *
 ****************************************************************************/

#define _GNU_SOURCE

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "plant.h"
#include "script.h"
#include "sim.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define EXIT_WATCHDOG   42          /* boards/t962sim/src/t962sim.h */
#define STEP_MS         10
#define SILENT_WALL_S   15          /* No link traffic: give up */
#define BOOT_WAIT_MS    5000        /* NuttX ms to reach the prompt */
#define MAXTOK          16

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct nx_s
{
  const char *elf;
  int ratio;
  bool verbose;
  bool quiet;

  struct plant_s plant;
  uint8_t eeprom[OVEN_NV_SIZE];
  const char *eeprom_path;

  /* The controller process */

  pid_t pid;
  int con;                          /* Console pty master */
  int link;                         /* Device link pty, -1 until known */
  bool ready;                       /* Prompt seen this boot */
  int boots;
  int wdt_resets;
  bool wdt_pending;                 /* Next boot follows a watchdog reset */
  int bad_exit;                     /* Exit status if it died otherwise */

  /* Time: NuttX ms since its boot, plus the time of earlier boots */

  uint64_t base_ms;
  uint32_t boot_ms;
  uint64_t now_ms;
  time_t last_traffic;

  /* What the devices were told */

  uint16_t heat;                    /* permille */
  uint16_t fan;
  bool buzzer;
  bool sysfan;
  uint8_t keys;
  uint8_t lcd[OVEN_LCD_SIZE];
  int frames;
  double peak;

  /* I/O buffers */

  char conbuf[4096];
  size_t ncon;
  char linkbuf[8192];
  size_t nlink;

  char status[256];                 /* Last "status ..." line */
  unsigned status_seq;
};

struct run_s
{
  struct nx_s *nx;
  const char *name;
  int line;
  int checks;
  int failures;
  bool started;
  char *capture;                    /* Console since "mark" */
  size_t ncap;
  size_t szcap;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct run_s *g_run;         /* Gets console text */

/****************************************************************************
 * Console capture
 ****************************************************************************/

static void capture(struct run_s *r, const char *s, size_t n)
{
  if (r == NULL)
    {
      return;
    }

  if (r->ncap + n + 1 > r->szcap)
    {
      size_t sz = (r->ncap + n + 1) * 2;
      char *p = realloc(r->capture, sz);

      if (p == NULL)
        {
          return;
        }

      r->capture = p;
      r->szcap = sz;
    }

  memcpy(r->capture + r->ncap, s, n);
  r->ncap += n;
  r->capture[r->ncap] = '\0';
}

/****************************************************************************
 * The controller process
 ****************************************************************************/

static void nx_launch(struct nx_s *nx)
{
  char ratio[32];
  int slave;
  struct termios tio;

  if (openpty(&nx->con, &slave, NULL, NULL, NULL) < 0)
    {
      perror("openpty");
      exit(2);
    }

  tcgetattr(slave, &tio);
  cfmakeraw(&tio);
  tcsetattr(slave, TCSANOW, &tio);

  snprintf(ratio, sizeof(ratio), "--sim-rt-ratio=%d", nx->ratio);

  nx->pid = fork();
  if (nx->pid < 0)
    {
      perror("fork");
      exit(2);
    }

  if (nx->pid == 0)
    {
      setsid();
      dup2(slave, 0);
      dup2(slave, 1);
      dup2(slave, 2);
      close(slave);
      close(nx->con);
      execl(nx->elf, nx->elf, ratio, (char *)NULL);
      perror(nx->elf);
      _exit(127);
    }

  close(slave);
  fcntl(nx->con, F_SETFL, O_NONBLOCK);

  nx->link = -1;
  nx->ready = false;
  nx->boot_ms = 0;
  nx->base_ms = nx->now_ms;
  nx->ncon = 0;
  nx->nlink = 0;
  nx->heat = 0;                     /* Outputs are off from reset */
  nx->fan = 0;
  nx->buzzer = false;
  nx->sysfan = false;
  nx->boots++;
  nx->last_traffic = time(NULL);
}

static void nx_close(struct nx_s *nx)
{
  if (nx->con >= 0)
    {
      close(nx->con);
      nx->con = -1;
    }

  if (nx->link >= 0)
    {
      close(nx->link);
      nx->link = -1;
    }
}

static void nx_kill(struct nx_s *nx)
{
  if (nx->pid > 0)
    {
      kill(nx->pid, SIGKILL);
      waitpid(nx->pid, NULL, 0);
      nx->pid = 0;
    }

  nx_close(nx);
}

static void open_link(struct nx_s *nx, const char *path)
{
  struct termios tio;

  nx->link = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (nx->link < 0)
    {
      fprintf(stderr, "nxsim: cannot open %s: %s\n", path, strerror(errno));
      return;
    }

  tcgetattr(nx->link, &tio);
  cfmakeraw(&tio);
  tcsetattr(nx->link, TCSANOW, &tio);
}

/* Advance the oven model to NuttX time ms (of this boot) */

static void advance(struct nx_s *nx, uint32_t ms)
{
  struct plant_s *pl = &nx->plant;

  if ((int32_t)(ms - nx->boot_ms) <= 0)
    {
      return;
    }

  pl->heat = nx->heat / 1000.0;
  pl->fan = nx->fan / 1000.0;

  while ((int32_t)(ms - nx->boot_ms) > 0)
    {
      uint32_t step = ms - nx->boot_ms < STEP_MS ? ms - nx->boot_ms :
                      STEP_MS;

      plant_step(pl, step / 1000.0);
      nx->boot_ms += step;

      for (int i = 0; i < pl->ntc; i++)
        {
          if (pl->tc[i] > nx->peak)
            {
              nx->peak = pl->tc[i];
            }
        }
    }

  nx->now_ms = nx->base_ms + nx->boot_ms;
}

static void eeprom_save(struct nx_s *nx)
{
  FILE *f;

  if (nx->eeprom_path == NULL)
    {
      return;
    }

  f = fopen(nx->eeprom_path, "wb");
  if (f != NULL)
    {
      fwrite(nx->eeprom, 1, sizeof(nx->eeprom), f);
      fclose(f);
    }
}

static int unhex(int c)
{
  return c >= '0' && c <= '9' ? c - '0' :
         c >= 'a' && c <= 'f' ? c - 'a' + 10 :
         c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void reply(struct nx_s *nx, const char *fmt, ...)
{
  char buf[1024];
  va_list ap;
  int n;
  int off = 0;

  buf[0] = '=';
  va_start(ap, fmt);
  n = vsnprintf(buf + 1, sizeof(buf) - 2, fmt, ap) + 1;
  va_end(ap);
  if (n > (int)sizeof(buf) - 2)
    {
      n = sizeof(buf) - 2;
    }

  buf[n++] = '\n';

  while (off < n)
    {
      ssize_t w = write(nx->link, buf + off, n - off);

      if (w > 0)
        {
          off += w;
        }
      else if (w < 0 && errno != EAGAIN)
        {
          return;
        }
    }
}

static void request(struct nx_s *nx, char *line)
{
  char *p = line + 1;
  uint32_t ms = (uint32_t)strtoul(p, &p, 10);
  char cmd;

  while (*p == ' ')
    {
      p++;
    }

  cmd = *p ? *p++ : 0;
  advance(nx, ms);

  switch (cmd)
    {
      case 'H':
        reply(nx, "OK %s", nx->wdt_pending ? "watchdog" : "power");
        nx->wdt_pending = false;
        break;

      case 'T':
        {
          struct t962_temp_s t;
          int rc = plant_read(&nx->plant, &t);
          char buf[256];
          int n = snprintf(buf, sizeof(buf), "%d", rc);

          for (int i = 0; i < T962_NTC; i++)
            {
              n += snprintf(buf + n, sizeof(buf) - n, " %u %u %d %d",
                            t.tc[i].source, t.tc[i].fault, t.tc[i].hot,
                            t.tc[i].cold);
            }

          snprintf(buf + n, sizeof(buf) - n, " %d %u", t.ds18b20, t.seq);
          reply(nx, "%s", buf);
        }
        break;

      case 'K':
        reply(nx, "%u", nx->keys);
        break;

      case 'O':
        nx->heat = (uint16_t)strtoul(p, &p, 10);
        nx->fan = (uint16_t)strtoul(p, &p, 10);
        reply(nx, "OK");
        break;

      case 'G':
        {
          char name[16];
          int v;

          if (sscanf(p, "%15s %d", name, &v) == 2)
            {
              if (strcmp(name, "buzzer") == 0)
                {
                  nx->buzzer = v != 0;
                }
              else if (strcmp(name, "sysfan") == 0)
                {
                  nx->sysfan = v != 0;
                }
            }

          reply(nx, "OK");
        }
        break;

      case 'R':
        {
          unsigned long off = strtoul(p, &p, 10);
          unsigned long len = strtoul(p, &p, 10);
          char buf[2 * OVEN_NV_SIZE + 1];

          if (off + len > OVEN_NV_SIZE)
            {
              reply(nx, "ERR");
              break;
            }

          for (unsigned long i = 0; i < len; i++)
            {
              sprintf(buf + 2 * i, "%02x", nx->eeprom[off + i]);
            }

          buf[2 * len] = '\0';
          reply(nx, "%s", buf);
        }
        break;

      case 'E':
        {
          unsigned long off = strtoul(p, &p, 10);

          while (*p == ' ')
            {
              p++;
            }

          for (; unhex(p[0]) >= 0 && unhex(p[1]) >= 0 && off < OVEN_NV_SIZE;
               p += 2, off++)
            {
              nx->eeprom[off] = (uint8_t)(unhex(p[0]) << 4 | unhex(p[1]));
            }

          eeprom_save(nx);
          reply(nx, "OK");
        }
        break;

      case 'L':
        while (*p == ' ')
          {
            p++;
          }

        for (int i = 0; i < OVEN_LCD_SIZE && unhex(p[0]) >= 0 &&
                        unhex(p[1]) >= 0; i++, p += 2)
          {
            nx->lcd[i] = (uint8_t)(unhex(p[0]) << 4 | unhex(p[1]));
          }

        nx->frames++;
        reply(nx, "OK");
        break;

      default:
        reply(nx, "ERR");
        break;
    }
}

static void console_line(struct nx_s *nx, char *line)
{
  const char *pty = strstr(line, "connected to pseudotty: ");

  if (pty != NULL && nx->link < 0)
    {
      char path[64];

      snprintf(path, sizeof(path), "%s", pty + 24);
      path[strcspn(path, "\r\n ")] = '\0';
      open_link(nx, path);
      return;
    }

  /* A reply can follow the prompt on its line when nothing echoes */

  while (strncmp(line, "> ", 2) == 0)
    {
      line += 2;
    }

  if (strncmp(line, "status ", 7) == 0)
    {
      snprintf(nx->status, sizeof(nx->status), "%.255s", line);
      nx->status_seq++;
    }

  if (strstr(line, "Type help") != NULL)
    {
      nx->ready = true;
    }
}

/* Service both ptys for up to wait_ms of real time.  Returns false if
 * the controller died other than by the watchdog.
 */

static bool nx_poll(struct nx_s *nx, int wait_ms)
{
  struct pollfd fds[2];
  int nfds = 0;
  int status;

  fds[nfds].fd = nx->con;
  fds[nfds++].events = POLLIN;
  if (nx->link >= 0)
    {
      fds[nfds].fd = nx->link;
      fds[nfds++].events = POLLIN;
    }

  poll(fds, nfds, wait_ms);

  /* Console */

  for (; ; )
    {
      ssize_t n = read(nx->con, nx->conbuf + nx->ncon,
                       sizeof(nx->conbuf) - 1 - nx->ncon);
      char *nl;

      if (n <= 0)
        {
          break;
        }

      if (nx->verbose)
        {
          fwrite(nx->conbuf + nx->ncon, 1, n, stdout);
          fflush(stdout);
        }

      capture(g_run, nx->conbuf + nx->ncon, n);
      nx->ncon += n;
      nx->conbuf[nx->ncon] = '\0';

      while ((nl = strchr(nx->conbuf, '\n')) != NULL)
        {
          *nl = '\0';
          console_line(nx, nx->conbuf);
          nx->ncon -= nl + 1 - nx->conbuf;
          memmove(nx->conbuf, nl + 1, nx->ncon + 1);
        }

      if (nx->ncon == sizeof(nx->conbuf) - 1)
        {
          nx->ncon = 0;
        }
    }

  /* Device link */

  while (nx->link >= 0)
    {
      ssize_t n = read(nx->link, nx->linkbuf + nx->nlink,
                       sizeof(nx->linkbuf) - 1 - nx->nlink);
      char *nl;

      if (n <= 0)
        {
          break;
        }

      nx->last_traffic = time(NULL);
      nx->nlink += n;
      nx->linkbuf[nx->nlink] = '\0';

      while ((nl = strchr(nx->linkbuf, '\n')) != NULL)
        {
          *nl = '\0';
          if (nx->linkbuf[0] == '@')
            {
              request(nx, nx->linkbuf);
            }

          nx->nlink -= nl + 1 - nx->linkbuf;
          memmove(nx->linkbuf, nl + 1, nx->nlink + 1);
        }

      if (nx->nlink == sizeof(nx->linkbuf) - 1)
        {
          nx->nlink = 0;
        }
    }

  /* Did it reset? */

  if (waitpid(nx->pid, &status, WNOHANG) == nx->pid)
    {
      nx->pid = 0;
      nx_close(nx);

      if (WIFEXITED(status) && WEXITSTATUS(status) == EXIT_WATCHDOG)
        {
          nx->wdt_resets++;
          nx->wdt_pending = true;
          if (!nx->quiet)
            {
              fprintf(stderr, "[%8.2f] nxsim: watchdog reset\n",
                      nx->now_ms / 1000.0);
            }

          nx_launch(nx);
          return true;
        }

      nx->bad_exit = WIFEXITED(status) ? WEXITSTATUS(status) :
                     128 + WTERMSIG(status);
      return false;
    }

  if (time(NULL) - nx->last_traffic > SILENT_WALL_S)
    {
      fprintf(stderr, "nxsim: controller silent for %d s\n", SILENT_WALL_S);
      nx->bad_exit = -1;
      return false;
    }

  return true;
}

/* Run until NuttX time reaches 'until' (simulated ms) */

static bool nx_run_until(struct nx_s *nx, uint64_t until)
{
  while (nx->now_ms < until)
    {
      if (!nx_poll(nx, 20))
        {
          return false;
        }
    }

  return true;
}

static bool nx_wait_ready(struct nx_s *nx)
{
  uint64_t end = nx->now_ms + BOOT_WAIT_MS;

  while (!nx->ready)
    {
      if (!nx_poll(nx, 20) || (nx->link >= 0 && nx->now_ms > end))
        {
          return nx->ready;
        }
    }

  return true;
}

static void nx_cli(struct nx_s *nx, const char *line)
{
  size_t n = strlen(line);

  nx_wait_ready(nx);
  if (write(nx->con, line, n) < 0 || write(nx->con, "\r", 1) < 0)
    {
      fprintf(stderr, "nxsim: console write failed\n");
    }
}

/* Ask the firmware for its status line; false if it does not answer */

static bool nx_status(struct nx_s *nx)
{
  unsigned seq = nx->status_seq;
  uint64_t end;

  nx_cli(nx, "status");
  end = nx->now_ms + 3000;
  while (nx->status_seq == seq)
    {
      if (!nx_poll(nx, 20) || nx->now_ms > end)
        {
          return false;
        }
    }

  return true;
}

static bool status_field(const struct nx_s *nx, const char *key, char *out,
                         size_t len)
{
  char pat[24];
  const char *p;

  snprintf(pat, sizeof(pat), " %s=", key);
  p = strstr(nx->status, pat);
  if (p == NULL)
    {
      return false;
    }

  p += strlen(pat);
  snprintf(out, len, "%.*s", (int)strcspn(p, " \r\n"), p);
  return true;
}

/****************************************************************************
 * Scenarios
 ****************************************************************************/

static void fail(struct run_s *r, const char *fmt, ...)
{
  va_list ap;

  fprintf(stderr, "%s:%d: FAIL at t=%.2fs: ", r->name, r->line,
          r->nx->now_ms / 1000.0);
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fprintf(stderr, "\n");
  r->failures++;
}

static int split(char *s, char **tok)
{
  int n = 0;

  while (n < MAXTOK)
    {
      while (isspace((unsigned char)*s))
        {
          s++;
        }

      if (*s == '\0' || *s == '#')
        {
          break;
        }

      tok[n++] = s;
      while (*s && !isspace((unsigned char)*s))
        {
          s++;
        }

      if (*s)
        {
          *s++ = '\0';
        }
    }

  return n;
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

static uint8_t source(const char *name)
{
  return strcmp(name, "analog") == 0 ? T962_TC_ANALOG :
         strcmp(name, "max31850") == 0 ? T962_TC_MAX31850 :
         strcmp(name, "max31855") == 0 ? T962_TC_MAX31855 : T962_TC_NONE;
}

static int inject(struct nx_s *nx, const char *what, const char *state)
{
  struct plant_s *pl = &nx->plant;

  if (strncmp(what, "tc", 2) == 0 && what[2] >= '1' && what[2] <= '4')
    {
      for (uint8_t f = TCF_NONE; f <= TCF_STUCK; f++)
        {
          if (strcmp(state, plant_tcfault_name(f)) == 0 ||
              (f == TCF_NONE && strcmp(state, "ok") == 0))
            {
              pl->tcfault[what[2] - '1'] = f;
              return 0;
            }
        }

      return -1;
    }

  if (strcmp(what, "heater") == 0)
    {
      pl->heater_stuck = strcmp(state, "stuck") == 0;
      pl->heater_dead = strcmp(state, "dead") == 0;
      return 0;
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

  return -1;
}

static bool value(struct run_s *r, const char *name, double *v)
{
  struct nx_s *nx = r->nx;
  char buf[32];

  if (strcmp(name, "temp") == 0 || strcmp(name, "setpoint") == 0 ||
      strcmp(name, "profile") == 0)
    {
      const char *key = name[0] == 't' ? "temp" :
                        name[0] == 's' ? "set" : "profile";

      if (!nx_status(nx) || !status_field(nx, key, buf, sizeof(buf)))
        {
          *v = NAN;
          return true;
        }

      *v = strcmp(buf, "--") == 0 ? NAN : atof(buf);
      return true;
    }

  *v = strcmp(name, "heat") == 0 ? nx->heat / 10.0 :
       strcmp(name, "fan") == 0 ? nx->fan / 10.0 :
       strcmp(name, "pcb") == 0 ? nx->plant.t[2] :
       strcmp(name, "peak") == 0 ? nx->peak :
       strcmp(name, "buzzer") == 0 ? nx->buzzer :
       strcmp(name, "sysfan") == 0 ? nx->sysfan :
       strcmp(name, "wdt") == 0 ? nx->wdt_resets :
       strcmp(name, "boots") == 0 ? nx->boots :
       strcmp(name, "frames") == 0 ? nx->frames : NAN;

  return !isnan(*v);
}

static bool compare(double a, const char *op, double b, bool *ok)
{
  *ok = strcmp(op, "<") == 0 ? a < b :
        strcmp(op, "<=") == 0 ? a <= b :
        strcmp(op, ">") == 0 ? a > b :
        strcmp(op, ">=") == 0 ? a >= b :
        strcmp(op, "==") == 0 ? fabs(a - b) < 1e-6 :
        strcmp(op, "!=") == 0 ? fabs(a - b) >= 1e-6 : false;

  return strstr("< <= > >= == !=", op) != NULL;
}

/* 1 pass, 0 fail, -1 syntax */

static int check(struct run_s *r, char **tok, int n, char *desc, size_t len)
{
  struct nx_s *nx = r->nx;
  char buf[96];
  double v;
  bool ok;

  if (n == 2 && strcmp(tok[0], "mode") == 0)
    {
      if (!nx_status(nx) || !status_field(nx, "mode", buf, sizeof(buf)))
        {
          snprintf(desc, len, "no status");
          return 0;
        }

      snprintf(desc, len, "mode %s", buf);
      return strcasecmp(buf, tok[1]) == 0;
    }

  if ((n == 2 && strcmp(tok[0], "fault") == 0) ||
      (n == 1 && strcmp(tok[0], "nofault") == 0))
    {
      if (!nx_status(nx) || !status_field(nx, "faults", buf, sizeof(buf)))
        {
          snprintf(desc, len, "no status");
          return 0;
        }

      snprintf(desc, len, "faults %s", buf);
      if (n == 1)
        {
          return strcmp(buf, "NONE") == 0;
        }

      for (char *f = strtok(buf, ","); f != NULL; f = strtok(NULL, ","))
        {
          if (strcasecmp(f, tok[1]) == 0)
            {
              return 1;
            }
        }

      return 0;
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
      return r->capture != NULL && strstr(r->capture, want) != NULL;
    }

  if (n == 3 && compare(0, tok[1], 0, &ok))
    {
      if (!value(r, tok[0], &v))
        {
          return -1;
        }

      compare(v, tok[1], atof(tok[2]), &ok);
      snprintf(desc, len, "%s = %.2f", tok[0], v);
      return ok;
    }

  return -1;
}

static void lcd_print(struct nx_s *nx)
{
  struct oven_ui_s ui;

  memset(&ui, 0, sizeof(ui));
  ui.fb = nx->lcd;
  script_lcd_print(&ui, stdout);
}

static void boot(struct run_s *r)
{
  if (!r->started)
    {
      r->started = true;
      nx_launch(r->nx);
    }
}

static bool run_for(struct run_s *r, double secs)
{
  boot(r);
  if (!nx_run_until(r->nx, r->nx->now_ms + (uint64_t)llround(secs * 1000)))
    {
      fail(r, "controller exited (status %d)", r->nx->bad_exit);
      return false;
    }

  return true;
}

/* Returns -1 to abandon the scenario */

static int run_line(struct run_s *r, const char *raw)
{
  struct nx_s *nx = r->nx;
  char text[512];
  char line[512];
  char *tok[MAXTOK];
  char desc[160];
  int n;

  r->line++;
  snprintf(text, sizeof(text), "%s", raw);
  text[strcspn(text, "\r\n")] = '\0';
  snprintf(line, sizeof(line), "%s", text);
  n = split(line, tok);
  if (n == 0)
    {
      return 0;
    }

  /* Setup, before the controller starts */

  if (strcmp(tok[0], "sensor") == 0 && n >= 2 && !r->started &&
      source(tok[1]) != T962_TC_NONE)
    {
      double amb = nx->plant.p.ambient;

      plant_init(&nx->plant, source(tok[1]),
                 (uint8_t)(n >= 3 ? atoi(tok[2]) : 2));
      nx->plant.p.ambient = amb;
      plant_reset_temps(&nx->plant, amb);
      return 0;
    }

  if (strcmp(tok[0], "eeprom") == 0 && n == 2 && !r->started)
    {
      if (strcmp(tok[1], "blank") == 0)
        {
          memset(nx->eeprom, 0xff, sizeof(nx->eeprom));
        }
      else if (strcmp(tok[1], "legacy") == 0)
        {
          struct sim_s *s = calloc(1, sizeof(*s));

          sim_init(s, T962_TC_MAX31855, 2, NULL);
          sim_eeprom_legacy(s);
          memcpy(nx->eeprom, s->eeprom, sizeof(nx->eeprom));
          sim_free(s);
          free(s);
        }

      return 0;
    }

  if (strcmp(tok[0], "ds18b20") == 0 && n == 2)
    {
      nx->plant.ds18b20 = strcmp(tok[1], "on") == 0;
      return 0;
    }

  if (strcmp(tok[0], "tc3") == 0 && n == 2)
    {
      nx->plant.tc3_pcb = strcmp(tok[1], "pcb") == 0;
      return 0;
    }

  if (strcmp(tok[0], "ambient") == 0 && n == 2)
    {
      nx->plant.p.ambient = atof(tok[1]);
      if (!r->started)
        {
          plant_reset_temps(&nx->plant, nx->plant.p.ambient);
        }

      return 0;
    }

  if (strcmp(tok[0], "param") == 0 && n == 3)
    {
      return plant_param(&nx->plant, tok[1], atof(tok[2])) < 0 ?
             (fail(r, "unknown parameter %s", tok[1]), 0) : 0;
    }

  if (strcmp(tok[0], "preheat") == 0 && n == 2)
    {
      plant_reset_temps(&nx->plant, atof(tok[1]));
      return 0;
    }

  /* Running */

  if (strcmp(tok[0], "wait") == 0 && n == 2)
    {
      return run_for(r, atof(tok[1])) ? 0 : -1;
    }

  if (strcmp(tok[0], "cli") == 0 && n >= 2)
    {
      boot(r);
      nx_cli(nx, text + (tok[1] - line));
      return run_for(r, 0.05) ? 0 : -1;
    }

  if (strcmp(tok[0], "press") == 0 && n >= 2)
    {
      uint8_t k = key_bit(tok[1]);

      if (k == 0)
        {
          goto syntax;
        }

      boot(r);
      nx_wait_ready(nx);
      nx->keys |= k;
      if (!run_for(r, n >= 3 ? atof(tok[2]) : 0.2))
        {
          return -1;
        }

      nx->keys &= (uint8_t)~k;
      return run_for(r, 0.1) ? 0 : -1;
    }

  if (strcmp(tok[0], "inject") == 0 && n == 3)
    {
      if (inject(nx, tok[1], tok[2]) < 0)
        {
          goto syntax;
        }

      return 0;
    }

  if (strcmp(tok[0], "mark") == 0)
    {
      r->ncap = 0;
      if (r->capture != NULL)
        {
          r->capture[0] = '\0';
        }

      return 0;
    }

  if (strcmp(tok[0], "lcd") == 0)
    {
      lcd_print(nx);
      return 0;
    }

  if (strcmp(tok[0], "echo") == 0)
    {
      if (!nx->quiet)
        {
          printf("%s\n", text + (n > 1 ? tok[1] - line : 4));
        }

      return 0;
    }

  if (strcmp(tok[0], "waitfor") == 0 && n >= 3)
    {
      uint64_t end;

      boot(r);
      end = nx->now_ms + (uint64_t)(atof(tok[n - 1]) * 1000.0);
      r->checks++;
      for (; ; )
        {
          int c = check(r, tok + 1, n - 2, desc, sizeof(desc));

          if (c < 0)
            {
              goto syntax;
            }

          if (c > 0)
            {
              return 0;
            }

          if (nx->now_ms >= end)
            {
              fail(r, "waitfor timed out (%s)", desc);
              return 0;
            }

          if (!run_for(r, 0.25))
            {
              return -1;
            }
        }
    }

  if (strcmp(tok[0], "expect") == 0 && n >= 2)
    {
      int c;

      boot(r);
      r->checks++;
      c = check(r, tok + 1, n - 1, desc, sizeof(desc));
      if (c < 0)
        {
          goto syntax;
        }

      if (c == 0)
        {
          fail(r, "expected %s, got %s", text + (tok[1] - line), desc);
        }

      return 0;
    }

syntax:
  fail(r, "cannot understand: %s", text);
  return 0;
}

static void nx_reset_state(struct nx_s *nx, uint8_t src, uint8_t ntc)
{
  plant_init(&nx->plant, src, ntc);
  plant_reset_temps(&nx->plant, nx->plant.p.ambient);

  memset(nx->eeprom, 0xff, sizeof(nx->eeprom));
  if (nx->eeprom_path != NULL)
    {
      FILE *f = fopen(nx->eeprom_path, "rb");

      if (f != NULL)
        {
          if (fread(nx->eeprom, 1, sizeof(nx->eeprom), f) == 0)
            {
              memset(nx->eeprom, 0xff, sizeof(nx->eeprom));
            }

          fclose(f);
        }
    }

  nx->pid = 0;
  nx->con = -1;
  nx->link = -1;
  nx->boots = 0;
  nx->wdt_resets = 0;
  nx->wdt_pending = false;
  nx->bad_exit = 0;
  nx->now_ms = 0;
  nx->base_ms = 0;
  nx->keys = 0;
  nx->frames = 0;
  nx->peak = -INFINITY;
  nx->status[0] = '\0';
  memset(nx->lcd, 0, sizeof(nx->lcd));
}

static int run_file(struct nx_s *nx, const char *path, uint8_t src,
                    uint8_t ntc)
{
  struct run_s r;
  char text[512];
  FILE *f = fopen(path, "r");
  time_t t0 = time(NULL);

  if (f == NULL)
    {
      fprintf(stderr, "%s: %s\n", path, strerror(errno));
      return 1;
    }

  memset(&r, 0, sizeof(r));
  r.nx = nx;
  r.name = path;
  g_run = &r;
  nx_reset_state(nx, src, ntc);

  while (fgets(text, sizeof(text), f) != NULL)
    {
      if (run_line(&r, text) < 0)
        {
          break;
        }
    }

  fclose(f);
  nx_kill(nx);
  g_run = NULL;

  if (!nx->quiet || r.failures > 0)
    {
      printf("%s: %d checks, %d failed (simulated %.0f s in %ld s, "
             "%d boot%s)\n", path, r.checks, r.failures,
             nx->now_ms / 1000.0, (long)(time(NULL) - t0), nx->boots,
             nx->boots == 1 ? "" : "s");
    }

  free(r.capture);
  return r.failures;
}

static void interactive(struct nx_s *nx, uint8_t src, uint8_t ntc)
{
  struct run_s r;
  char line[512];
  size_t nline = 0;

  memset(&r, 0, sizeof(r));
  r.nx = nx;
  r.name = "stdin";
  nx_reset_state(nx, src, ntc);
  nx->verbose = true;
  r.started = true;
  nx_launch(nx);

  fprintf(stderr, "t962-nxsim: typing goes to the oven; '!cmd' runs a "
                  "scenario command (!press S, !inject tc1 open, !lcd)\n");
  fcntl(0, F_SETFL, O_NONBLOCK);

  for (; ; )
    {
      ssize_t n;

      if (!nx_poll(nx, 20))
        {
          fprintf(stderr, "nxsim: controller exited (%d)\n", nx->bad_exit);
          break;
        }

      n = read(0, line + nline, sizeof(line) - 1 - nline);
      if (n == 0)
        {
          break;
        }

      if (n < 0)
        {
          continue;
        }

      nline += n;
      line[nline] = '\0';

      char *nl;
      while ((nl = strchr(line, '\n')) != NULL)
        {
          *nl = '\0';
          if (line[0] == '!')
            {
              run_line(&r, line + 1);
            }
          else
            {
              nx_cli(nx, line);
            }

          nline -= nl + 1 - line;
          memmove(line, nl + 1, nline + 1);
        }
    }

  nx_kill(nx);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, char **argv)
{
  static struct nx_s nx;
  uint8_t src = T962_TC_MAX31855;
  uint8_t ntc = 2;
  int failures = 0;
  int scenarios = 0;
  int opt;

  nx.ratio = 2000;
  signal(SIGPIPE, SIG_IGN);

  while ((opt = getopt(argc, argv, "x:s:n:E:vq")) != -1)
    {
      switch (opt)
        {
          case 'x':
            nx.ratio = atoi(optarg);
            break;

          case 's':
            src = source(optarg);
            if (src == T962_TC_NONE)
              {
                fprintf(stderr, "unknown sensor %s\n", optarg);
                return 2;
              }
            break;

          case 'n':
            ntc = (uint8_t)atoi(optarg);
            break;

          case 'E':
            nx.eeprom_path = optarg;
            break;

          case 'v':
            nx.verbose = true;
            break;

          case 'q':
            nx.quiet = true;
            break;

          default:
            fprintf(stderr, "usage: %s [-x ratio%%] [-s sensor] [-n tcs] "
                            "[-E eeprom] [-v] [-q] [nuttx] "
                            "[scenario ...]\n", argv[0]);
            return 2;
        }
    }

  /* The firmware: the first argument unless it is a scenario, else
   * firmware/build/sim/nuttx/nuttx found from where this program is
   * (firmware/test/build/t962-nxsim).
   */

  if (optind < argc && strstr(argv[optind], ".t962") == NULL)
    {
      nx.elf = argv[optind++];
    }
  else
    {
      static char path[4096];
      ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 64);
      char *slash;

      if (n > 0)
        {
          path[n] = '\0';
          slash = strrchr(path, '/');
          if (slash != NULL)
            {
              strcpy(slash, "/../../build/sim/nuttx/nuttx");
              nx.elf = path;
            }
        }

      if (nx.elf == NULL || access(nx.elf, X_OK) != 0)
        {
          fprintf(stderr, "%s: no NuttX sim firmware%s%s; run 'make sim' "
                          "in firmware/, or give its path\n", argv[0],
                  nx.elf ? " at " : "", nx.elf ? nx.elf : "");
          return 2;
        }
    }

  nx.plant.p.ambient = 25.0;

  if (optind == argc)
    {
      interactive(&nx, src, ntc);
      return 0;
    }

  for (; optind < argc; optind++, scenarios++)
    {
      failures += run_file(&nx, argv[optind], src, ntc) > 0;
    }

  printf("nuttx scenarios: %d run, %d failed\n", scenarios, failures);
  return failures > 0;
}

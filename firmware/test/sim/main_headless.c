/****************************************************************************
 * test/sim/main_headless.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * t962-simh: run scenario scripts against the simulated oven, as fast as
 * the host allows.  Exit status 1 if any check failed.
 *
 *   t962-simh [options] [script ...]      (no script: read stdin)
 *
 *   -s, --sensor <type>   analog, max31850 or max31855 (default max31855)
 *   -n, --tc <n>          thermocouples fitted (default 2)
 *   -E, --eeprom <file>   keep the settings EEPROM in a file
 *   -l, --log <file>      write the serial console to a file
 *   -q, --quiet           do not echo the serial console
 *   -v, --verbose         show each script line as it runs
 *   -e <line>             run one script line (repeatable)
 *
 ****************************************************************************/

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script.h"

struct out_s
{
  struct script_s *sc;
  FILE *log;
  bool quiet;
};

static void console(void *ctx, const char *s, size_t n)
{
  struct out_s *out = ctx;

  if (!out->quiet)
    {
      fwrite(s, 1, n, stdout);
    }

  if (out->log != NULL)
    {
      fwrite(s, 1, n, out->log);
    }

  if (out->sc != NULL)
    {
      script_console(out->sc, s, n);
    }
}

static uint8_t parse_source(const char *s)
{
  if (strcmp(s, "analog") == 0)
    {
      return T962_TC_ANALOG;
    }

  if (strcmp(s, "max31850") == 0)
    {
      return T962_TC_MAX31850;
    }

  if (strcmp(s, "max31855") == 0)
    {
      return T962_TC_MAX31855;
    }

  fprintf(stderr, "unknown sensor %s\n", s);
  exit(2);
}

int main(int argc, char **argv)
{
  static const struct option opts[] =
  {
    { "sensor", required_argument, NULL, 's' },
    { "tc", required_argument, NULL, 'n' },
    { "eeprom", required_argument, NULL, 'E' },
    { "log", required_argument, NULL, 'l' },
    { "quiet", no_argument, NULL, 'q' },
    { "verbose", no_argument, NULL, 'v' },
    { NULL, 0, NULL, 0 }
  };

  static struct sim_s sim;
  struct script_s sc;
  static struct out_s out;
  uint8_t src = T962_TC_MAX31855;
  int ntc = 2;
  const char *eeprom = NULL;
  const char *lines[64];
  int nlines = 0;
  bool verbose = false;
  int failures = 0;
  int checks = 0;
  int c;

  memset(&out, 0, sizeof(out));
  while ((c = getopt_long(argc, argv, "s:n:E:l:qve:", opts, NULL)) != -1)
    {
      switch (c)
        {
          case 's':
            src = parse_source(optarg);
            break;

          case 'n':
            ntc = atoi(optarg);
            break;

          case 'E':
            eeprom = optarg;
            break;

          case 'l':
            out.log = fopen(optarg, "w");
            break;

          case 'q':
            out.quiet = true;
            break;

          case 'v':
            verbose = true;
            break;

          case 'e':
            if (nlines < 64)
              {
                lines[nlines++] = optarg;
              }
            break;

          default:
            return 2;
        }
    }

  sim.console = console;
  sim.console_ctx = &out;

  /* Each script starts from a fresh oven and controller.  No scripts:
   * the -e lines, or else stdin.
   */

  int njobs = argc > optind ? argc - optind : 1;

  for (int j = 0; j < njobs; j++)
    {
      const char *name = argc > optind ? argv[optind + j] :
                         nlines > 0 ? "-e" : "<stdin>";
      FILE *f = NULL;

      sim_init(&sim, src, (uint8_t)ntc, eeprom);
      script_init(&sc, &sim, name);
      sc.verbose = verbose;
      out.sc = &sc;

      if (argc > optind)
        {
          f = fopen(name, "r");
          if (f == NULL)
            {
              perror(name);
              return 2;
            }

          script_file(&sc, f);
          fclose(f);
        }
      else if (nlines > 0)
        {
          for (int l = 0; l < nlines; l++)
            {
              script_line(&sc, lines[l]);
            }
        }
      else
        {
          script_file(&sc, stdin);
        }

      fprintf(stderr, "%s: %d checks, %d failed (simulated %.0f s)\n",
              name, sc.checks, sc.failures, sim.now_ms / 1000.0);
      failures += sc.failures;
      checks += sc.checks;
      out.sc = NULL;
      script_free(&sc);
      sim_free(&sim);
    }

  if (njobs > 1)
    {
      fprintf(stderr, "total: %d checks, %d failed\n", checks, failures);
    }

  if (out.log != NULL)
    {
      fclose(out.log);
    }

  return failures ? 1 : 0;
}

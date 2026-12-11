/****************************************************************************
 * test/unit/test_core.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Unit tests of the oven core pieces the scenarios only reach indirectly.
 *
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oven.h"
#include "sim.h"

/****************************************************************************
 * Harness
 ****************************************************************************/

static int g_checks;
static int g_failed;

#define CHECK(c) \
  do \
    { \
      g_checks++; \
      if (!(c)) \
        { \
          g_failed++; \
          fprintf(stderr, "%s:%d: %s: CHECK(%s) failed\n", __FILE__, \
                  __LINE__, __func__, #c); \
        } \
    } \
  while (0)

#define CHECK_EQ(a, b) \
  do \
    { \
      long long _a = (long long)(a); \
      long long _b = (long long)(b); \
      g_checks++; \
      if (_a != _b) \
        { \
          g_failed++; \
          fprintf(stderr, "%s:%d: %s: %s == %lld, expected %lld\n", \
                  __FILE__, __LINE__, __func__, #a, _a, _b); \
        } \
    } \
  while (0)

#define CHECK_STR(a, b) \
  do \
    { \
      g_checks++; \
      if (strcmp((a), (b)) != 0) \
        { \
          g_failed++; \
          fprintf(stderr, "%s:%d: %s: \"%s\", expected \"%s\"\n", \
                  __FILE__, __LINE__, __func__, (a), (b)); \
        } \
    } \
  while (0)

/****************************************************************************
 * Legacy tables (legacy/src/reflow_profiles.c)
 ****************************************************************************/

static const uint16_t g_leg_syntech[48] =
{
   50, 50, 50, 50, 60, 70, 80, 90,100,110,120,130,140,149,158,166,
  175,184,193,201,210,219,230,240,245,240,230,219,212,205,198,191,
  184,177,157,137,117, 97, 77, 57,  0,  0,  0,  0,  0,  0,  0,  0
};

static const uint16_t g_leg_nc31[48] =
{
   50, 50, 50, 50, 55, 70, 85, 90, 95,100,102,105,107,110,112,115,
  117,120,122,127,132,138,148,158,160,158,148,138,130,122,114,106,
   98, 90, 82, 74, 66, 58,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0
};

static const uint16_t g_leg_am4300[48] =
{
   50, 50, 50, 60, 73, 86,100,113,126,140,143,147,150,154,157,161,
  164,168,171,175,179,183,195,207,215,207,195,183,168,154,140,125,
  111, 97, 82, 68, 54,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0
};

/****************************************************************************
 * Tests
 ****************************************************************************/

static void test_crc(void)
{
  /* CRC-16/CCITT-FALSE check value */

  CHECK_EQ(oven_crc16("123456789", 9, 0xffff), 0x29b1);
}

static void test_fixed(void)
{
  char buf[16];
  int32_t v;

  oven_fmt_fixed(buf, sizeof(buf), 1050, 1000, 3);
  CHECK_STR(buf, "1.050");
  oven_fmt_fixed(buf, sizeof(buf), -5, 16, 2);
  CHECK_STR(buf, "-0.31");
  oven_fmt_fixed(buf, sizeof(buf), 63, 10000, 4);
  CHECK_STR(buf, "0.0063");
  oven_fmt_fixed(buf, sizeof(buf), 2, 1, 0);
  CHECK_STR(buf, "2");
  oven_fmt_t16(buf, sizeof(buf), 16 * 25 + 8);
  CHECK_STR(buf, "25.5");
  oven_fmt_t16(buf, sizeof(buf), T962_TEMP_INVALID);
  CHECK_STR(buf, "---");

  CHECK_EQ(oven_parse_fixed("1.05", 1000, &v, NULL), 0);
  CHECK_EQ(v, 1050);
  CHECK_EQ(oven_parse_fixed("-2", 16, &v, NULL), 0);
  CHECK_EQ(v, -32);
  CHECK_EQ(oven_parse_fixed(" +0.25", 16, &v, NULL), 0);
  CHECK_EQ(v, 4);
  CHECK_EQ(oven_parse_fixed(".5", 10, &v, NULL), 0);
  CHECK_EQ(v, 5);
  CHECK_EQ(oven_parse_fixed("abc", 1, &v, NULL), -1);
  CHECK_EQ(oven_parse_fixed("-", 1, &v, NULL), -1);
}

static void test_profile_at(void)
{
  const struct oven_profile_s *p = &g_oven_builtin[0];
  int16_t sp;
  int32_t slope;

  CHECK(oven_profile_at(p, 0, &sp, &slope));
  CHECK_EQ(sp, OVEN_T16(50));
  CHECK_EQ(slope, 0);

  /* (30, 50) -> (120, 140): 1 C/s */

  CHECK(oven_profile_at(p, 75000, &sp, &slope));
  CHECK_EQ(sp, OVEN_T16(95));
  CHECK_EQ(slope, 16);

  CHECK(oven_profile_at(p, 389999, &sp, &slope));
  CHECK(!oven_profile_at(p, 390000, &sp, &slope));
  CHECK_EQ(oven_profile_end(p), 390);
  CHECK_EQ(oven_profile_peak(p), 245);
}

/* Built-in profiles must give exactly the legacy setpoints */

static void legacy_exact(const uint16_t *table, const struct oven_profile_s *p)
{
  struct oven_point_s pts[OVEN_PROFILE_MAXPTS];
  bool lossy;
  int n = oven_profile_from_legacy(table, 48, pts, OVEN_PROFILE_MAXPTS,
                                   &lossy);

  CHECK(!lossy);
  CHECK_EQ(n, p->n);
  for (int i = 0; i < n && i < p->n; i++)
    {
      CHECK_EQ(pts[i].t, p->pts[i].t);
      CHECK_EQ(pts[i].c, p->pts[i].c);
    }

  /* The legacy firmware interpolated between 10 s points and stopped at
   * the last non-zero one.
   */

  for (int i = 0; i < 48 && table[i] != 0; i++)
    {
      int16_t sp;
      int32_t slope;
      bool more = oven_profile_at(p, i * 10000u, &sp, &slope);

      if (i + 1 < 48 && table[i + 1] != 0)
        {
          CHECK(more);
          CHECK_EQ(sp, OVEN_T16(table[i]));
        }
      else
        {
          CHECK(!more);
        }
    }
}

static void test_profile_legacy(void)
{
  uint16_t zigzag[48];
  struct oven_point_s pts[OVEN_PROFILE_MAXPTS];
  bool lossy;
  int n;

  legacy_exact(g_leg_syntech, &g_oven_builtin[0]);
  legacy_exact(g_leg_nc31, &g_oven_builtin[1]);
  legacy_exact(g_leg_am4300, &g_oven_builtin[2]);

  /* 48 points that cannot be merged: simplified to the limit */

  for (int i = 0; i < 48; i++)
    {
      zigzag[i] = (uint16_t)(100 + (i % 2) * (10 + i));
    }

  n = oven_profile_from_legacy(zigzag, 48, pts, OVEN_PROFILE_MAXPTS, &lossy);
  CHECK(lossy);
  CHECK_EQ(n, OVEN_PROFILE_MAXPTS);
  CHECK_EQ(pts[0].t, 0);
  CHECK_EQ(pts[n - 1].t, 470);

  /* Unwritten EEPROM */

  memset(zigzag, 0xff, sizeof(zigzag));
  CHECK_EQ(oven_profile_from_legacy(zigzag, 48, pts, OVEN_PROFILE_MAXPTS,
                                    &lossy), 0);
}

static void test_profile_pack(void)
{
  static const struct oven_point_s in[] =
  {
    {0, 50}, {30, 50}, {120, 140}, {755, 275}, {760, 0}
  };

  struct oven_point_s out[OVEN_PROFILE_MAXPTS];
  uint8_t buf[OVEN_NV_PROFILE_SIZE];

  CHECK_EQ(oven_profile_check(in, 5, 275), 0);
  CHECK_EQ(oven_profile_pack(in, 5, buf, sizeof(buf)), 0);
  CHECK_EQ(oven_profile_unpack(buf, sizeof(buf), out, OVEN_PROFILE_MAXPTS),
           5);
  CHECK(memcmp(in, out, sizeof(in)) == 0);

  buf[5] ^= 1;
  CHECK_EQ(oven_profile_unpack(buf, sizeof(buf), out, OVEN_PROFILE_MAXPTS),
           -EINVAL);

  memset(buf, 0xff, sizeof(buf));
  CHECK_EQ(oven_profile_unpack(buf, sizeof(buf), out, OVEN_PROFILE_MAXPTS),
           -EINVAL);

  /* Not a multiple of 5 s, falling time, too far apart, too hot */

  struct oven_point_s bad[2] = { {0, 50}, {7, 60} };

  CHECK_EQ(oven_profile_check(bad, 2, 275), -EINVAL);
  bad[1].t = 0;
  CHECK_EQ(oven_profile_check(bad, 2, 275), -EINVAL);
  bad[1].t = 640;
  CHECK_EQ(oven_profile_check(bad, 2, 275), -EINVAL);
  bad[1].t = 60;
  bad[1].c = 276;
  CHECK_EQ(oven_profile_check(bad, 2, 275), -EINVAL);
  CHECK_EQ(oven_profile_check(bad, 1, 275), -EINVAL);
}

/* Settings: A/B slots, corruption, defaults */

static void test_settings_slots(void)
{
  static struct sim_s s;

  sim_init(&s, T962_TC_MAX31855, 2, NULL);
  CHECK(s.oven.nv_dirty);                     /* Blank: defaults */
  CHECK_EQ(s.oven.set.kp, 784);

  oven_nv_flush(&s.oven, 0, true);
  CHECK(!s.oven.nv_dirty);
  CHECK_EQ(s.eeprom[OVEN_NV_SLOT_A], 'T');
  CHECK_EQ(s.eeprom[OVEN_NV_SLOT_B], 0xff);

  /* Second save goes to B with the next sequence number */

  s.oven.set.kp = 900;
  oven_settings_save(&s.oven);
  CHECK_EQ(s.eeprom[OVEN_NV_SLOT_B], 'T');
  CHECK_EQ(s.eeprom[OVEN_NV_SLOT_B + 3],
           (uint8_t)(s.eeprom[OVEN_NV_SLOT_A + 3] + 1));

  sim_reset_controller(&s);
  CHECK_EQ(s.oven.set.kp, 900);

  /* Power lost while writing B: A's older copy is used */

  s.eeprom[OVEN_NV_SLOT_B + 10] ^= 0x55;
  sim_reset_controller(&s);
  CHECK_EQ(s.oven.set.kp, 784);
  CHECK(!s.oven.nv_dirty);

  /* Out of range values are clamped on load */

  s.oven.set.min_fan = 200;
  oven_settings_validate(&s.oven.set);
  CHECK_EQ(s.oven.set.min_fan, 100);

  sim_free(&s);
}

/* Console capture for the EEPROM test */

static char g_con[8192];
static size_t g_ncon;

static void con_sink(void *ctx, const char *str, size_t len)
{
  (void)ctx;
  if (g_ncon + len < sizeof(g_con))
    {
      memcpy(g_con + g_ncon, str, len);
      g_ncon += len;
      g_con[g_ncon] = '\0';
    }
}

static void test_eeprom_backup(void)
{
  static struct sim_s s;
  static uint8_t legacy[OVEN_NV_SIZE];
  static char lines[8192];
  int nlines = 0;

  /* A legacy EEPROM is imported and shown, but left as it is */

  sim_init(&s, T962_TC_MAX31855, 2, NULL);
  s.console = con_sink;
  sim_eeprom_legacy(&s);
  memcpy(legacy, s.eeprom, sizeof(legacy));
  g_ncon = 0;
  sim_reset_controller(&s);
  CHECK(s.oven.nv_legacy);
  CHECK_EQ(s.oven.set.profile, 2);
  CHECK(strstr(g_con, "imported from the legacy firmware") != NULL);
  oven_nv_flush(&s.oven, 100000, true);
  CHECK(memcmp(s.eeprom, legacy, sizeof(legacy)) == 0);

  /* Keep the dump lines, as a user would */

  for (char *l = strstr(g_con, "eeprom write"); l != NULL;
       l = strstr(l + 1, "eeprom write"))
    {
      nlines++;
    }

  CHECK_EQ(nlines, OVEN_NV_SIZE / 16);
  snprintf(lines, sizeof(lines), "%s", strstr(g_con, "eeprom write"));

  /* The first change writes the whole new layout over it */

  sim_cli(&s, "select profile 1");
  oven_nv_flush(&s.oven, s.oven.now_ms + 3000, true);
  CHECK(!s.oven.nv_legacy);
  CHECK_EQ(s.eeprom[OVEN_NV_SLOT_A], 'T');
  CHECK(memcmp(s.eeprom, legacy, sizeof(legacy)) != 0);
  sim_reset_controller(&s);
  CHECK(!s.oven.nv_legacy);
  CHECK_EQ(s.oven.set.profile, 1);

  /* Pasting the lines back restores the legacy EEPROM byte for byte,
   * and nothing is saved over it before a restart
   */

  for (char *l = strtok(lines, "\n"); l != NULL; l = strtok(NULL, "\n"))
    {
      if (strncmp(l, "eeprom write", 12) == 0)
        {
          sim_cli(&s, l);
        }
    }

  CHECK(s.oven.nv_raw);
  CHECK(memcmp(s.eeprom, legacy, sizeof(legacy)) == 0);
  sim_cli(&s, "select profile 3");
  oven_nv_flush(&s.oven, s.oven.now_ms + 3000, true);
  CHECK(memcmp(s.eeprom, legacy, sizeof(legacy)) == 0);

  sim_reset_controller(&s);
  CHECK(s.oven.nv_legacy);
  CHECK_EQ(s.oven.set.profile, 2);

  /* Bad input changes nothing */

  g_ncon = 0;
  sim_cli(&s, "eeprom write zz 00");
  sim_cli(&s, "eeprom write f8 00112233445566778899");
  CHECK(strstr(g_con, "failed") != NULL);
  CHECK(memcmp(s.eeprom, legacy, sizeof(legacy)) == 0);

  s.console = NULL;
  sim_free(&s);
}

static void test_settings_items(void)
{
  struct oven_settings_s set;
  int32_t raw;
  char buf[16];

  oven_settings_default(&set);
  CHECK_EQ(oven_setting_parse(3, "-2.5", &raw), 0);
  CHECK_EQ(raw, -40);
  CHECK_EQ(oven_setting_set(&set, 3, raw), 0);
  oven_setting_format(&set, 3, buf, sizeof(buf));
  CHECK_STR(buf, "-2.50");
  CHECK_EQ(oven_setting_set(&set, 3, 401), -ERANGE);
  CHECK_EQ(oven_setting_set(&set, 99, 0), -EINVAL);
  CHECK_EQ(oven_setting_parse(2, "1.05x", &raw), -EINVAL);

  /* Legacy ids keep their meaning */

  CHECK_STR(g_oven_setting_items[0].name, "Min fan %");
  CHECK_STR(g_oven_setting_items[1].name, "Done beep s");
  CHECK_STR(g_oven_setting_items[2].name, "TC1 gain");
  CHECK_STR(g_oven_setting_items[5].name, "TC2 offset");
}

static void test_temp(void)
{
  struct oven_settings_s set;
  struct t962_temp_s raw;
  struct oven_temps_s t;

  oven_settings_default(&set);
  memset(&raw, 0, sizeof(raw));
  raw.ds18b20 = T962_TEMP_INVALID;

  /* MAX31855 on TC1 and TC3: the mask (TC1+TC2) selects TC1 only */

  raw.tc[0].source = T962_TC_MAX31855;
  raw.tc[0].hot = OVEN_T16(100);
  raw.tc[0].cold = OVEN_T16(30);
  raw.tc[2].source = T962_TC_MAX31855;
  raw.tc[2].hot = OVEN_T16(120);
  set.tc_gain[0] = 1100;
  set.tc_offset[0] = -16;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.present, 0x05);
  CHECK_EQ(t.ok, 0x05);
  CHECK_EQ(t.selected, 0x01);
  CHECK_EQ(t.tc[0], OVEN_T16(110) - 16);
  CHECK_EQ(t.control, t.tc[0]);
  CHECK_EQ(t.hottest, OVEN_T16(120));
  CHECK_EQ(t.cj, OVEN_T16(30));

  /* Nothing selected present: falls back to all; control is the max */

  set.tc_mask = 0x02;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.selected, 0x05);
  CHECK_EQ(t.control, OVEN_T16(120));

  /* A fault takes the channel out */

  raw.tc[2].fault = T962_TC_OPEN;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.ok, 0x01);
  CHECK_EQ(t.control, t.tc[0]);

  /* Analog: count + cold junction; no DS18B20 assumes 25 C; the lower
   * rail is a reading
   */

  memset(&raw, 0, sizeof(raw));
  oven_settings_default(&set);
  raw.ds18b20 = OVEN_T16(28);
  raw.tc[0].source = T962_TC_ANALOG;
  raw.tc[0].hot = 1600;
  raw.tc[0].cold = OVEN_T16(28);
  raw.tc[1].source = T962_TC_ANALOG;
  raw.tc[1].hot = 0;
  raw.tc[1].cold = OVEN_T16(28);
  raw.tc[1].fault = T962_TC_RANGE;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.ok, 0x03);
  CHECK_EQ(t.tc[0], OVEN_T16(128));
  CHECK_EQ(t.tc[1], OVEN_T16(28));
  CHECK(!t.cj_assumed);

  raw.tc[0].cold = T962_TEMP_INVALID;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.tc[0], OVEN_T16(125));
  CHECK(t.cj_assumed);

  raw.tc[0].hot = -1;
  oven_temp_convert(&set, &raw, &t);
  CHECK_EQ(t.ok & 1, 0);
}

static void test_pid(void)
{
  struct oven_settings_s set;
  struct oven_pid_s pid;
  int32_t out;

  oven_settings_default(&set);
  set.ki = 0;
  set.kd = 0;
  oven_pid_reset(&pid);

  /* P: 7.84 %/C * 2 C = 15.68 % */

  out = oven_pid_step(&pid, &set, OVEN_T16(102), OVEN_T16(100), 0, 250);
  CHECK_EQ(out, 15680);
  out = oven_pid_step(&pid, &set, OVEN_T16(98), OVEN_T16(100), 0, 250);
  CHECK_EQ(out, -15680);

  /* Saturated: the integral does not wind up */

  set.ki = 500;
  oven_pid_reset(&pid);
  for (int i = 0; i < 4000; i++)
    {
      out = oven_pid_step(&pid, &set, OVEN_T16(200), OVEN_T16(25), 0, 250);
    }

  CHECK_EQ(out, 100000);
  CHECK_EQ(pid.integ, 0);

  /* Not saturated: it integrates, and is clamped to 100 % */

  oven_pid_reset(&pid);
  for (int i = 0; i < 40; i++)
    {
      out = oven_pid_step(&pid, &set, OVEN_T16(101), OVEN_T16(100), 0, 250);
    }

  /* 0.05 %/(C s) * 1 C * 10 s = 0.5 % */

  CHECK(pid.integ > 490000 && pid.integ < 510000);

  /* D acts on the measurement: a setpoint step gives no kick */

  set.ki = 0;
  set.kp = 0;
  set.kd = 2451;
  oven_pid_reset(&pid);
  oven_pid_step(&pid, &set, OVEN_T16(100), OVEN_T16(100), 0, 250);
  out = oven_pid_step(&pid, &set, OVEN_T16(150), OVEN_T16(100), 0, 250);
  CHECK_EQ(out, 0);
  out = oven_pid_step(&pid, &set, OVEN_T16(150), OVEN_T16(101), 0, 250);
  CHECK(out < 0);
}

static void test_commands(void)
{
  static struct sim_s s;

  sim_init(&s, T962_TC_MAX31855, 2, NULL);
  sim_run(&s, 1000);

  CHECK_EQ(oven_bake(&s.oven, 29, 0), -ERANGE);
  CHECK_EQ(oven_bake(&s.oven, 276, 0), -ERANGE);
  CHECK_EQ(oven_reflow(&s.oven, 5), -EINVAL);         /* Empty custom */
  CHECK_EQ(oven_manual(&s.oven, 51, 0), -ERANGE);
  CHECK_EQ(oven_reflow(&s.oven, 0), 0);
  CHECK_EQ(oven_bake(&s.oven, 100, 0), -EBUSY);
  oven_stop(&s.oven);
  CHECK_EQ(s.oven.ctl.mode, OVEN_IDLE);

  /* Heat requested while idle trips at the next supervisor tick */

  s.oven.ctl.heat = 100;
  oven_supervise(&s.oven, s.now_ms + 250);
  CHECK_EQ(s.oven.ctl.mode, OVEN_FAULT);
  CHECK(s.oven.safety.faults & OVEN_F_IDLEHEAT);
  CHECK_EQ(s.oven.safety.heat, 0);
  CHECK_EQ(oven_reflow(&s.oven, 0), -EPERM);

  sim_free(&s);
}

/****************************************************************************
 * Main
 ****************************************************************************/

int main(void)
{
  test_crc();
  test_fixed();
  test_profile_at();
  test_profile_legacy();
  test_profile_pack();
  test_settings_slots();
  test_eeprom_backup();
  test_settings_items();
  test_temp();
  test_pid();
  test_commands();

  fprintf(stderr, "unit tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}

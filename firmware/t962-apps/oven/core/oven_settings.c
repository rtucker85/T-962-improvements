/****************************************************************************
 * t962-apps/oven/core/oven_settings.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * User settings and custom profiles in the 256 byte settings EEPROM.
 *
 *   0x00-0x27  settings slot A
 *   0x28-0x4f  settings slot B
 *   0x50-0xa7  custom profile 1 (oven_profile.c has the format)
 *   0xa8-0xff  custom profile 2
 *
 * A settings slot is
 *
 *   [0..1]   'T' '9'
 *   [2]      OVEN_SETTINGS_VERSION
 *   [3]      sequence number, +1 on every save
 *   [4..35]  struct oven_settings_s
 *   [36..37] CRC-16 of bytes 0..35, little endian
 *
 * Saves alternate between the slots and loading takes the valid slot
 * with the newer sequence number, so losing power during a save keeps
 * the previous settings.
 *
 * The legacy firmware kept its settings at 0x62 (magic "JW") and two
 * 48-entry profile tables at 0x02 and 0x82.  When no valid slot exists
 * but that layout does, it is imported and rewritten in this layout.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "oven.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SLOT_HDR       4
#define SLOT_CRC       (SLOT_HDR + sizeof(struct oven_settings_s))

#define LEGACY_NV      0x62
#define LEGACY_PROF1   0x02
#define LEGACY_PROF2   0x82
#define LEGACY_NITEMS  9

/* Legacy NV item indexes */

#define LEG_BEEP       0
#define LEG_PROFILE    1
#define LEG_LGAIN      2
#define LEG_LOFFSET    3
#define LEG_RGAIN      4
#define LEG_ROFFSET    5
#define LEG_MINFAN     6
#define LEG_BAKE_H     7
#define LEG_BAKE_L     8

#define ITEM(n, f, t, mn, mx, d, p) \
  { n, offsetof(struct oven_settings_s, f), t, mn, mx, d, p }

/****************************************************************************
 * Private Types
 ****************************************************************************/

typedef char slot_fits[(SLOT_CRC + 2 <= OVEN_NV_SLOT_SIZE) ? 1 : -1];
typedef char layout_fits[(0x50 + OVEN_NCUSTOM * OVEN_NV_PROFILE_SIZE <=
                          OVEN_NV_SIZE &&
                          OVEN_NV_PROFILE(0) == OVEN_NV_SLOT_B +
                          OVEN_NV_SLOT_SIZE) ? 1 : -1];

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* "setting <id> <value>" ids.  0..5 keep the legacy meaning (TC1/TC2 were
 * "left" and "right").  Only append.
 */

const struct oven_setting_item_s g_oven_setting_items[] =
{
  ITEM("Min fan %",     min_fan,       OVEN_SET_U8,  0, 100, 1, 0),
  ITEM("Done beep s",   beep_len,      OVEN_SET_U8,  0, 254, 10, 1),
  ITEM("TC1 gain",      tc_gain[0],    OVEN_SET_I16, 100, 1900, 1000, 3),
  ITEM("TC1 offset",    tc_offset[0],  OVEN_SET_I16, -400, 400, 16, 2),
  ITEM("TC2 gain",      tc_gain[1],    OVEN_SET_I16, 100, 1900, 1000, 3),
  ITEM("TC2 offset",    tc_offset[1],  OVEN_SET_I16, -400, 400, 16, 2),
  ITEM("TC3 gain",      tc_gain[2],    OVEN_SET_I16, 100, 1900, 1000, 3),
  ITEM("TC3 offset",    tc_offset[2],  OVEN_SET_I16, -400, 400, 16, 2),
  ITEM("TC4 gain",      tc_gain[3],    OVEN_SET_I16, 100, 1900, 1000, 3),
  ITEM("TC4 offset",    tc_offset[3],  OVEN_SET_I16, -400, 400, 16, 2),
  ITEM("PID Kp",        kp,            OVEN_SET_U16, 0, 10000, 100, 2),
  ITEM("PID Ki",        ki,            OVEN_SET_U16, 0, 10000, 10000, 4),
  ITEM("PID Kd",        kd,            OVEN_SET_U16, 0, 20000, 100, 2),
  ITEM("PID Kff",       kff,           OVEN_SET_U16, 0, 5000, 10, 1),
  ITEM("SP lead s",     lead_s,        OVEN_SET_U8,  0, 30, 1, 0),
  ITEM("Control TCs",   tc_mask,       OVEN_SET_U8,  1, 15, 1, 0),
  ITEM("Bake setpoint", bake_setpoint, OVEN_SET_U16, OVEN_SETPOINT_MIN,
       300, 1, 0),
};

const uint8_t g_oven_nsetting_items =
  sizeof(g_oven_setting_items) / sizeof(g_oven_setting_items[0]);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int nv_read(struct oven_s *o, uint8_t off, void *buf, size_t len)
{
  if (o->hal == NULL || o->hal->nv_read == NULL)
    {
      return -ENODEV;
    }

  return o->hal->nv_read(o->hal->ctx, off, buf, len);
}

static int nv_write(struct oven_s *o, uint8_t off, const void *buf,
                    size_t len)
{
  if (o->hal == NULL || o->hal->nv_write == NULL)
    {
      return -ENODEV;
    }

  return o->hal->nv_write(o->hal->ctx, off, buf, len);
}

static bool slot_read(struct oven_s *o, uint8_t off,
                      struct oven_settings_s *set, uint8_t *seq)
{
  uint8_t buf[SLOT_CRC + 2];
  uint16_t crc;

  if (nv_read(o, off, buf, sizeof(buf)) < 0 ||
      buf[0] != 'T' || buf[1] != '9' || buf[2] != OVEN_SETTINGS_VERSION)
    {
      return false;
    }

  crc = oven_crc16(buf, SLOT_CRC, 0xffff);
  if (buf[SLOT_CRC] != (uint8_t)crc || buf[SLOT_CRC + 1] != crc >> 8)
    {
      return false;
    }

  *seq = buf[3];
  memcpy(set, buf + SLOT_HDR, sizeof(*set));
  return true;
}

static void custom_load(struct oven_s *o, int n)
{
  uint8_t buf[OVEN_NV_PROFILE_SIZE];
  int npts = -EINVAL;

  if (nv_read(o, OVEN_NV_PROFILE(n), buf, sizeof(buf)) >= 0)
    {
      npts = oven_profile_unpack(buf, sizeof(buf), o->custom[n].pts,
                                 OVEN_PROFILE_MAXPTS);
    }

  o->profiles[g_oven_nbuiltin + n].n = npts > 0 ? (uint8_t)npts : 0;
}

/* Import the legacy layout.  Returns false if it is not there. */

static bool legacy_import(struct oven_s *o)
{
  static const uint8_t profoff[OVEN_NCUSTOM] =
  {
    LEGACY_PROF1, LEGACY_PROF2
  };

  struct oven_settings_s *set = &o->set;
  uint8_t nv[3 + LEGACY_NITEMS];
  uint8_t raw[OVEN_LEGACY_NTEMPS * 2];
  uint16_t table[OVEN_LEGACY_NTEMPS];
  int nitems;

  if (nv_read(o, LEGACY_NV, nv, sizeof(nv)) < 0 ||
      nv[0] != 'J' || nv[1] != 'W')
    {
      return false;
    }

  /* Items the legacy firmware never wrote stay 0xff, and so do items an
   * older version did not have yet: both mean "default".
   */

  nitems = nv[2] < LEGACY_NITEMS ? nv[2] : LEGACY_NITEMS;
  memset(nv + 3 + nitems, 0xff, LEGACY_NITEMS - nitems);

  uint8_t *it = nv + 3;

  if (it[LEG_BEEP] != 0xff)
    {
      set->beep_len = it[LEG_BEEP];
    }

  if (it[LEG_PROFILE] != 0xff)
    {
      set->profile = it[LEG_PROFILE];
    }

  if (it[LEG_LGAIN] != 0xff)
    {
      set->tc_gain[0] = (int16_t)(it[LEG_LGAIN] * 10);
    }

  if (it[LEG_LOFFSET] != 0xff)
    {
      set->tc_offset[0] = (int16_t)((it[LEG_LOFFSET] - 100) * 4);
    }

  if (it[LEG_RGAIN] != 0xff)
    {
      set->tc_gain[1] = (int16_t)(it[LEG_RGAIN] * 10);
    }

  if (it[LEG_ROFFSET] != 0xff)
    {
      set->tc_offset[1] = (int16_t)((it[LEG_ROFFSET] - 100) * 4);
    }

  if (it[LEG_MINFAN] != 0xff)
    {
      set->min_fan = (uint8_t)((it[LEG_MINFAN] * 100 + 127) / 255);
    }

  if (it[LEG_BAKE_H] != 0xff && it[LEG_BAKE_L] != 0xff)
    {
      set->bake_setpoint = (uint16_t)(it[LEG_BAKE_H] << 8 | it[LEG_BAKE_L]);
    }

  oven_settings_validate(set);

  /* The tables are big endian */

  for (int n = 0; n < OVEN_NCUSTOM; n++)
    {
      bool lossy = false;
      int npts = 0;

      if (nv_read(o, profoff[n], raw, sizeof(raw)) >= 0)
        {
          for (int i = 0; i < OVEN_LEGACY_NTEMPS; i++)
            {
              table[i] = (uint16_t)(raw[2 * i] << 8 | raw[2 * i + 1]);
            }

          npts = oven_profile_from_legacy(table, OVEN_LEGACY_NTEMPS,
                                          o->custom[n].pts,
                                          OVEN_PROFILE_MAXPTS, &lossy);
        }

      o->profiles[g_oven_nbuiltin + n].n = (uint8_t)npts;
      if (lossy)
        {
          oven_printf(o, "Custom profile %d simplified to %d points\n",
                      n + 1, npts);
        }
    }

  /* Everything is in RAM now.  The new layout is only written over the
   * old one when something is first saved (oven_nv_flush), so until then
   * the old firmware can be flashed back and finds its settings.  Show
   * the old contents so they can be kept.
   */

  o->nv_slot = 1;
  o->nv_seq = 0xff;
  o->nv_legacy = true;
  /* One call per line: oven_printf truncates at 119 characters */

  oven_printf(o, "Settings imported from the legacy firmware.  They are "
                 "rewritten in the new\n");
  oven_printf(o, "layout when a setting is next changed.  To keep a copy "
                 "of the old EEPROM,\n");
  oven_printf(o, "save these lines; pasting them back restores it:\n");
  oven_nv_dump(o);
  return true;
}

static void *item_ptr(const struct oven_settings_s *set, int id)
{
  return (uint8_t *)set + g_oven_setting_items[id].offset;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void oven_settings_default(struct oven_settings_s *set)
{
  memset(set, 0, sizeof(*set));
  for (int i = 0; i < T962_NTC; i++)
    {
      set->tc_gain[i] = 1000;
    }

  /* Kp and Kd are the legacy tuning (Kp 20, Kd 62.5 on its 0..255
   * heater scale) in percent.  The legacy Ki (0.016, here 0.0063) gives
   * an integral time of about 1250 s: a bake settles a few degrees low
   * for most of an hour, so its timer may never start.  0.05 (157 s)
   * settles in a few minutes without overshoot on the thermal model;
   * confirm on the oven.
   */

  set->kp = 784;
  set->ki = 500;
  set->kd = 2451;
  set->kff = 0;
  set->bake_setpoint = 100;
  set->tc_mask = 0x03;
  set->min_fan = 3;
  set->beep_len = 10;
  set->profile = 0;
  set->lead_s = 5;
}

/* Clamp every item into its range */

void oven_settings_validate(struct oven_settings_s *set)
{
  for (int id = 0; id < g_oven_nsetting_items; id++)
    {
      const struct oven_setting_item_s *it = &g_oven_setting_items[id];
      int32_t v = oven_setting_get(set, id);

      if (v < it->min || v > it->max)
        {
          oven_setting_set(set, id, v < it->min ? it->min : it->max);
        }
    }

  set->reserved = 0;
}

/* Returns enum oven_nv_source_e */

int oven_settings_load(struct oven_s *o)
{
  struct oven_settings_s a;
  struct oven_settings_s b;
  uint8_t seqa = 0;
  uint8_t seqb = 0;
  bool va = slot_read(o, OVEN_NV_SLOT_A, &a, &seqa);
  bool vb = slot_read(o, OVEN_NV_SLOT_B, &b, &seqb);

  oven_settings_default(&o->set);
  o->nv_dirty = false;
  o->custom_dirty = 0;

  if (va || vb)
    {
      bool usea = va && (!vb || (int8_t)(seqa - seqb) > 0);

      o->set = usea ? a : b;
      o->nv_seq = usea ? seqa : seqb;
      o->nv_slot = usea ? 0 : 1;
      oven_settings_validate(&o->set);
      for (int n = 0; n < OVEN_NCUSTOM; n++)
        {
          custom_load(o, n);
        }

      return OVEN_NV_LOADED;
    }

  if (legacy_import(o))
    {
      return OVEN_NV_LEGACY;
    }

  /* Blank or unreadable.  Write the defaults when next idle, and the
   * empty custom profiles with them.
   */

  o->nv_slot = 1;
  o->nv_seq = 0xff;
  o->nv_dirty = true;
  o->custom_dirty = (1 << OVEN_NCUSTOM) - 1;
  for (int n = 0; n < OVEN_NCUSTOM; n++)
    {
      o->profiles[g_oven_nbuiltin + n].n = 0;
    }

  return OVEN_NV_DEFAULTS;
}

int oven_nv_dump(struct oven_s *o)
{
  static const char hex[] = "0123456789abcdef";
  uint8_t row[16];
  char line[2 * sizeof(row) + 1];

  for (int off = 0; off < OVEN_NV_SIZE; off += (int)sizeof(row))
    {
      if (nv_read(o, (uint8_t)off, row, sizeof(row)) < 0)
        {
          oven_printf(o, "EEPROM read failed at %02x\n", off);
          return -EIO;
        }

      for (size_t i = 0; i < sizeof(row); i++)
        {
          line[2 * i] = hex[row[i] >> 4];
          line[2 * i + 1] = hex[row[i] & 15];
        }

      line[sizeof(line) - 1] = '\0';
      oven_printf(o, "eeprom write %02x %s\n", off, line);
    }

  return 0;
}

int oven_nv_write_raw(struct oven_s *o, uint8_t off, const uint8_t *buf,
                      size_t len)
{
  if (len == 0 || off + len > OVEN_NV_SIZE)
    {
      return -EINVAL;
    }

  o->nv_raw = true;
  o->nv_dirty = false;
  o->custom_dirty = 0;
  return nv_write(o, off, buf, len);
}

int oven_settings_save(struct oven_s *o)
{
  uint8_t buf[SLOT_CRC + 2];
  uint8_t slot = o->nv_slot ^ 1;
  uint16_t crc;
  int ret;

  buf[0] = 'T';
  buf[1] = '9';
  buf[2] = OVEN_SETTINGS_VERSION;
  buf[3] = (uint8_t)(o->nv_seq + 1);
  memcpy(buf + SLOT_HDR, &o->set, sizeof(o->set));
  crc = oven_crc16(buf, SLOT_CRC, 0xffff);
  buf[SLOT_CRC] = (uint8_t)crc;
  buf[SLOT_CRC + 1] = (uint8_t)(crc >> 8);

  ret = nv_write(o, slot ? OVEN_NV_SLOT_B : OVEN_NV_SLOT_A, buf,
                 sizeof(buf));
  if (ret >= 0)
    {
      o->nv_slot = slot;
      o->nv_seq = buf[3];
      o->nv_dirty = false;
    }

  return ret;
}

int oven_custom_save(struct oven_s *o, int n)
{
  uint8_t buf[OVEN_NV_PROFILE_SIZE];
  int ret;

  ret = oven_profile_pack(o->custom[n].pts,
                          o->profiles[g_oven_nbuiltin + n].n,
                          buf, sizeof(buf));
  if (ret >= 0)
    {
      ret = nv_write(o, OVEN_NV_PROFILE(n), buf, sizeof(buf));
    }

  if (ret >= 0)
    {
      o->custom_dirty &= (uint8_t)~(1 << n);
    }

  return ret;
}

int32_t oven_setting_get(const struct oven_settings_s *set, int id)
{
  const void *p;

  if (id < 0 || id >= g_oven_nsetting_items)
    {
      return 0;
    }

  p = item_ptr(set, id);
  switch (g_oven_setting_items[id].type)
    {
      case OVEN_SET_U8:
        return *(const uint8_t *)p;

      case OVEN_SET_U16:
        return *(const uint16_t *)p;

      default:
        return *(const int16_t *)p;
    }
}

/* Returns 0, -EINVAL for an unknown id or -ERANGE */

int oven_setting_set(struct oven_settings_s *set, int id, int32_t raw)
{
  const struct oven_setting_item_s *it;
  void *p;

  if (id < 0 || id >= g_oven_nsetting_items)
    {
      return -EINVAL;
    }

  it = &g_oven_setting_items[id];
  if (raw < it->min || raw > it->max)
    {
      return -ERANGE;
    }

  p = item_ptr(set, id);
  switch (it->type)
    {
      case OVEN_SET_U8:
        *(uint8_t *)p = (uint8_t)raw;
        break;

      case OVEN_SET_U16:
        *(uint16_t *)p = (uint16_t)raw;
        break;

      default:
        *(int16_t *)p = (int16_t)raw;
        break;
    }

  return 0;
}

int oven_setting_format(const struct oven_settings_s *set, int id,
                        char *buf, size_t len)
{
  const struct oven_setting_item_s *it = &g_oven_setting_items[id];

  return oven_fmt_fixed(buf, len, oven_setting_get(set, id), it->den,
                        it->dec);
}

int oven_setting_parse(int id, const char *str, int32_t *raw)
{
  const char *end;

  if (id < 0 || id >= g_oven_nsetting_items ||
      oven_parse_fixed(str, g_oven_setting_items[id].den, raw, &end) < 0)
    {
      return -EINVAL;
    }

  while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
    {
      end++;
    }

  return *end == '\0' ? 0 : -EINVAL;
}

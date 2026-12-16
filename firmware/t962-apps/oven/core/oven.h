/****************************************************************************
 * t962-apps/oven/core/oven.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The T-962 oven application core: settings, profiles, temperature
 * conversion, PID, control state machine, safety supervisor, serial
 * command line and the LCD user interface.
 *
 * The core is plain C99 with no NuttX dependencies.  It talks to the
 * hardware only through struct oven_hal_s, so the same code runs on the
 * oven (oven_main.c) and in the host simulator and tests (firmware/test).
 *
 * Units used throughout:
 *
 *   temperatures   int16_t/int32_t in 1/16 degree C ("t16")
 *   time           uint32_t milliseconds from an arbitrary start
 *   outputs        permille, 0..1000 (fraction of time the load is on)
 *
 * Threading: the core is not thread safe.  The caller serialises every
 * call on one struct oven_s (the NuttX port holds a mutex around each).
 *
 ****************************************************************************/

#ifndef __APPS_T962_OVEN_CORE_OVEN_H
#define __APPS_T962_OVEN_CORE_OVEN_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <arch/board/t962_io.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OVEN_T16(c)          ((int32_t)(c) * 16)

#define OVEN_PERIOD_MS       250       /* Control and supervisor period */
#define OVEN_SETPOINT_MIN    30        /* Lowest bake setpoint, degree C */
#define OVEN_STANDBY_C       50        /* Idle: fan cools down to this */
#define OVEN_BAKE_TIME_MAX   (36ul * 3600) /* Seconds */
#define OVEN_CJ_ASSUMED_C    25        /* Analog path without a DS18B20 */

/* Profiles */

#define OVEN_PROFILE_MAXPTS  42        /* Points in an EEPROM profile */
#define OVEN_NCUSTOM         2         /* Custom (EEPROM) profiles */
#define OVEN_PROFILE_TMAX    3600      /* Longest profile, seconds */
#define OVEN_LEGACY_NTEMPS   48        /* Legacy 10 s table entries */

/* Fault bits (struct oven_s.safety.faults) */

#define OVEN_F_TC            (1 << 0)  /* Selected TC open/short/comm */
#define OVEN_F_STALE         (1 << 1)  /* No new readings */
#define OVEN_F_OVERTEMP      (1 << 2)  /* Absolute temperature limit */
#define OVEN_F_OVERPEAK      (1 << 3)  /* Too far above the target */
#define OVEN_F_NORISE        (1 << 4)  /* Heater on, temperature flat */
#define OVEN_F_STUCK         (1 << 5)  /* Heater off, temperature rising */
#define OVEN_F_SPREAD        (1 << 6)  /* Selected TCs disagree */
#define OVEN_F_HEARTBEAT     (1 << 7)  /* Control step stopped */
#define OVEN_F_IDLEHEAT      (1 << 8)  /* Heat requested while idle */
#define OVEN_F_NOTC          (1 << 9)  /* No usable TC selected */
#define OVEN_F_COUNT         10

/* Buttons, the same bits as /dev/buttons */

#define OVEN_KEY_F1          T962_BTN_F1
#define OVEN_KEY_F2          T962_BTN_F2
#define OVEN_KEY_F3          T962_BTN_F3
#define OVEN_KEY_F4          T962_BTN_F4
#define OVEN_KEY_S           T962_BTN_S
#define OVEN_KEY_ANY         0x1f

/* LCD */

#define OVEN_LCD_W           128
#define OVEN_LCD_H           64
#define OVEN_LCD_STRIDE      (OVEN_LCD_W / 8)
#define OVEN_LCD_SIZE        (OVEN_LCD_STRIDE * OVEN_LCD_H)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Hardware access.  Every function may be NULL except read_temp and
 * set_outputs.  ctx is passed back unchanged.
 */

struct oven_hal_s
{
  void *ctx;

  /* Read the thermocouples.  Returns 0 or a negative errno. */

  int (*read_temp)(void *ctx, struct t962_temp_s *temp);

  /* Drive the heater and the cooling fan, permille */

  void (*set_outputs)(void *ctx, uint16_t heat, uint16_t fan);

  void (*buzzer)(void *ctx, bool on);
  void (*sysfan)(void *ctx, bool on);
  void (*wdt_feed)(void *ctx);

  /* Settings EEPROM (256 bytes).  Return 0 or a negative errno. */

  int (*nv_read)(void *ctx, uint8_t offset, void *buf, size_t len);
  int (*nv_write)(void *ctx, uint8_t offset, const void *buf, size_t len);

  /* Serial console output */

  void (*console)(void *ctx, const char *str, size_t len);
};

/* Limits built into the firmware (Kconfig), not user settings */

struct oven_limits_s
{
  int16_t  overtemp_c;        /* Any TC above this trips */
  int16_t  peak_margin_c;     /* Trip this far above the run's peak */
  int16_t  spread_c;          /* Selected TCs further apart trip */
  uint8_t  norise_heat_pct;   /* Heater at least this ... */
  uint16_t norise_s;          /* ... for this long ... */
  int16_t  norise_c;          /* ... without rising this much trips */
  uint16_t stuck_s;           /* Heater off this long and ... */
  int16_t  stuck_c;           /* ... this far above the minimum trips */
  uint16_t stale_ms;          /* No new reading for this long trips */
  uint16_t heartbeat_ms;      /* Control step missing this long trips */
  uint8_t  bad_reads;         /* Consecutive bad reads of a TC that trip */
  uint8_t  manual_heat_pct;   /* Manual mode heater cap */
  uint16_t manual_s;          /* Manual mode time limit */
};

/* User settings, stored in the EEPROM.  Keep the layout: it is stored
 * as is (little endian) and versioned by OVEN_SETTINGS_VERSION.
 */

#define OVEN_SETTINGS_VERSION 1

struct oven_settings_s
{
  int16_t  tc_gain[T962_NTC];   /* 1/1000 */
  int16_t  tc_offset[T962_NTC]; /* t16 */
  uint16_t kp;                  /* 0.01 %/C */
  uint16_t ki;                  /* 0.0001 %/(C s) */
  uint16_t kd;                  /* 0.01 %/(C/s) */
  uint16_t kff;                 /* 0.1 %/(C/s) of setpoint slope */
  uint16_t bake_setpoint;       /* C */
  uint8_t  tc_mask;             /* TCs used for control, bit 0 = TC1 */
  uint8_t  min_fan;             /* Fan % while heating */
  uint8_t  beep_len;            /* Done beep, 0.1 s */
  uint8_t  profile;             /* Selected profile index */
  uint8_t  lead_s;              /* Setpoint look-ahead on rising ramps */
  uint8_t  reserved;
};

struct oven_point_s
{
  uint16_t t;                   /* Seconds from the start */
  int16_t  c;                   /* Degree C */
};

struct oven_profile_s
{
  const char *name;
  uint8_t n;                    /* Points, 0 = empty */
  const struct oven_point_s *pts;
};

/* Converted readings, one set per supervisor tick */

struct oven_temps_s
{
  int16_t tc[T962_NTC];         /* t16, meaningful when the ok bit is set */
  int16_t hot[T962_NTC];        /* t16, the driver's value before gain,
                                 * offset and cold junction */
  uint8_t source[T962_NTC];     /* T962_TC_* */
  uint8_t fault[T962_NTC];      /* T962_TC_* fault bits of the last read */
  uint8_t present;              /* Source detected at boot */
  uint8_t ok;                   /* Present and read without a fault */
  uint8_t selected;             /* Channels used for control */
  bool    cj_assumed;           /* Analog without a DS18B20 */
  bool    cj_held;              /* DS18B20 failing: last good value */
  int16_t cj;                   /* t16, T962_TEMP_INVALID if none */
  int16_t control;              /* Hottest ok selected, or INVALID */
  int16_t hottest;              /* Hottest ok of all, or INVALID */
  uint8_t seq;
  bool    valid;                /* At least one reading so far */
  bool    read_ok;              /* The last read worked */
};

enum oven_mode_e
{
  OVEN_IDLE = 0,
  OVEN_REFLOW,
  OVEN_BAKE,
  OVEN_MANUAL,
  OVEN_FAULT
};

struct oven_pid_s
{
  int32_t integ;                /* 1e-6 % (+-1e8 = +-100 %) */
  int32_t dfilt;                /* Filtered derivative term, milli % */
  int16_t last_pv;              /* t16 */
  bool    primed;
  int32_t p, d, ff;             /* Last terms, milli %, for logging */
};

struct oven_ctl_s
{
  uint8_t  mode;                /* enum oven_mode_e */
  bool     preheat;             /* Bake: still heating up */
  uint32_t start_ms;            /* When the mode started */
  uint32_t last_ms;             /* Last control step */
  uint32_t run_ms;              /* Run time (bake: after the preheat) */
  int16_t  setpoint;            /* t16, what the UI shows */
  int16_t  target;              /* t16, what the PID aims at */
  int16_t  peak;                /* C, highest setpoint of this run */
  uint8_t  profile;             /* Running profile */
  uint16_t bake_c;
  uint32_t bake_s;              /* 0 = until stopped */
  uint16_t man_heat;            /* Permille */
  uint16_t man_fan;
  int32_t  out;                 /* PID output, milli % (+heat/-fan) */
  uint16_t heat;                /* Requested, permille */
  uint16_t fan;
  uint32_t steps;               /* Heartbeat for the supervisor */
  struct oven_pid_s pid;
};

struct oven_safety_s
{
  uint16_t faults;              /* Latched, cleared by oven_fault_clear */
  uint16_t active;              /* Conditions present on the last tick */
  uint8_t  bad[T962_NTC];       /* Consecutive bad reads per channel */
  uint8_t  last_seq;
  uint32_t seq_ms;              /* When the sequence last changed */
  uint32_t hb_steps;
  uint32_t hb_ms;
  int16_t  norise_ref;          /* t16 */
  uint32_t norise_ms;
  int16_t  stuck_min;           /* t16 */
  uint32_t stuck_ms;
  bool     heater_was_on;
  bool     cj_have;              /* cj_good holds a DS18B20 reading */
  int16_t  cj_good;              /* t16, last good DS18B20 reading */
  uint32_t cj_bad;               /* DS18B20 reads failed since then */
  bool     started;             /* First tick done */
  uint16_t heat, fan;           /* Applied outputs */
};

struct oven_custom_s
{
  struct oven_point_s pts[OVEN_PROFILE_MAXPTS];
};

/* Events the control step raises for the port to print */

#define OVEN_EV_MODE         (1 << 0)  /* Mode changed: print a log header */
#define OVEN_EV_DONE         (1 << 1)  /* Reflow or bake finished */
#define OVEN_EV_FAULT        (1 << 2)  /* New fault latched */
#define OVEN_EV_KEYSTOP      (1 << 3)  /* Stopped by a key press */
#define OVEN_EV_TIMEOUT      (1 << 4)  /* Manual mode time limit */

struct oven_s
{
  const struct oven_hal_s *hal;
  struct oven_limits_s lim;
  struct oven_settings_s set;
  uint8_t nv_seq;               /* Sequence of the last settings slot */
  uint8_t nv_slot;              /* Slot written last (0 = A, 1 = B) */
  bool    nv_dirty;             /* Settings changed since saved */
  uint32_t nv_dirty_ms;
  uint8_t custom_dirty;         /* Bit per custom profile to save */
  bool    nv_legacy;            /* EEPROM still in the legacy layout */
  bool    nv_raw;               /* Written by "eeprom write": no saving
                                 * until restarted */
  bool    reset_wdt;            /* The watchdog caused the last reset */
  char    boot_version[12];     /* Boot loader in flash, "" if unknown */

  struct oven_profile_s profiles[8];
  uint8_t nprofiles;
  struct oven_custom_s custom[OVEN_NCUSTOM];

  struct oven_temps_s temps;
  struct oven_ctl_s ctl;
  struct oven_safety_s safety;

  uint32_t now_ms;
  uint32_t events;              /* OVEN_EV_*, cleared by the reader */
  uint32_t beep_until;          /* Done beep end time */
  bool     beep;
  bool     alarm_quiet;         /* Fault alarm silenced by a key */
  bool     standby_log;         /* Log in idle too ("quiet" toggles) */
  uint8_t  keys;                /* Keys held, from the UI */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/* oven_core.c */

void oven_init(struct oven_s *o, const struct oven_hal_s *hal,
               const struct oven_limits_s *lim);
void oven_limits_default(struct oven_limits_s *lim);

/* One supervisor tick: read the sensors, run the safety checks, drive
 * the outputs, the buzzer and the watchdog.  Call every OVEN_PERIOD_MS.
 */

void oven_supervise(struct oven_s *o, uint32_t now_ms);

/* One control step: run the mode state machine and the PID on the
 * latest readings and request outputs.  Call after each oven_supervise.
 */

void oven_control(struct oven_s *o, uint32_t now_ms);

/* Write settings and custom profiles that changed, if idle.  Returns
 * true if something was written.
 */

bool oven_nv_flush(struct oven_s *o, uint32_t now_ms, bool force);

/* Commands.  Return 0 or a negative errno (-EBUSY, -EINVAL, -EPERM). */

int  oven_reflow(struct oven_s *o, int profile);
int  oven_bake(struct oven_s *o, int setpoint_c, uint32_t seconds);
int  oven_manual(struct oven_s *o, int heat_pct, int fan_pct);
void oven_stop(struct oven_s *o);
int  oven_fault_clear(struct oven_s *o);
int  oven_select_profile(struct oven_s *o, int profile);
void oven_keys(struct oven_s *o, uint8_t pressed, uint8_t held);

int  oven_setpoint_max(const struct oven_s *o);
void oven_trip(struct oven_s *o, uint16_t faults);
void oven_mark_dirty(struct oven_s *o);

/* Tell the oven, after oven_init, that the watchdog reset it.  It says so
 * on the console, in "status" and on the LCD until a key is pressed.
 */

void oven_watchdog_reset(struct oven_s *o);
const char *oven_mode_name(const struct oven_s *o);
const char *oven_fault_name(int bit);

/* oven_temp.c */

void oven_temp_convert(const struct oven_settings_s *set,
                       const struct t962_temp_s *raw,
                       struct oven_temps_s *out);

/* oven_pid.c */

void    oven_pid_reset(struct oven_pid_s *pid);
int32_t oven_pid_step(struct oven_pid_s *pid,
                      const struct oven_settings_s *set,
                      int16_t sp, int16_t pv, int32_t slope,
                      uint32_t dt_ms);

/* oven_profile.c */

extern const struct oven_profile_s g_oven_builtin[];
extern const uint8_t g_oven_nbuiltin;

bool    oven_profile_at(const struct oven_profile_s *p, uint32_t t_ms,
                        int16_t *sp, int32_t *slope);
int16_t oven_profile_peak(const struct oven_profile_s *p);
uint16_t oven_profile_end(const struct oven_profile_s *p);
int     oven_profile_from_legacy(const uint16_t *table, int ntable,
                                 struct oven_point_s *pts, int maxpts,
                                 bool *lossy);
int     oven_profile_check(const struct oven_point_s *pts, int n,
                           int maxc);
int     oven_profile_pack(const struct oven_point_s *pts, int n,
                          uint8_t *buf, size_t len);
int     oven_profile_unpack(const uint8_t *buf, size_t len,
                            struct oven_point_s *pts, int maxpts);

/* oven_settings.c */

#define OVEN_NV_SIZE         256
#define OVEN_NV_SLOT_SIZE    40
#define OVEN_NV_SLOT_A       0x00
#define OVEN_NV_SLOT_B       0x28
#define OVEN_NV_PROFILE(n)   ((uint8_t)(0x50 + (n) * OVEN_NV_PROFILE_SIZE))
#define OVEN_NV_PROFILE_SIZE 88

enum oven_nv_source_e
{
  OVEN_NV_DEFAULTS = 0,         /* Blank or unreadable: defaults */
  OVEN_NV_LOADED,               /* Valid settings found */
  OVEN_NV_LEGACY                /* Imported the old firmware's layout */
};

struct oven_setting_item_s
{
  const char *name;
  uint8_t  offset;              /* In struct oven_settings_s */
  uint8_t  type;                /* OVEN_SET_U8/U16/I16 */
  int32_t  min, max;            /* Raw */
  uint16_t den;                 /* Shown value = raw / den */
  uint8_t  dec;                 /* Decimal places shown */
};

#define OVEN_SET_U8          0
#define OVEN_SET_U16         1
#define OVEN_SET_I16         2

extern const struct oven_setting_item_s g_oven_setting_items[];
extern const uint8_t g_oven_nsetting_items;

void oven_settings_default(struct oven_settings_s *set);
void oven_settings_validate(struct oven_settings_s *set);
int  oven_settings_load(struct oven_s *o);
int  oven_settings_save(struct oven_s *o);
int  oven_custom_save(struct oven_s *o, int n);

/* Print the whole EEPROM as "eeprom write <off> <hex>" lines: pasted
 * back into the console they restore it.  oven_nv_write_raw is that
 * command: it stops settings being saved until the next restart.
 */

int  oven_nv_dump(struct oven_s *o);
int  oven_nv_write_raw(struct oven_s *o, uint8_t off, const uint8_t *buf,
                       size_t len);
int32_t oven_setting_get(const struct oven_settings_s *set, int id);
int  oven_setting_set(struct oven_settings_s *set, int id, int32_t raw);
int  oven_setting_format(const struct oven_settings_s *set, int id,
                         char *buf, size_t len);
int  oven_setting_parse(int id, const char *str, int32_t *raw);

/* oven_util.c */

uint16_t oven_crc16(const void *buf, size_t len, uint16_t crc);
int  oven_fmt_fixed(char *buf, size_t len, int32_t value, uint16_t den,
                    uint8_t dec);
int  oven_fmt_t16(char *buf, size_t len, int32_t t16);
int  oven_parse_fixed(const char *str, uint16_t den, int32_t *value,
                      const char **end);
void oven_printf(struct oven_s *o, const char *fmt, ...)
     __attribute__((format(printf, 2, 3)));

/* oven_cli.c */

void oven_cli_line(struct oven_s *o, char *line);
void oven_log_line(struct oven_s *o);
void oven_log_header(struct oven_s *o);
void oven_report_events(struct oven_s *o, uint32_t events);

/* oven_ui.c */

struct oven_ui_s
{
  uint8_t  screen;              /* OVEN_UI_* (oven_ui.c) */
  uint32_t splash_until;        /* Boot splash shown until (0: not yet) */
  bool     wdt_seen;            /* Watchdog notice acknowledged */
  uint8_t  sel;                 /* Selected row or grid entry */
  uint8_t  top;                 /* First row shown */
  uint8_t  edit;                /* Custom profile being edited */
  uint8_t  held;                /* Keys held on the last step */
  uint8_t  last_mode;           /* Oven mode on the last step */
  bool     s_fired;             /* Long S press already acted on */
  bool     ended;               /* Reflow screen: run over */
  uint32_t held_ms;             /* When the held keys went down */
  uint32_t rep_ms;              /* Last key repeat */
  uint32_t msg_until;
  const char *msg;              /* Short message on the bottom line */
  int16_t  bake_c;
  int32_t  bake_min;            /* -1 = no timer */
  uint8_t  man_heat;            /* Percent */
  uint8_t  man_fan;
  uint8_t  spp;                 /* Plot: seconds per pixel */
  uint16_t crc;                 /* Of the last frame */
  uint16_t grid[OVEN_LEGACY_NTEMPS]; /* Profile editor, 10 s steps */
  uint8_t  plot[OVEN_LCD_W];    /* Measured trace, y + 1 per x */
  uint8_t *fb;                  /* OVEN_LCD_SIZE bytes, the caller's */
};

void oven_ui_init(struct oven_ui_s *ui, struct oven_s *o, uint8_t *fb);

/* Bitmaps from the legacy firmware (oven_bitmaps.c, tools/mkbitmaps.py):
 * rows of (w + 7) / 8 bytes, MSB leftmost, 1 = on.
 */

struct oven_bitmap_s
{
  uint8_t w;
  uint8_t h;
  const uint8_t *data;
};

extern const struct oven_bitmap_s oven_bmp_graph;   /* Plot grid, labels */
extern const struct oven_bitmap_s oven_bmp_select;  /* <F1 >F2 .. S SEL */
extern const struct oven_bitmap_s oven_bmp_edit;    /* <F1 >F2 -F3 +F4 S */
extern const struct oven_bitmap_s oven_bmp_stop;    /* S in a circle */
extern const struct oven_bitmap_s oven_bmp_f3edit;  /* F3 EDIT */

/* The 128x64 boot splash (oven_splash.c, from tools/mksplash.py) */

extern const uint8_t oven_splash[OVEN_LCD_SIZE];

/* Feed the keys held now; draws the screen into ui->fb (the /dev/fb0
 * format, it can be the driver's own memory).  Returns true if the
 * screen changed.
 */

bool oven_ui_step(struct oven_ui_s *ui, struct oven_s *o, uint8_t held,
                  uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* __APPS_T962_OVEN_CORE_OVEN_H */

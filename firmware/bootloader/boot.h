/****************************************************************************
 * bootloader/boot.h
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The boot loader's portable core (update.c, image.c) and the hardware
 * layer it calls (lpc2134.c on the board, host.c in the tests).
 *
 ****************************************************************************/

#ifndef __BOOTLOADER_BOOT_H
#define __BOOTLOADER_BOOT_H

#include <stddef.h>
#include <stdint.h>

#include "t962_bootloader.h"

#define BOOT_VERSION        "1.0.0"
#define BOOT_BAUD           115200
#define BOOT_IDLE_MS        60000   /* Wait for a transfer, if the firmware is good */
#define BOOT_PAGE           1024    /* Bytes per flash write */

/* Why the loader is waiting for a transfer */

enum boot_reason_e
{
  BOOT_NO_FIRMWARE,                 /* No valid image at T962_APP_BASE */
  BOOT_REQUESTED,                   /* The firmware asked for it */
  BOOT_KEYS                         /* F1 and F4 held at reset */
};

/* image.c */

uint32_t boot_crc32(uint32_t crc, const uint8_t *p, size_t n);
const char *boot_check_image(void);   /* NULL if the image is good */

/* update.c */

unsigned boot_sector_of(uint32_t addr);
void boot_update_loop(enum boot_reason_e reason);
extern unsigned boot_idle_ms;      /* Time to wait, if the firmware is good */

/* The hardware layer */

int hw_getc(unsigned ms);            /* -1 after ms with nothing received */
void hw_putc(int c);
void hw_puts(const char *s);
void hw_led(int on);
void hw_lcd_line(unsigned page, const char *s);  /* Centred; NULL clears */
void hw_lcd_bar(unsigned page, uint32_t done, uint32_t total);
int hw_erase(unsigned sector);        /* 0 on success */
int hw_program(uint32_t addr, const void *buf, unsigned len);
const uint8_t *hw_flash(uint32_t addr);
void hw_reset_planned(void) __attribute__((noreturn));

#endif /* __BOOTLOADER_BOOT_H */

# T-962 firmware (NuttX)

A rewrite of the T-962 reflow oven firmware on [Apache NuttX](https://nuttx.apache.org/),
for the stock controller board documented in `../hardware/T-962`. The previous
bare-metal firmware is kept in `../legacy` for reference.

Status: **bring-up**. The board boots NuttX with a console on UART0
and keeps the heater and fans in a safe state. There are no oven functions yet.

## Layout

| Path | What |
|---|---|
| `nuttx/`, `apps/` | NuttX and nuttx-apps, git submodules pinned to `nuttx-13.1.1` |
| `patches/nuttx/` | Our changes to NuttX, applied by `make` (written to be sent upstream) |
| `boards/t962/` | Out-of-tree NuttX board: clocks, pin map, start-up, configs |
| `t962-apps/` | Our applications, linked into the apps tree as `apps/external` |

## Building

Needs `arm-none-eabi-gcc`, `make` and kconfig-frontends (`kconfig-conf`,
`kconfig-mconf`).

    git submodule update --init
    cd firmware
    make                    # applies patches, configures 'bringup', builds
    make CONFIG=<name>      # another config from boards/t962/configs/
    make menuconfig         # then 'make savedefconfig' to keep the change
    make size

The image is `nuttx/nuttx.hex`.

## Flashing

Use [lpc21isp](https://sourceforge.net/projects/lpc21isp/) and a 3.3 V USB-serial
adapter on the ISP header J1 (1 = P0.14/ISP, 2 = RESET, 3 = TXD0, 4 = RXD0, 5 = GND).
Hold ISP low while resetting the board to enter the boot loader, then:

    make flash FLASH_TTY=/dev/ttyUSB0

If your adapter drives RESET and ISP from DTR/RTS, add `FLASH_OPTS=-control`.
lpc21isp writes the vector checksum the boot ROM needs. The console runs at
115200 8N1 on the same pins.

## Board notes

- CPU: LPC2134/01 (or LPC2144) with 128 kB flash and 16 kB RAM, running at
  55.296 MHz (11.0592 MHz crystal × 5).
- The heater (P0.9) and cooling fan (P0.8) are **active low** through two
  74HC04 inverters. `lpc214x_boardinitialize()` drives them high (off) right
  after reset, before the console or the OS start. All other outputs are set
  then too (see `boards/t962/src/t962.h`).
- UART1 is disabled because its pins are the heater and fan outputs. Upstream
  NuttX always claimed them; patch 0001 makes UART1 optional.
- The top 32 bytes of RAM are left free for the boot ROM's IAP routines.
- The red LED (P0.31) shows OS status: on once the OS is running, blinking
  after a crash. A crash also forces the heater and fan off.

## Configs

| Config | What |
|---|---|
| `bringup` | OS, console and a heartbeat only |
| `hwtest` | All board drivers plus `t962-apps/hwtest`: prints the EEPROM and the thermocouples, draws the keys on the LCD, feeds the watchdog. F1 toggles the electronics fan, F2 the cooling fan at 30%, S beeps. It never turns the heater on. |

## Drivers

All in `boards/t962/src/`, registered by `board_late_initialize()`. Apps
include `<arch/board/t962_io.h>` for the channel numbers, key bits and the
`/dev/temp` record.

| Device | Driver | Notes |
|---|---|---|
| `/dev/pwm0` | NuttX PWM, `t962_pwm.c` | Channels 4 (cooling fan) and 6 (heater), one shared period (1–100 Hz, default 5 Hz). Duty is the time the load is ON. 0% and 100% switch the pin to GPIO, so off never depends on the PWM. |
| `/dev/watchdog0` | NuttX watchdog, `t962_wdt.c` | LPC214x WDT; cannot be stopped once started |
| `/dev/buttons` | NuttX buttons, `t962_buttons.c` | Polled every 10 ms, two equal samples to debounce |
| `/dev/buzzer`, `/dev/sysfan` | NuttX GPIO, `t962_gpio.c` | 1 = on |
| `/dev/fb0` | NuttX framebuffer, `t962_lcd.c` | KS0108 128x64, row-major 1 bpp, MSB leftmost; `FBIO_UPDATE` sends the touched pages. FBIOSET_POWER switches the backlight. |
| `/dev/eeprom` | NuttX 24xx EEPROM | AT24CS02 at 0x50, through the polled I2C master in `t962_i2c.c` |
| `/dev/temp` | `t962_temp.c` | TC1–TC4 from MAX31850K (1-Wire, channel = AD strap), MAX31855 (SC18IS602B, channel = SS) or the TLC272 + ADC path (TC1, TC2, only if no MAX318xx is found). A DS18B20 gives the analog cold junction. |

Timer 1 runs free at PCLK. It times the 1-Wire and LCD busy waits and samples
the ADC at 2 kHz: 64-sample blocks scaled to 14 bits.

The 1-Wire bus is bit-banged on P0.7. Interrupts are off only for the timed
part of each slot (at most about 62 µs). After Convert T the line is driven
high to power the parasitic DS18B20. Each `/dev/temp` read collects the
previous conversion and starts the next, so it only waits about 100 ms when
none is running.

## Memory budget

| | bringup | hwtest | Of |
|---|---|---|---|
| Flash | 42.1 kB | 63.6 kB | 128 kB |
| Static RAM (.data + .bss) | 1.5 kB | 2.9 kB (1 kB is the framebuffer) | 16 kB |
| Idle stack | 0.75 kB | |
| Heap (task stacks, TCBs, buffers) | about 14 kB free at boot | |

NSH is not used; the firmware will have its own small command line.

## Upstream patches

| Patch | Why |
|---|---|
| `0001-lpc214x-make-UART1-optional` | UART1's pins are the heater and fan outputs |
| `0002-lpc214x-early-board-init-hook` | Lets the board set safe output levels before the OS starts |

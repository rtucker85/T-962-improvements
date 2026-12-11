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
  after a crash.

## Memory budget (bringup config)

| | Used | Of |
|---|---|---|
| Flash | 41.6 kB | 128 kB |
| Static RAM (.data + .bss) | 1.5 kB | 16 kB |
| Idle stack | 0.75 kB | |
| Heap (task stacks, TCBs, buffers) | about 14 kB free at boot | |

NSH is not used; the firmware will have its own small command line.

## Upstream patches

| Patch | Why |
|---|---|
| `0001-lpc214x-make-UART1-optional` | UART1's pins are the heater and fan outputs |
| `0002-lpc214x-early-board-init-hook` | Lets the board set safe output levels before the OS starts |

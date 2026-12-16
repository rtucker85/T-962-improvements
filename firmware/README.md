# T-962 firmware (NuttX)

A rewrite of the T-962 reflow oven firmware on [Apache NuttX](https://nuttx.apache.org/),
for the stock controller board documented in `../hardware/T-962`. The previous
bare-metal firmware is kept in `../legacy` for reference.

Status: **waiting for hardware**. The board drivers, the oven application
(control, safety, settings, LCD UI and serial command line) and the
diagnostics for the board are written. They are tested on the PC, against
a simulated oven, both as the plain C core and as the whole NuttX firmware
on NuttX's PC target. **None of it has run on the controller or an oven
yet**: it still needs calibration, PID tuning and a check that every fault
switches the heater off on real hardware.

## Layout

Paths and commands in this README are relative to `firmware/`.

| Path | What |
|---|---|
| `nuttx/` | NuttX, a git submodule on [rtucker85/nuttx](https://github.com/rtucker85/nuttx) `release-13.1.1`: release `nuttx-13.1.1` plus our commits (see [NuttX changes](#nuttx-changes)) |
| `apps/` | nuttx-apps, a git submodule pinned to `nuttx-13.1.1` |
| `boards/t962/` | Out-of-tree NuttX board: clocks, pin map, start-up, configs |
| `t962-apps/` | Our applications, linked into the apps tree as `apps/external` |
| `t962-apps/oven/core/` | The oven application core: plain C, no NuttX, also built on the PC |
| `boards/t962sim/` | The same firmware on NuttX's PC target (`make sim`), its devices simulated |
| `bootloader/` | The boot loader in the first 8 kB of flash: takes new firmware over the console port (see [Boot loader](#boot-loader)) |
| `test/` | PC builds: HMI simulator, scenario runners, unit tests |
| `tools/` | `mksplash.py`, which draws the boot splash; `mkbitmaps.py`, which converts the legacy firmware's LCD bitmaps; `mkimage.py`, which makes the flash images; `t962-update.py`, which sends firmware to the boot loader |

## Building

Needs `arm-none-eabi-gcc`, `make`, Python 3 and kconfig-frontends
(`kconfig-conf`, `kconfig-tweak`, and `kconfig-mconf` for menuconfig). The
PC build (`make sim`) also needs a host gcc and `rsync`.

    git submodule update --init
    cd firmware
    make                    # configures 'bringup', builds
    make CONFIG=<name>      # another config from boards/t962/configs/
    make menuconfig         # then 'make savedefconfig' to keep the change
    make size

`make` also builds the boot loader and writes two images to `build/`:

| Image | What | Load it with |
|---|---|---|
| `build/t962-flash.hex` | The boot loader and the firmware | `make flash` (lpc21isp, ISP link): the first time, or to recover |
| `build/t962-update.bin` | The firmware alone, with its length and CRC-32 | `make update` (the boot loader, console port) |

Don't flash NuttX's own `nuttx/nuttx.hex`: it is linked to run at
0x2000, behind the boot loader, and has neither the boot loader nor the
CRC.

## Continuous integration

`.github/workflows/firmware.yml` runs on every push to `master` or
`nuttx-firmware` that changes `firmware/` or `.github/ci/`. In an Arch Linux
container with the development PC's exact toolchain it:

1. runs the unit tests and the scenarios (`make -C test test`);
2. builds the whole firmware for NuttX's PC target and runs
   `test/scenarios-nuttx` against it (`make sim-test`);
3. runs the boot loader's update path on the PC against
   `tools/t962-update.py` (`make -C bootloader test`);
4. builds `bringup`, `hwtest` and `oven` for the board;
5. if all of that passed, replaces the
   [`firmware-latest`](https://github.com/rtucker85/T-962-improvements/releases/tag/firmware-latest)
   prerelease with each config's `.hex` (boot loader and firmware, for
   lpc21isp), `.bin` (for `make update`), `.elf` and memory report.
   Only the latest build is kept.

The oven's memory report is on each run's summary page.

The toolchain is in `.github/ci/`, shared with the CIs of other
repositories and kept identical in each:

- `toolchain.txt` names an Arch Linux Archive snapshot and every package
  version (arm-none-eabi-gcc 16.2.0, binutils 2.47, newlib 4.6.0, gcc
  16.2.1, kconfig-frontends, ...);
- `arch-setup.sh` installs them, builds the AUR ones, and fails on any
  difference;
- `pin-host.sh` rewrites `toolchain.txt` from the PC after an upgrade
  (then copy `.github/ci/` to the other repositories too);
- `publish-latest.sh` replaces the `firmware-latest` release.

To try the workflow before pushing, run it locally with
[act](https://github.com/nektos/act), which skips the release step:

    act push -W .github/workflows/firmware.yml -j build \
        -P ubuntu-24.04=catthehacker/ubuntu:act-24.04

## Flashing

**The firmware has not run on real hardware yet.** Try `bringup`, then
`hwtest` (it never turns the heater on) on the controller before `oven`,
and stay with the oven while it heats.

The first time, the boot loader and the firmware go in together through
the chip's ISP (the boot ROM's serial loader, with a link on J1). After
that, new firmware goes in through our boot loader, over the same console
cable and with no link: see [Updating](#updating).

1. **Get an image.** Build it (`make CONFIG=oven`, image
   `build/t962-flash.hex`) or download `t962-<config>.hex` from the
   [`firmware-latest`](https://github.com/rtucker85/T-962-improvements/releases/tag/firmware-latest)
   release.
2. **Keep a way back.** The legacy firmware builds and flashes from
   `../legacy` (`make`, `make flash`); that also overwrites the boot
   loader. The new firmware leaves the legacy settings
   in the EEPROM until its first save, and prints them as `eeprom write`
   lines first (see [Settings](#settings)); keep that console output.
3. **Power.** The controller runs from a +12 V rail, which feeds its 5 V
   regulator (U1, LM2575) and then the 3.3 V supply. In the oven that 12 V
   comes from the oven's own supply, so the oven must be plugged in, with
   mains live inside the open case: keep clear of the mains side. The
   alternative is a 12 V bench supply on the controller's 12 V input.
   (The KiCad redraw doesn't yet show where the 12 V enters the board.)

   **Unplug the heater first.** While the CPU sits in reset or in the
   boot ROM's ISP, no code drives the heater output (P0.9), and on the
   stock board the heater can turn on and stay on: on one oven it heated
   past 200 °C during a failed ISP attempt. Disconnect the heater SSR's
   control lead from the board, or run the controller from a bench supply
   with the oven unplugged, for the whole time the ISP link is fitted.
   The fix is two 10 kΩ pull-ups, R41 and R42 in the KiCad project: P0.9
   and P0.8 to +5 V, which hold the heater and fan off whenever the pins
   are inputs.
4. **Connect** a 3.3 V USB-serial adapter to the ISP header J1, with the
   board unpowered. TX and RX cross over. Leave the adapter's VCC
   unconnected: the board makes its own 3.3 V.

   | J1 | Signal | LPC2134 | Adapter | FTDI TTL-234X-3V3 wire |
   |---|---|---|---|---|
   | 1 | ISP (P0.14), 4k7 pull-up | pin 41 | see step 5 | (green RTS#: leave off) |
   | 2 | RESET, 10k pull-up | pin 57 | see step 5 | |
   | 3 | TXD0 (P0.0) | pin 19 | RXD | yellow |
   | 4 | RXD0 (P0.1) | pin 21 | TXD | orange |
   | 5 | GND | | GND | black |

   (The wire colours are FTDI's usual scheme for its TTL cables, the
   TTL-232R-3V3 included: check them against the label on yours.) If the
   boot loader never answers at all, swap the RXD and TXD wires.
5. **Enter the boot ROM's ISP.** Link J1 pin 1 (ISP) to the board's own
   ground (J1 pin 5, or any ground point on the board), then power the
   board. Don't ground ISP through the adapter's GND wire alone: the boot
   ROM samples ISP once, at reset, and a ground that only reaches the
   board through the adapter makes that hit and miss. In the ISP
   the backlight is on, the LCD is blank and the red LED is off. With an adapter that
   brings out both DTR and RTS, wire DTR to RESET and RTS to ISP and add
   `FLASH_OPTS=-control` to the commands below instead. The TTL-234X has
   no DTR, so use the link. Don't leave RTS wired to ISP for normal use:
   many terminal programs drive RTS when they open the port, and the
   board would then go to the ISP on every reset.
6. **Flash** with [lpc21isp](https://sourceforge.net/projects/lpc21isp/),
   which writes the vector checksum the boot ROM needs:

       make flash FLASH_TTY=/dev/ttyUSB0
       make flash FLASH_TTY=/dev/ttyUSB0 HEX=~/Downloads/t962-oven.hex

   It runs at 9600 baud and takes about 3½ minutes. The crystal divides
   exactly to 115200 baud, so `FLASH_BAUD=115200` (or 38400) may well
   work too and is much faster; untested. The ISP
   measures the baud rate from the first byte it receives and keeps it
   until the next reset, so a stray byte sent before lpc21isp's `?`
   locks it to a wrong rate and lpc21isp reports `no answer on '?'`.
   To avoid one:

   - Close any terminal on the port first.
   - Set the port to the baud rate *before* resetting into the ISP
     (`stty -F /dev/ttyUSB0 9600`). Linux keeps a port's last baud rate,
     and switching it (say from the console's 115200) can glitch the
     adapter's TX line.

   After a failed attempt, reset into the ISP again before retrying.

7. **Check it.** Remove the ISP link, power-cycle the board, and open
   the console at 115200 8N1 on the same port (e.g.
   `picocom -b 115200 /dev/ttyUSB0`). The console echoes what you type,
   takes CR or LF as the end of a line and sends CR LF. `bringup` prints its uptime and
   heap every few seconds; `oven` shows its banner, and `sys` and
   `status` show that it is healthy.

### Updating

With the boot loader in place, new firmware goes in over the console
port (J1 pins 3-5 only), at 115200 baud. That takes about 23 s for the
oven firmware:

    make CONFIG=oven
    make update FLASH_TTY=/dev/ttyUSB0
    tools/t962-update.py -p /dev/ttyUSB0 ~/Downloads/t962-oven.bin

`t962-update.py` types `update` at the oven's console. The oven refuses
while it heats; when idle (or stopped by a fault) it switches the heater
and fan off and resets into the boot loader, which then takes the image by
XMODEM-1K. The oven's LCD shows the boot loader's progress. Close any
terminal on the port first.

`bringup` and `hwtest` have no `update` command. To reach the boot loader
from them, or from a firmware that hangs, hold **F1 and F4** while
powering the board, then:

    make update FLASH_TTY=/dev/ttyUSB0 UPDATE_OPTS=--no-request

Any XMODEM sender works as well (`sx -k`, minicom, Tera Term): send the
`.bin`, not the `.hex`.

### Boot loader

`bootloader/` is our own, about 4 kB in flash sectors 0-1. After every
reset it first drives the heater and cooling fan outputs off and blanks
the LCD, which otherwise keeps what it showed before the reset (and what
the floating bus wrote to it during the reset) until the firmware draws
every pixel. Then it checks the firmware at 0x2000 (its length word at 0x2014 and the CRC-32
after it) and starts it, unless:

- there is no valid firmware;
- the firmware asked for the loader (`update`); or
- F1 and F4 are held at reset.

Then it waits for an image on UART0 at 115200 8N1, LED blinking. The LCD
says why and shows the transfer: waiting, a progress bar while receiving,
then done or failed. If the firmware is good and nothing arrives within a minute, it starts the
firmware. A new image's first page (its vector table and length) is
written last, so a transfer that is cut short leaves the loader waiting
for another, never a half-written firmware that runs. Its vector table
sends every exception on to the firmware's, so NuttX runs at 0x2000
unchanged apart from its link address.

The boot ROM's ISP stays available underneath (`make flash`), so a broken
boot loader can always be replaced the same way the first one went in.
`make -C bootloader test` runs the update path on the PC against
`tools/t962-update.py`; the layout the two sides share is in
`boards/t962/include/t962_bootloader.h`.

### Updating the boot loader

The oven firmware carries the boot loader it was built with
(`CONFIG_T962_BOOT_UPDATE`, about 4 kB), and can install it without the
ISP link. After loading the firmware with `make update`:

    make update-boot FLASH_TTY=/dev/ttyUSB0

That types `bootloader update` at the console; `bootloader` alone says
whether the one in flash is this firmware's. The oven must be idle.
Writing takes about a second, with interrupts off. Sector 0 is erased
first and written last, so if the write is cut short there is no valid
vector checksum and the chip starts in ISP by itself: `make flash`
recovers it. The build refuses a boot loader with a Code Read Protection
value at 0x1fc, which would lock out ISP.

## Board notes

- CPU: LPC2134/01 (or LPC2144) with 128 kB flash and 16 kB RAM, running at
  55.296 MHz (11.0592 MHz crystal × 5). The first 8 kB of flash hold the
  boot loader; the firmware is linked at 0x2000 and has 120 kB.
- The heater (P0.9) and cooling fan (P0.8) are **active low** through two
  74HC04 inverters. `lpc214x_boardinitialize()` drives them high (off) right
  after reset, before the console or the OS start. All other outputs are set
  then too (see `boards/t962/src/t962.h`).
- UART1 is disabled because its pins are the heater and fan outputs. Upstream
  NuttX always claimed them; our NuttX branch makes UART1 optional.
- The top 32 bytes of RAM are left free for the boot ROM's IAP routines.
- The red LED (P0.31) shows OS status: on once the OS is running, blinking
  after a crash. A crash also forces the heater and fan off.

## Configs

| Config | What |
|---|---|
| `bringup` | OS, console and a heartbeat only |
| `hwtest` | All board drivers plus `t962-apps/hwtest`: prints the EEPROM and the thermocouples, draws the keys on the LCD, feeds the watchdog. F1 toggles the electronics fan, F2 the cooling fan at 30%, S beeps. It never turns the heater on. |
| `oven` | The oven: all drivers plus `t962-apps/oven` |
| `boards/t962sim/configs/oven` | The oven firmware for NuttX's PC target, for `test/build/t962-nxsim` (`make sim`) |

## Drivers

All in `boards/t962/src/`, registered by `board_late_initialize()`. Apps
include `<arch/board/t962_io.h>` (`boards/t962/include/t962_io.h`) for the channel numbers, key bits and the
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

## The oven application

`t962-apps/oven/core/` holds everything that decides anything. It talks to
the hardware only through `struct oven_hal_s` (`t962-apps/oven/core/oven.h`), so the same
code runs on the oven (`oven_main.c`) and on the PC (`test/`).

| File | What |
|---|---|
| `oven_core.c` | Modes (idle, reflow, bake, manual, fault), commands, the control step |
| `oven_safety.c` | The supervisor: reads the sensors, checks, drives the outputs, feeds the watchdog |
| `oven_pid.c` | Fixed-point PID: derivative on the measurement, anti-windup, feed-forward |
| `oven_temp.c` | Raw `/dev/temp` readings to calibrated temperatures, control = hottest selected TC |
| `oven_profile.c` | Profiles as (time, temperature) points; the legacy built-ins |
| `oven_settings.c` | EEPROM layout, A/B settings slots with CRC, legacy import |
| `oven_cli.c` | Serial commands and the run log, compatible with the legacy firmware |
| `oven_ui.c` | LCD screens and keys, drawing into the `/dev/fb0` memory |

On the oven, four tasks share the core under one lock: the supervisor (every
250 ms, the only task that drives the heater, fan and watchdog), the control
step (after each supervisor tick), the UI (every 50 ms) and the command line.

### Safety

The supervisor does not trust the control step. Any of these latches FAULT
(heater off, fan on while above 50 °C, alarm until a key is pressed):

| Fault | When | Default |
|---|---|---|
| OVERTEMP | any usable TC above the limit, in any mode | 300 °C |
| HEATER STUCK | heater off for 45 s, then 10 °C above the lowest reading since | any mode |
| CONTROL HUNG | the control step has not run | 1 s |
| IDLE HEAT | heat requested while idle | any mode |
| TC FAULT | a selected TC open, shorted or failing, 3 reads in a row | while running |
| NO READINGS | no new readings | 2 s, while running |
| OVER PEAK | any TC this far above the run's peak setpoint | 25 °C, while running |
| TC SPREAD | the selected TCs this far apart | 30 °C, while running |
| NO RISE | heater at 90 % or more for 60 s without 5 °C of rise | while running |

The limits are Kconfig options (`T962_OVEN_*`), not user settings. Setpoints
are limited to the over-temperature limit minus the peak margin (275 °C).
Manual mode caps the heater at 50 % and stops after 5 minutes. The watchdog
(2 s) resets the board if the supervisor itself stops; the outputs are off
from reset. After a watchdog reset the LCD says so (any key dismisses the
notice), the console prints it, and `status` and `sys` show `reset=watchdog`.
Holding S for 2 s on the fault screen (or `fault clear`) leaves
FAULT once the cause has gone.

### Front panel

| Screen | F1 | F2 | F3 | F4 | S |
|---|---|---|---|---|---|
| Main menu | About | Setup | Bake/manual | Select profile | Run the profile |
| Setup | Row up | Row down | Value − | Value + | Back (last row: manual mode) |
| Bake | Setpoint − | Setpoint + | Timer − | Timer + | Hold 1 s: start. Short: back / stop |
| Manual | Heater − | Heater + | Fan − | Fan + | Hold 1 s: start. Short: back / stop |
| Select profile | Previous | Next | Edit (custom) | | Back |
| Edit profile | Time − 10 s | Time + 10 s | Temperature − | Temperature + | Save |
| Reflow | | | | | Stop |

Any key silences the done beep and the fault alarm. At power-up a splash
(drawn by `tools/mksplash.py` into `t962-apps/oven/core/oven_splash.c`) shows the firmware
version for 2.5 s; any key skips it.

The plot screens use the legacy firmware's graphics, converted by
`tools/mkbitmaps.py` into `t962-apps/oven/core/oven_bitmaps.c`: the grid with its degree
and minute labels, and the key legends down the right edge. Profiles longer
than 8 minutes are drawn compressed, with minute ticks in place of labels.

### Serial commands

The legacy commands are kept, so `legacy/serial-control.py` still works:
`about`, `help`, `list profiles`, `list settings`, `select profile <n>`,
`reflow`, `bake <C> [<s>]`, `stop`, `setting <id> <value>`,
`dump profile <n>`, `values`, `quiet`. New: `fault [clear]`,
`pid <kp> <ki> <kd>`, `manual <heat%> <fan%>`,
`profile set <1|2> <s>:<C> ...`, `profile clear <1|2>`,
`eeprom dump` and `eeprom write <offset> <hex>` (standby only, see
Settings), and `status`, one line for scripts:

    status mode=BAKE faults=NONE temp=54.8 set=120.0 heat=100 fan=3 run=19 profile=0 reset=normal

On the board, `update` hands over to the boot loader for new firmware
(see [Updating](#updating)); not while heating. `bootloader [update]`
checks or installs the boot loader built into the firmware (see
[Updating the boot loader](#updating-the-boot-loader)).

On the NuttX builds, `sys [clear]` shows what the firmware itself uses:
uptime, reset cause, free heap, each task's stack high-water mark (with
`CONFIG_STACK_COLORATION`, on in the `oven` config), the longest each task
has held the shared lock, and how late the supervisor's 250 ms tick has run:

    Up 393 s, reset: normal.  Heap free 66694096 bytes (largest 66632232).
    Task          stack used/size  lock held max
    supervisor     2472/66736       63 ms
    control        2792/66728       76 ms
    ui             2120/66736       10 ms
    command line   3256/67496        1 ms
    Supervisor late by up to 21 ms (period 250 ms).

(That is the PC build; its stacks and heap are larger than the board's.)

Builds with `CONFIG_T962_OVEN_DEBUG` (the simulator's) also have
`debug hang|stall supervisor|control|ui`, which hang a task holding the
lock or stop it without, to test the supervisor and the watchdog.

While running, a CSV line is printed every 250 ms in the legacy format
(`Time, Temp0..3, Set, Actual, Heat, Fan, ColdJ, Mode`, heater and fan on
the legacy 0–255 scale).

### Settings

| Id | Setting | Default |
|---|---|---|
| 0 | Min fan % (while heating) | 3 |
| 1 | Done beep, s | 1.0 |
| 2–9 | TC1–TC4 gain and offset (°C) | 1.000, 0.00 |
| 10–13 | PID Kp (%/°C), Ki (%/(°C·s)), Kd (%/(°C/s)), Kff (% per °C/s of setpoint slope) | 7.84, 0.05, 24.51, 0 |
| 14 | Setpoint look-ahead on rising ramps, s | 5 |
| 15 | Control TCs, bit mask (TC1 = 1) | 3 |
| 16 | Bake setpoint, °C | 100 |

Kp and Kd are the legacy firmware's tuning. Its Ki gave an integral time of
about 1250 s, which leaves a bake a few degrees low for most of an hour (so
its timer may never start); 0.05 settles within minutes on the thermal model.
**All of the tuning needs checking on a real oven.**

The 256-byte EEPROM holds two settings slots (written alternately, each
with a sequence number and CRC, so a power cut while saving keeps the
previous settings) and two custom profiles of up to 42 points. On first
boot after the legacy firmware, its settings (at 0x62) and custom profiles
are imported, but nothing is written until the first change is saved: the
console prints the whole EEPROM as `eeprom write` lines first, so pasting
them back restores the legacy contents (to go back to the old firmware).
`eeprom dump` prints the same at any time. Settings are saved 2 s after the
last change, never while running.

## Simulator and tests

`test/` builds the application core on the PC, against a thermal model of the
oven and its sensors (`test/sim/plant.c`). Needs gcc and, for the window,
SDL2.

    cd firmware
    make -C test        # test/build/: t962-sim, t962-simh, t962-nxsim, unit-tests
    make -C test test   # unit tests and every scenario

### HMI simulator

    test/build/t962-sim [-s analog|max31850|max31855] [-n tcs] [-E eeprom.bin] [--pcb]

A window with the LCD, the five keys (click, or F1–F4/1–4 and S/Space),
heater and fan bars, buzzer and electronics fan lamps, a live chart of the
thermocouples, setpoint, PCB temperature, heater and fan, and the serial
console. Type commands in the terminal, or connect a serial program to the
pseudo terminal it prints. The buzzer sounds.

| Key | |
|---|---|
| + / − | Speed ×1 … ×100 |
| P | Pause |
| [ / ] | Chart window |
| Shift+1…4 | Cycle a TC fault: open, short, loose (falls off), comm errors, stuck |
| H | Heater: stuck on, dead, ok |
| F, D, R | Fan dead, drawer open, sensor read errors |
| C, W | Hang the control step / the supervisor (watchdog) |
| 0 | Reset the controller |
| M | Mute |
| F12 | Screenshot |

`-E` keeps the settings EEPROM in a file between runs. `--legacy-eeprom`
starts from a legacy firmware image to try the import. `-e "<script line>"`
runs scenario commands first (e.g. `-e "cli reflow" -e "wait 200"`), and
`--shot <file.bmp>` saves one frame and exits.

### The real firmware on the PC

The simulators above run the oven's core directly. `make sim` builds the
whole NuttX firmware for NuttX's PC target instead: `oven_main.c`, its four
tasks and lock, the device drivers' interfaces and the watchdog, unchanged.
Only the board underneath is different (`boards/t962sim`): each device the
oven opens sends its I/O over a pseudo terminal to `test/build/t962-nxsim`,
which runs the thermal model, keeps the EEPROM and draws nothing.

    cd firmware
    make sim                    # build/sim: worktrees of nuttx and apps
    make sim-test               # the scenarios in test/scenarios-nuttx
    test/build/t962-nxsim       # interactive (finds build/sim/nuttx/nuttx)

When the watchdog fires, the firmware's process exits and `t962-nxsim`
starts it again, as a reset restarts the real controller: the oven keeps
its heat and the EEPROM its settings. Interactively, typed lines go to the
oven's console and `!` lines are scenario commands (`!press S`,
`!inject tc1 open`, `!lcd`).

The scenarios in `test/scenarios-nuttx` cover what only this build can
test: a full reflow through the real tasks with the console busy, the
keys, a thermocouple fault, each task hanging with and without the lock
(the supervisor switches the outputs off, the watchdog resets), settings
surviving a reset, and the legacy EEPROM import. NuttX time runs 20 times
faster than real time (`-x 2000`), so they take about 40 s. Stack sizes
and timing here are a PC's, not the LPC2134's.

### Scenarios

`test/build/t962-simh` runs scenario scripts (`test/scenarios/*.t962`) as fast as
the PC allows. Each starts from a fresh oven. Commands set up the hardware
(`sensor`, `eeprom legacy`), drive it (`cli`, `press S 1.5`, `inject tc1 open`,
`wait`, `waitfor mode FAULT 30`) and check it (`expect fault NO_RISE`,
`expect maxerr < 25`, `expect console Done`). `test/sim/script.h` lists them
all. The scenarios cover reflow on each sensor path, bake with a timer,
manual mode, every fault and the watchdog, the command line, settings
persistence, the legacy EEPROM import and the front panel.

### The thermal model

Three lumped masses (heater elements, chamber, PCB) with losses to ambient,
the fan and the open drawer, thermocouple lag, and per-path sensor models:
analog ADC counts above the cold junction with gain error and noise and a
9-bit DS18B20, or MAX318xx 0.25 °C steps. The parameters are **estimates**
(about 2 °C/s from cold at full power, under 1 °C/s near 230 °C), not
measurements. Fit them with `param <name> <value>` to logs from the real
oven before reading anything into absolute tracking numbers: the scenario
limits are regression limits for the model.

## Memory budget

`make size` prints the build's flash and RAM against the chip, how the RAM
is split at boot, and the flash and RAM of each component, from the linker
map (`tools/memreport.py`).

| | bringup | hwtest | oven | Of |
|---|---|---|---|---|
| Flash | 41.1 kB | 62.3 kB | 100.9 kB | 120 kB (128 kB less the boot loader's 8 kB) |
| Static RAM (.data + .bss) | 1.5 kB | 2.9 kB | 4.1 kB | 16 kB |

The idle stack is 0.75 kB. The legacy bitmaps take 1.5 kB of flash. The oven's four task stacks (5.4 kB) come from the
heap, which has about 11 kB at boot.

NSH is not used; the oven has its own small command line.

## NuttX changes

The `nuttx` submodule follows `release-13.1.1` of
[rtucker85/nuttx](https://github.com/rtucker85/nuttx): the `nuttx-13.1.1`
release with these commits on top, each written to be sent upstream. The
fork's `master` carries the same commits rebased onto upstream NuttX
`master`, which builds every config but has not been tested further.

| Commit | Why |
|---|---|
| `arch/lpc214x: make UART1 optional` | UART1's pins are the heater and fan outputs |
| `arch/lpc214x: add an early board initialization hook` | Lets the board set safe output levels before the OS starts |

It also carries some earlier fixes for other boards (SAM3/4 TWI and HSMCI
warnings, s32k3, the at24xx erase state ioctl, MT25Q512 flash). They don't
affect the T-962 build.

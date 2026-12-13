T-962 reflow oven improvements
==============================
Custom firmware and documentation for the cheap T-962 reflow oven, using its
_existing_ controller board.

This fork adds two pieces of work to the original project:

- **The controller board, redrawn in KiCad** ([`hardware/`](hardware/)): a
  KiCad schematic of the stock board, checked against the original
  `schematic-T962.pdf` (T962A v0.2), plus the thermocouple interfaces the
  new firmware supports.
- **A new firmware, written from the ground up on
  [Apache NuttX](https://nuttx.apache.org/)** ([`firmware/`](firmware/README.md)),
  with a PC simulator of the oven so it can be developed and tested without
  one.

The original firmware is kept, unchanged, in [`legacy/`](legacy/).

> **Status:** the new firmware runs on a T-962 (LPC2134 controller), but
> **it has not done a reflow yet**. Use `legacy/` for real boards until it
> has.
>
> - Bench, heater unplugged: the cooling fan, buzzer, fault alarm, front
>   panel and both thermocouples work. The no-rise, heater-stuck and
>   over-temperature faults trip, and the fan runs at full speed above
>   50 °C after a fault.
> - In the oven: manual heating, and bake holds at 100 °C (1.6 °C
>   overshoot) and 200 °C (about 7 °C overshoot).
> - Still to do: a reflow, calibration (TC2 reads about 20 °C below TC1
>   at 200 °C), PID tuning, the spread and open-thermocouple faults, and
>   a cold-junction and ADC glitch seen once during the 200 °C hold.

## Hardware: the KiCad redraw

[`hardware/T-962/`](hardware/T-962/) is a hierarchical KiCad schematic of the
controller, one sheet per block: CPU (LPC2134), PSU, keypad, LCD (KS0108
128x64), EEPROM (AT24C02), outputs (heater SSR and cooling fan TRIAC
drivers), system fan and thermocouples. A PDF export is in
[`hardware/T-962/Output/`](hardware/T-962/Output/).

It was drawn from the manufacturer's schematic and corrected where that
disagrees with the board (keypad S-key network, buzzer polarity, 74HC04
pinout, connector pin order, designators). It also documents:

- the community mods the firmware relies on: a DS18B20 cold-junction
  sensor on P0.7 and system fan control on the AD0 test point;
- an upgraded thermocouple front end: MAX31850K converters on the 1-Wire
  bus alongside the stock TLC272 amplifiers, and an LTC1983 -3 V rail for
  the op-amps. (The firmware also supports MAX31855 behind an SC18IS602B
  I2C-SPI bridge, as in the legacy firmware; that option is not drawn.)

Local symbols and footprints are in [`hardware/library/`](hardware/library/).
There is no PCB layout yet.

## Firmware: NuttX from the ground up

[`firmware/`](firmware/README.md) is a new firmware, not a port of the old
one. The highlights:

- **NuttX on the LPC2134** (128 kB flash, 16 kB RAM): an out-of-tree board
  with proper drivers for everything on the controller: PWM heater and
  fan, watchdog, keypad, KS0108 LCD frame buffer, EEPROM, buzzer, system
  fan, and all three thermocouple paths behind one `/dev/temp`. Heater and
  fan are forced off from reset, before the OS starts.
- **Safety first**: a supervisor task, separate from the control loop, is
  the only thing that drives the heater and the watchdog. It trips on over
  temperature (300 °C), thermocouple faults, missing readings, a heater
  that is stuck on or does not heat, sensors that disagree, and a hung
  control loop. If the supervisor itself hangs, the watchdog resets the
  board.
- **Better control**: fixed-point PID with anti-windup, derivative on the
  measurement and setpoint look-ahead; control on the hottest selected
  thermocouple; per-thermocouple calibration.
- **Profiles** as (time, temperature) points, the original built-in
  profiles, and two custom profiles editable from the keypad or the serial
  port.
- **Compatible with the original**: it imports the old EEPROM settings and
  profiles, keeps the serial commands and CSV log format (so
  `legacy/serial-control.py` still works), and the same LCD menus.
- **Bake** with preheat and timer, and a capped, time-limited **manual**
  mode for tuning.
- **Tested without an oven**: the application core is plain C that also
  builds on a PC, where it runs against a thermal model of the oven and
  its sensors:
  - `t962-sim`, an HMI simulator: the LCD and keys, heater and fan, a live
    temperature chart, the serial console and one-key fault injection
    (broken thermocouples, stuck heater, dead fan, open drawer, hung
    tasks);
  - `t962-simh`, a scenario runner with scripted tests of reflow, bake,
    manual mode, every fault, the watchdog, the command line and the
    EEPROM import;
  - unit tests;
  - `t962-nxsim`, which runs the whole NuttX firmware (its tasks, lock and
    watchdog included) on NuttX's PC target against the same oven model.

Quick start:

    git submodule update --init
    cd firmware
    make CONFIG=oven            # firmware image: nuttx/nuttx.hex
    make -C test && test/build/t962-sim   # the simulator (needs SDL2)
    make -C test test                      # unit tests and scenarios
    make sim-test               # the whole NuttX firmware on the PC

Every push that changes `firmware/` is tested and built by GitHub Actions
(`.github/workflows/firmware.yml`). The latest images (`.hex` and `.elf`
for `bringup`, `hwtest` and `oven`, with memory reports) are in the
[`firmware-latest`](https://github.com/rtucker85/T-962-improvements/releases/tag/firmware-latest)
release.

See [`firmware/README.md`](firmware/README.md) for
[flashing](firmware/README.md#flashing), the drivers, the commands,
settings, safety limits, the simulator and CI.

## The original project

Everything below is from the original README and describes the legacy
firmware and the hardware mods. The mods still apply to the new firmware.

- [Wiki] for more info
- [Hackaday post]

### Introduction

As we had use for a small reflow oven for a small prototype run we settled for the `T-962` even after having seen the negative reviews of it as there were plenty of suggestions all across the Internet on how it could be improved including replacing the existing controller and display(!). After having had a closer look at the hardware (replacing the masking tape inside with Kapton tape first) it was obvious that there was a simple way to improve the software disaster that is the T-962.


### Hardware improvements

Here are a few improvements made to the cheap T-962 reflow oven utilizing the _existing_ controller hardware with only a small, cheap, but very necessary modification. As you have to open the top part of the oven anyway to reflash the software this is a no-brainer fix:

#### Replace stinky masking tape

Instructable suggesting [replacing masking tape with kapton tape](http://www.instructables.com/id/T962A-SMD-Reflow-Oven-FixHack/?ALLSTEPS).

#### Cold junction compensation

The existing controller makes the assumption that the cold-junction is at 20 degrees Celsius at all times which made keeping a constant temperature "a bit" challenging as the terminal block sits _on_top_of_an_oven_ with two TRIACs nearby.
We can fix this by adding a temperature sensor to the connector block where the thermocouples are connected to the controller board.
It turns out that both an analog input and at least one generic GPIO pin is available on unpopulated pads on the board. GPIO0.7 in particular was very convenient for 1-wire operation as there was an adjacent pad with 3.3V so a 4k7 pull-up resistor could be placed there, then a jumper wire is run from GPIO0.7 pad to the `Dq` pin of a cheap [DS18B20] 1-wire temperature sensor that gets epoxied to the terminal block, soldering both `Vcc` and ground pins to the ground plane conveniently located right next to it. Some hot-glue may have to be removed to actually get to the side of the connector and the ground plane, someone seems to have been really trigger-happy with the glue gun!

[Wiki: cold junction compensation mod](https://github.com/UnifiedEngineering/T-962-improvements/wiki)


#### Check mains earth connection

As mentioned elsewhere, make sure the protective earth/ground wire from the main input actually makes contact with the back panel of the chassis and also that the back panel makes contact both with the top and bottom halves of the oven!

#### System fan PWM control

The system fan is very noisy an can be turned of most of the time. The custom firmware uses spare `ADO` test point to control it.

[Wiki: system fan PWM mod](https://github.com/UnifiedEngineering/T-962-improvements/wiki/System-fan-control)

### Legacy firmware

> The legacy firmware is no longer built by CI (its Travis CI setup was
> removed). This section describes the legacy firmware, now in [`legacy/`](legacy/)
> (build it from there with `make`). For the new firmware see
> [`firmware/`](firmware/README.md).

The firmware was originally built with LPCXpresso 7.5.0 as I've never dealt with the LPC2000-series NXP microcontrollers before so I just wanted something that wouldn't require TOO much of work to actually produce a flashable image. Philips LPC2000 Flash Utility v2.2.3 was used to flash the controller through the ISP header present on the board.

LPCXpresso requires activation but is free for everything but large code sizes (the limit is larger than the 128kB flash size on this controller anyway so it's not really an issue). The flash utility unfortunately only runs on Windows but Flash Magic is an alternative (see Wiki for more flashing instructions).

With help from the community the project now also builds standalone using the standard `gcc-arm-none-eabi` toolchain, see [`legacy/COMPILING.md`](legacy/COMPILING.md) for more information.

The MCU in this particular oven is an LPC2134/01 with 128kB flash/16kB RAM, stated to be capable of running at up to 60MHz. Unfortunately the PLL in this chip is not that clever so with the supplied XTAL at 11.0592MHz we can only reach 55.296MHz (5x multiplier). Other variants exist, the [Wiki] has more information about this.

wiki: [Flashing firmware]

### Contributing
This is mainly tested on a fairly recent build of the T-962 (smallest version), build time on the back panel states 14.07 which I assume means 2014 July (or less likely week 7 of 2014), success/failure reports from other users are welcome!

This is very much a quick hack to get only the basic functionality needed up and running. Everything in here is released under the GPLv3 license in hopes that it might be interesting for others to improve on this. Feedback is welcome!

Happy hacking!

# Acknowledgements
The legacy firmware uses the [C PID Library - Version 1.0.1, GPLv3]. The new firmware is built on [Apache NuttX](https://nuttx.apache.org/) (Apache-2.0) and reuses the legacy LCD font.

[wiki]: https://github.com/UnifiedEngineering/T-962-improvements/wiki
[Flashing firmware]: https://github.com/UnifiedEngineering/T-962-improvements/wiki/Flashing-the-LPC21xx-controller
[DS18B20]: https://www.analog.com/media/en/technical-documentation/data-sheets/ds18b20.pdf
[hackaday post]: http://hackaday.com/2014/11/27/improving-the-t-962-reflow-oven/
[C PID Library - Version 1.0.1, GPLv3]:https://github.com/mblythe86/C-PID-Library

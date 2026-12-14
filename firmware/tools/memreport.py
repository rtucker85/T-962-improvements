#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Flash and RAM report for a NuttX build, from its linker map and .config:
#
#   tools/memreport.py nuttx/nuttx.map nuttx/.config [--no-color]
#                      [--image=build/t962-update.bin]
#                      [--boot=bootloader/build/t962-boot.bin]
#
# Shows flash and static RAM against the linker's memory regions, how the
# RAM is split at boot (static data, idle stack, task stacks, heap) and
# which components take the flash and RAM.  `make size` runs it.
#
# The firmware's flash region already leaves out the boot loader's sectors.
# With --image, firmware flash is the size of the image the boot loader
# checks (padding and the CRC-32 trailer included); with --boot, the boot
# loader gets its own line against its sectors (T962_BOOT_SIZE).

import collections
import os
import re
import sys

BAR = 40


def parse_config(path):
    cfg = {}
    for line in open(path, errors="replace"):
        m = re.match(r"^(CONFIG_\w+)=(.*)$", line.strip())
        if m:
            cfg[m.group(1)] = m.group(2).strip('"')
    return cfg


def component(obj):
    o = obj.replace("\\", "/")
    m = re.search(r"([^/]+\.a)\(([^)]+)\)", o)
    lib, mem = (m.group(1), m.group(2)) if m else ("", o.split("/")[-1])
    if lib == "libapps.a":
        if mem.startswith("oven_main"):
            return "Oven tasks"
        if re.match(r"oven_(bitmaps|splash|font)", mem):
            return "Oven graphics, font"
        if mem.startswith("oven_"):
            return "Oven core"
        if mem.startswith("hwtest"):
            return "hwtest app"
        return "Apps (other)"
    return {
        "libboard.a": "Board drivers",
        "libarch.a": "Arch (LPC214x)",
        "libsched.a": "Scheduler",
        "libdrivers.a": "NuttX drivers",
        "libfs.a": "File system",
        "libmm.a": "Memory manager",
        "libkmm.a": "Memory manager",
        "libc.a": "C library",
        "libm.a": "C library",
        "libgcc.a": "Compiler runtime",
    }.get(lib, "Other")


def parse_map(path):
    regions = {}
    flash = collections.Counter()
    ram = collections.Counter()
    state = None
    pending = None
    for line in open(path, errors="replace"):
        if line.startswith("Memory Configuration"):
            state = "mem"
            continue
        if line.startswith("Linker script and memory map"):
            state = "map"
            continue
        if state == "mem":
            f = line.split()
            if len(f) >= 3 and f[1].startswith("0x") and f[0] != "*default*":
                regions[f[0]] = int(f[2], 16)
            continue
        if state != "map":
            continue
        m = re.match(r"^ (\.(text|rodata|data|bss|glue|vfp|ARM\.ex|init_array|ctors)\S*|COMMON)\s*(.*)$", line)
        if m:
            rest = m.group(3).strip()
            if not rest:
                pending = m.group(1)
                continue
            sec = m.group(1)
        elif pending and re.match(r"^\s+0x", line):
            sec, rest = pending, line.strip()
            pending = None
        else:
            pending = None
            continue
        f = rest.split()
        if len(f) < 3 or not f[0].startswith("0x"):
            continue
        size = int(f[1], 16)
        if size == 0:
            continue
        c = component(" ".join(f[2:]))
        if sec.startswith(".bss") or sec == "COMMON":
            ram[c] += size
        elif sec.startswith(".data"):
            ram[c] += size
            flash[c] += size
        else:
            flash[c] += size
    return regions, flash, ram


class Ink:
    def __init__(self, on):
        self.on = on

    def __call__(self, code, s):
        return "\033[%sm%s\033[0m" % (code, s) if self.on else s


def kib(b):
    return "%.1f KiB" % (b / 1024)


def bar(parts, total, ink, width=BAR):
    """parts: [(bytes, color, char)]; the rest of total is drawn as free."""
    out = ""
    used = 0
    for b, color, ch in parts:
        n = int(round((used + b) * width / total)) - int(round(used * width / total))
        out += ink(color, ch * n)
        used += b
    n = width - len(re.sub(r"\033\[[0-9;]*m", "", out))
    return out + ink("2", "·" * max(0, n))


def boot_size():
    hdr = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                       "boards/t962/include/t962_bootloader.h")
    m = re.search(r"#define\s+T962_BOOT_SIZE\s+(0x[0-9a-fA-F]+|\d+)", open(hdr).read())
    return int(m.group(1), 0)


def fresh(path, than):
    """The file's size if it is there and no older than `than`, else None."""
    try:
        st = os.stat(path)
    except OSError:
        return None
    return st.st_size if st.st_mtime >= os.stat(than).st_mtime else None


def level(pct):
    return "32" if pct < 75 else "33" if pct < 90 else "31"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    opts = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
    color = "--no-color" not in sys.argv and sys.stdout.isatty() and "NO_COLOR" not in os.environ
    ink = Ink(color)
    regions, flash, ram = parse_map(args[0])
    cfg = parse_config(args[1]) if len(args) > 1 else {}

    flash_size = regions.get("flash") or next((v for k, v in regions.items() if "flash" in k.lower()), 0)
    ram_size = regions.get("sram") or next((v for k, v in regions.items() if "ram" in k.lower()), 0)
    f_used = sum(flash.values())
    # What goes into the firmware's flash region: the image with its length
    # word, padding to 4 and CRC-32.  Without a current image, estimate it.
    image = fresh(opts["image"], args[0]) if "image" in opts else None
    f_image = image if image is not None else (f_used + 3) // 4 * 4 + 4
    r_used = sum(ram.values())
    idle = int(cfg.get("CONFIG_IDLETHREAD_STACKSIZE", 0))
    init = int(cfg.get("CONFIG_INIT_STACKSIZE", 0))
    tasks = 3 * int(cfg.get("CONFIG_T962_OVEN_TASK_STACKSIZE", 0))
    stacks = init + tasks
    heap = ram_size - r_used - idle - stacks

    name = cfg.get("CONFIG_INIT_ENTRYPOINT", "nuttx")
    print(ink("1", "Memory use: %s (%s)" % (name, cfg.get("CONFIG_ARCH_CHIP", "?"))))
    print()

    rows = []
    boot = None
    if "boot" in opts:
        if os.path.isfile(opts["boot"]):
            boot = os.path.getsize(opts["boot"])
            rows.append(("Boot ", boot, boot_size()))
    rows += [("Flash", f_image, flash_size), ("RAM  ", r_used, ram_size)]
    for label, used, size in rows:
        pct = 100.0 * used / size if size else 0
        print("  %s %s %5.1f%%  %s of %s, %s free" % (
            label, bar([(used, level(pct), "█")], size, ink), pct,
            kib(used), kib(size), kib(size - used)))
    if boot is not None:
        print(ink("2", "        (boot: the boot loader in its own sectors;  the firmware's flash starts after them)"))
    print(ink("2", "        (flash: the firmware image with its CRC-32%s;  RAM: static .data + .bss)"
              % ("" if image is not None else ", estimated from the map")))
    print()

    print(ink("1", "  RAM at boot"))
    layout = [(r_used, "36", "█", "static data"), (idle, "35", "▓", "idle stack"),
              (stacks, "34", "▒", "task stacks")]
    print("        " + bar([(b, c, ch) for b, c, ch, _ in layout], ram_size, ink) +
          "  " + ink("1" if heap >= 0 else "31", "%s left for heap" % kib(heap)))
    print("        " + "   ".join("%s %s %s" % (ink(c, ch), n, kib(b)) for b, c, ch, n in layout) +
          "   " + ink("2", "·") + " heap")
    if tasks:
        print(ink("2", "        (task stacks: init %d + 3 oven tasks x %d bytes; the heap also holds TCBs and buffers)"
                  % (init, tasks // 3)))
    print()

    for title, counts, total in (("Flash by component", flash, f_used), ("RAM by component", ram, r_used)):
        print(ink("1", "  %s" % title))
        top = max(counts.values()) if counts else 1
        for c, b in counts.most_common():
            n = max(1, int(round(b * 30 / top)))
            print("    %-20s %s %9s %5.1f%%" % (c, ink("36", "█" * n) + " " * (30 - n), "{:,}".format(b),
                                                100.0 * b / total))
        print()


main()

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Makes the images the boot loader and the boot ROM want (the layout is in
# boards/t962/include/t962_bootloader.h, which this reads):
#
#   tools/mkimage.py boot <in.bin> <out.bin>
#       The boot loader: fills in the vector checksum at 0x14 that the boot
#       ROM checks before it starts the code at 0.
#
#   tools/mkimage.py app <in.bin> <out.bin>
#       A firmware image (NuttX linked at T962_APP_BASE): writes its length
#       at +0x14 and appends its CRC-32.  This is what `make update` sends.
#
#   tools/mkimage.py hex <out.hex> <file.bin>@<address> ...
#       One Intel HEX file of several binaries, for lpc21isp: the boot
#       loader and a firmware image together.

import pathlib
import re
import struct
import sys
import zlib

HEADER = (pathlib.Path(__file__).resolve().parent.parent /
          "boards/t962/include/t962_bootloader.h")


def layout():
    text = HEADER.read_text()
    defs = dict(re.findall(r"#define\s+(T962_\w+)\s+(0x[0-9a-fA-F]+|\d+)\b",
                           text))
    v = {k: int(x, 0) for k, x in defs.items()}
    v["T962_APP_BASE"] = v["T962_BOOT_SIZE"]
    v["T962_APP_SIZE"] = v["T962_FLASH_SIZE"] - v["T962_BOOT_SIZE"]
    return v


def pad4(data):
    return data + b"\xff" * (-len(data) % 4)


def boot(src, dst):
    lay = layout()
    data = bytearray(pad4(pathlib.Path(src).read_bytes()))
    if len(data) > lay["T962_BOOT_SIZE"]:
        sys.exit(f"mkimage: boot loader is {len(data)} bytes, "
                 f"its space is {lay['T962_BOOT_SIZE']}")
    words = list(struct.unpack_from("<8I", data))
    words[5] = 0
    words[5] = -sum(words) & 0xffffffff
    struct.pack_into("<I", data, 0x14, words[5])
    pathlib.Path(dst).write_bytes(data)
    print(f"mkimage: {dst}: boot loader, {len(data)} of "
          f"{lay['T962_BOOT_SIZE']} bytes")


def app(src, dst):
    lay = layout()
    off = lay["T962_APP_LENGTH_OFFSET"]
    data = bytearray(pad4(pathlib.Path(src).read_bytes()))
    (old,) = struct.unpack_from("<I", data, off)
    if old != 0:
        sys.exit(f"mkimage: {src}: word at 0x{off:x} is 0x{old:08x}, not 0: "
                 "not a NuttX image for the boot loader?")
    room = lay["T962_APP_SIZE"] - 4
    if len(data) > room:
        sys.exit(f"mkimage: {src}: {len(data)} bytes, room for {room}")
    struct.pack_into("<I", data, off, len(data))
    data += struct.pack("<I", zlib.crc32(data) & 0xffffffff)
    pathlib.Path(dst).write_bytes(data)
    print(f"mkimage: {dst}: firmware, {len(data)} of "
          f"{lay['T962_APP_SIZE']} bytes, CRC-32 "
          f"{struct.unpack_from('<I', data, len(data) - 4)[0]:08x}")


def ihex_record(rtype, addr, payload):
    rec = bytes([len(payload), (addr >> 8) & 0xff, addr & 0xff, rtype]) + payload
    return ":" + (rec + bytes([-sum(rec) & 0xff])).hex().upper() + "\n"


def ihex(dst, parts):
    out = []
    upper = None
    for spec in parts:
        path, _, addr = spec.rpartition("@")
        if not path:
            sys.exit(f"mkimage: {spec}: want <file>@<address>")
        base = int(addr, 0)
        data = pathlib.Path(path).read_bytes()
        for i in range(0, len(data), 16):
            a = base + i
            if a >> 16 != upper:
                upper = a >> 16
                out.append(ihex_record(4, 0, struct.pack(">H", upper)))
            out.append(ihex_record(0, a & 0xffff, data[i:i + 16]))
    out.append(ihex_record(1, 0, b""))
    pathlib.Path(dst).write_text("".join(out))


def main(argv):
    if len(argv) == 4 and argv[1] == "boot":
        boot(argv[2], argv[3])
    elif len(argv) == 4 and argv[1] == "app":
        app(argv[2], argv[3])
    elif len(argv) >= 4 and argv[1] == "hex":
        ihex(argv[2], argv[3:])
    else:
        sys.exit(__doc__ if __doc__ else
                 "usage: mkimage.py boot|app <in> <out> | "
                 "hex <out.hex> <file>@<addr> ...")


if __name__ == "__main__":
    main(sys.argv)

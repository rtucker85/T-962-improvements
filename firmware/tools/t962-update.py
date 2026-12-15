#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Loads a firmware image into the T-962 through its boot loader, over the
# console serial port (J1: TXD, RXD, GND; no ISP link, no reset wire).
#
#   tools/t962-update.py [-p /dev/ttyUSB0] [--no-request] t962-oven.bin
#   tools/t962-update.py [-p /dev/ttyUSB0] --bootloader
#
# It types `update` at the firmware's console, which hands over to the
# boot loader, then sends the image by XMODEM-1K.  With --no-request it
# only waits for the boot loader (already waiting: no firmware, or F1+F4
# held at power-on).  The image is the .bin that `make` writes next to
# nuttx.hex (tools/mkimage.py app), not the .hex.
#
# With --bootloader it sends no image: it types `bootloader update`, and
# the running firmware installs the boot loader built into it.  If that
# fails part way, the chip starts in ISP and `make flash` recovers it.
#
# Only the Python standard library: termios, so Linux and macOS.

import argparse
import os
import select
import sys
import termios
import time

SOH, STX, EOT, ACK, NAK, CAN = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18
BAUDS = {9600: termios.B9600, 38400: termios.B38400,
         57600: termios.B57600, 115200: termios.B115200}


class Port:
    """A raw serial port (or pseudo-terminal) with read timeouts."""

    def __init__(self, path, baud):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        attr = termios.tcgetattr(self.fd)
        attr[0] = 0                                   # iflag
        attr[1] = 0                                   # oflag
        attr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attr[3] = 0                                   # lflag
        attr[4] = attr[5] = BAUDS[baud]
        attr[6][termios.VMIN] = 0
        attr[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attr)

    def read(self, timeout):
        """One byte, or None after timeout seconds."""
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return None
        b = os.read(self.fd, 1)
        return b[0] if b else None

    def write(self, data):
        view = memoryview(data)
        while view:
            n = os.write(self.fd, view)
            view = view[n:]
        termios.tcdrain(self.fd)

    def drain_input(self, quiet=0.2):
        while self.read(quiet) is not None:
            pass

    def close(self):
        os.close(self.fd)


def crc16(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xffff
    return crc


def wait_for_c(port, timeout, echo):
    """Wait for the receiver's 'C', passing its text on to echo."""
    end = time.monotonic() + timeout
    line = bytearray()
    while time.monotonic() < end:
        b = port.read(0.5)
        if b is None:
            continue
        if b == ord("C") and not line.strip():
            return True
        if b in (0x0a, 0x0d):
            if line.strip():
                echo(line.decode("ascii", "replace").strip())
            line.clear()
        elif b != ord("C") or line:
            line.append(b)
    return False


def await_reply(port, timeout):
    """ACK, NAK or CAN from the receiver; other bytes (a late 'C') skipped."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        b = port.read(max(0.0, end - time.monotonic()))
        if b in (ACK, NAK, CAN):
            return b
    return None


def send(port, image, progress=None, retries=10):
    """XMODEM-1K with CRC-16.  Returns None, or why it failed."""
    blocks = [image[i:i + 1024] for i in range(0, len(image), 1024)]
    for n, data in enumerate(blocks, 1):
        data = data + b"\x1a" * (1024 - len(data))
        frame = (bytes([STX, n & 0xff, 0xff - (n & 0xff)]) + data +
                 crc16(data).to_bytes(2, "big"))
        for _ in range(retries):
            port.write(frame)
            # A new 32 kB sector is erased before the ACK: up to 0.4 s
            reply = await_reply(port, 5.0)
            if reply == ACK:
                break
            if reply == CAN:
                return f"the boot loader cancelled at block {n}"
        else:
            return f"block {n} was not acknowledged"
        if progress:
            progress(n, len(blocks))
    for _ in range(retries):
        port.write(bytes([EOT]))
        reply = await_reply(port, 5.0)
        if reply == ACK:
            return None
        if reply == CAN:
            return "the boot loader rejected the image"
    return "end of transfer was not acknowledged"


def tail(port, seconds, echo):
    """Pass on what the boot loader says after the transfer."""
    end = time.monotonic() + seconds
    line = bytearray()
    while time.monotonic() < end:
        b = port.read(0.2)
        if b is None:
            continue
        if b in (0x0a, 0x0d):
            text = line.decode("ascii", "replace").strip()
            if text:
                echo(text)
                if "starting it" in text or "Transfer failed" in text:
                    end = min(end, time.monotonic() + 0.5)
            line.clear()
        else:
            line.append(b)


def install_bootloader(port, echo):
    """Have the firmware install its boot loader; True on success."""
    port.drain_input()
    port.write(b"\r")
    time.sleep(0.2)
    port.drain_input()
    print("Asking the firmware to install its boot loader...")
    port.write(b"bootloader update\r")
    end = time.monotonic() + 15
    line = bytearray()
    while time.monotonic() < end:
        b = port.read(0.2)
        if b is None:
            continue
        if b not in (0x0a, 0x0d):
            line.append(b)
            continue
        text = line.decode("ascii", "replace").strip()
        line.clear()
        if not text:
            continue
        echo(text)
        if text.startswith("bootloader: installed") or \
           "already installed" in text:
            return True
        if text.startswith("bootloader: FAILED") or \
           text.startswith("bootloader: not") or \
           text.startswith("bootloader: only"):
            return False
    print("No answer from the firmware.")
    return False


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Load firmware into the T-962 through its boot loader.")
    ap.add_argument("image", nargs="?",
                    help="firmware image (.bin from mkimage.py app)")
    ap.add_argument("-p", "--port", default="/dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=115200,
                    choices=sorted(BAUDS))
    ap.add_argument("--no-request", action="store_true",
                    help="don't type `update`: the boot loader is waiting")
    ap.add_argument("--wait", type=float, default=70,
                    help="seconds to wait for the boot loader (default 70)")
    ap.add_argument("--bootloader", action="store_true",
                    help="no image: have the firmware install the boot "
                         "loader built into it")
    args = ap.parse_args(argv)

    def echo(text):
        print(f"  | {text}", flush=True)

    if args.bootloader:
        port = Port(args.port, args.baud)
        try:
            ok = install_bootloader(port, echo)
        finally:
            port.close()
        sys.exit(0 if ok else 1)

    if args.image is None:
        ap.error("an image is needed, or --bootloader")

    image = open(args.image, "rb").read()
    if image[:1] == b":":
        sys.exit(f"{args.image}: an Intel HEX file; send the .bin")

    port = Port(args.port, args.baud)
    try:
        if not args.no_request:
            port.drain_input()
            port.write(b"\r")
            time.sleep(0.2)
            port.drain_input()
            print("Asking the firmware for the boot loader (`update`)...")
            port.write(b"update\r")
        print(f"Waiting for the boot loader on {args.port}...")
        if not wait_for_c(port, args.wait, echo):
            sys.exit("No boot loader answered.  Is the oven idle and the "
                     "console on this port?  Or hold F1+F4 at power-on "
                     "and use --no-request.")

        start = time.monotonic()

        def progress(n, total):
            pct = 100 * n // total
            print(f"\rSending {len(image)} bytes: {pct:3d}%", end="",
                  flush=True)

        why = send(port, image, progress)
        print()
        if why:
            tail(port, 2, echo)
            sys.exit(f"Update failed: {why}.")
        print(f"Sent in {time.monotonic() - start:.1f} s.")
        tail(port, 5, echo)
    finally:
        port.close()


if __name__ == "__main__":
    main()

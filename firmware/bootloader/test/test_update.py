#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The boot loader's update path (update.c, image.c, built for the PC as
# boot-host) against tools/t962-update.py, over a pseudo-terminal.
#
#   test/test_update.py build/boot-host

import importlib.util
import os
import pathlib
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import tty
import zlib

sys.dont_write_bytecode = True   # No __pycache__ in tools/
HERE = pathlib.Path(__file__).resolve().parent
TOOLS = HERE.parent.parent / "tools"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


upd = load("t962_update", TOOLS / "t962-update.py")
mk = load("mkimage", TOOLS / "mkimage.py")
LAY = mk.layout()
BASE, SIZE = LAY["T962_APP_BASE"], LAY["T962_APP_SIZE"]
FLASH = LAY["T962_FLASH_SIZE"]
HOST = None
TMP = pathlib.Path(tempfile.mkdtemp(prefix="t962-boot-"))
failures = []


def check(cond, what):
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        failures.append(what)


def make_image(nbytes, seed):
    """A fake firmware: random bytes with 0 at +0x14, through mkimage."""
    rnd = random.Random(seed)
    raw = bytearray(rnd.randbytes(nbytes))
    struct.pack_into("<I", raw, LAY["T962_APP_LENGTH_OFFSET"], 0)
    src, dst = TMP / f"raw{seed}.bin", TMP / f"app{seed}.bin"
    src.write_bytes(raw)
    mk.app(str(src), str(dst))
    return dst.read_bytes()


def image_ok(flash):
    (n,) = struct.unpack_from("<I", flash, BASE + LAY["T962_APP_LENGTH_OFFSET"])
    if n == 0xffffffff or n % 4 or n > SIZE - 4:
        return False
    (crc,) = struct.unpack_from("<I", flash, BASE + n)
    return zlib.crc32(flash[BASE:BASE + n]) & 0xffffffff == crc


class Loader:
    """boot-host on the master side of a pty; the test is the sender."""

    def __init__(self, flash, reason, idle_s=1):
        self.path = TMP / "flash.bin"
        self.path.write_bytes(flash)
        master, slave = os.openpty()
        tty.setraw(slave)
        self.proc = subprocess.Popen([HOST, str(self.path), str(reason),
                                      str(idle_s)],
                                     stdin=master, stdout=master)
        os.close(master)
        self.port = upd.Port(os.ttyname(slave), 115200)
        os.close(slave)
        self.text = []

    def echo(self, line):
        self.text.append(line)

    def finish(self, timeout=10):
        try:
            code = self.proc.wait(timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            code = None
        self.port.close()
        return code, self.path.read_bytes()


def blank():
    return b"\xff" * FLASH


def with_image(image):
    f = bytearray(blank())
    f[BASE:BASE + len(image)] = image
    return bytes(f)


def test_new_image():
    print("An empty board takes an image")
    img = make_image(50_000, 1)
    ld = Loader(blank(), 0)
    check(upd.wait_for_c(ld.port, 5, ld.echo), "loader asks for a transfer")
    check(any("no valid firmware" in t for t in ld.text), "says why")
    check(upd.send(ld.port, img) is None, "transfer accepted")
    upd.tail(ld.port, 3, ld.echo)
    code, flash = ld.finish()
    check(code == 0, "loader resets to start it")
    check(flash[BASE:BASE + len(img)] == img, "flash holds the image")
    check(image_ok(flash), "image passes the CRC check")
    end = BASE + -(-len(img) // 1024) * 1024
    check(flash[BASE + len(img):end] == b"\x1a" * (end - BASE - len(img)),
          "XMODEM padding after the image")
    check(flash[end:] == b"\xff" * (FLASH - end),
          "nothing written past the last block")


def test_replace_smaller():
    print("A smaller image replaces a larger one")
    old, new = make_image(100_000, 2), make_image(30_001, 3)
    ld = Loader(with_image(old), 1)
    check(upd.wait_for_c(ld.port, 5, ld.echo), "loader asks for a transfer")
    check(upd.send(ld.port, new) is None, "transfer accepted")
    upd.tail(ld.port, 3, ld.echo)
    code, flash = ld.finish()
    check(code == 0 and image_ok(flash), "new image good")
    check(flash[BASE:BASE + len(new)] == new, "flash holds the new image")


def test_idle_timeout():
    print("With good firmware and no sender, the loader gives up")
    img = make_image(20_000, 4)
    ld = Loader(with_image(img), 1, idle_s=1)
    upd.wait_for_c(ld.port, 5, ld.echo)
    upd.tail(ld.port, 3, ld.echo)
    code, flash = ld.finish()
    check(code == 0, "loader resets to start the firmware")
    check(any("No transfer" in t for t in ld.text), "says so")
    check(flash == with_image(img), "flash untouched")


def test_cut_short_then_retry():
    print("A transfer cut short leaves no runnable image; a retry works")
    old, new = make_image(60_000, 5), make_image(60_000, 6)
    ld = Loader(with_image(old), 1, idle_s=1)
    check(upd.wait_for_c(ld.port, 5, ld.echo), "loader asks for a transfer")
    part = new[:20 * 1024]
    # Send 20 blocks, then cancel the way a sender does
    real = upd.EOT
    upd.EOT = upd.CAN
    try:
        upd.send(ld.port, part, retries=1)
        ld.port.write(bytes([upd.CAN, upd.CAN]))
    finally:
        upd.EOT = real
    check(upd.wait_for_c(ld.port, 5, ld.echo), "loader waits again")
    check(any("send the firmware again" in t for t in ld.text),
          "old image is gone, loader says so")
    # The loader must now wait without a time limit: idle is 1 s
    import time
    time.sleep(2.5)
    check(ld.proc.poll() is None, "and does not start anything")
    ld.port.drain_input()
    check(upd.wait_for_c(ld.port, 5, ld.echo), "still asking")
    check(upd.send(ld.port, new) is None, "retry accepted")
    upd.tail(ld.port, 3, ld.echo)
    code, flash = ld.finish()
    check(code == 0 and image_ok(flash) and
          flash[BASE:BASE + len(new)] == new, "new image good")


def test_bad_block_resent():
    print("A damaged block is refused and sent again")
    img = make_image(10_000, 7)
    ld = Loader(blank(), 0)
    upd.wait_for_c(ld.port, 5, ld.echo)
    real_write = ld.port.write
    hits = {"n": 0}

    def corrupt(data):
        if len(data) > 1000 and hits["n"] == 2:
            data = bytearray(data)
            data[500] ^= 0x40
        if len(data) > 1000:
            hits["n"] += 1
        real_write(bytes(data))

    ld.port.write = corrupt
    check(upd.send(ld.port, img) is None, "transfer accepted")
    check(hits["n"] == len(range(0, len(img), 1024)) + 1,
          "exactly one block sent twice")
    upd.tail(ld.port, 3, ld.echo)
    code, flash = ld.finish()
    check(code == 0 and image_ok(flash), "image good")


def test_too_large():
    print("An image larger than the firmware space is refused")
    raw = bytes(random.Random(8).randbytes(SIZE + 2048))
    ld = Loader(blank(), 0)
    upd.wait_for_c(ld.port, 5, ld.echo)
    why = upd.send(ld.port, raw)
    check(why is not None and "cancelled" in why, f"refused ({why})")
    upd.tail(ld.port, 2, ld.echo)
    check(any("image too large" in t for t in ld.text), "says why")
    ld.proc.kill()
    ld.finish()


def test_boot_bin():
    path = HERE.parent / "build/t962-boot.bin"
    if not path.exists():
        return
    print("The boot loader binary has a valid vector checksum")
    words = struct.unpack_from("<8I", path.read_bytes())
    check(sum(words) & 0xffffffff == 0, "vector words sum to 0")


def main():
    global HOST
    HOST = os.path.abspath(sys.argv[1])
    test_new_image()
    test_replace_smaller()
    test_idle_timeout()
    test_cut_short_then_retry()
    test_bad_block_resent()
    test_too_large()
    test_boot_bin()
    shutil.rmtree(TMP, ignore_errors=True)
    if failures:
        print(f"{len(failures)} failed")
        sys.exit(1)
    print("all passed")


if __name__ == "__main__":
    main()

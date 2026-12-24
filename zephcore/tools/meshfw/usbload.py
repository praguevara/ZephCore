#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Loads a firmware package into a repeater over its USB console.

    usbload.py /dev/ttyACM0 zephcore-sensecap_solar-repeater-1.19.0-1.19.1.mfw

Sends `fw load` lines and always goes on from the offset in the node's reply, which it repeats while it clears storage.
Loading does not install. Linux and macOS; needs nothing but Python.
"""

import os
import re
import select
import sys
import termios
import time
import tty

from holder import load_lines, LINE_BYTES, Package


class Console:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
        tty.setraw(self.fd)
        termios.tcflush(self.fd, termios.TCIOFLUSH)
        self.buf = b""

    def ask(self, line, wait=10.0):
        """One command; its reply, or None. The console echoes the line and answers `  -> reply`."""
        self.buf = b""
        os.write(self.fd, line.encode() + b"\r")
        end = time.monotonic() + wait
        while time.monotonic() < end:
            if select.select([self.fd], [], [], 0.2)[0]:
                self.buf += os.read(self.fd, 4096)
                m = re.search(rb"  -> ([^\r\n]*)\r\n", self.buf)
                if m:
                    return m[1].decode(errors="replace")
        return None


def send(console, package, say=print):
    lines = {int(x.split()[2]): x for x in load_lines(package)}
    off, last, since = 0, -1, time.monotonic()
    while True:
        line = lines.get(off) or f"fw load {off} {package[off : off + LINE_BYTES].hex()}"
        reply = console.ask(line)
        if reply is None:
            sys.exit("no answer from the node")
        m = re.search(r"\bat (\d+)$", reply)
        if not m:
            return reply  # "loaded: ..." or a refusal
        off = int(m[1])
        if off < last:
            sys.exit(f"the node started over at {off}: {reply}")
        if off != last:
            last, since = off, time.monotonic()
            say(f"\r{off} of {len(package)} bytes", end="", flush=True)
        elif time.monotonic() - since > 60:
            sys.exit(f"stuck: {reply}")
        else:
            time.sleep(0.2)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with open(sys.argv[2], "rb") as f:
        package = f.read()
    try:
        Package(package)
    except (ValueError, IndexError) as e:
        sys.exit(f"{sys.argv[2]}: {e or 'not a firmware package'}")
    reply = send(Console(sys.argv[1]), package)
    if "loaded " not in reply:
        sys.exit(f"\nNOT loaded: {reply}")
    print(f"\n{reply}")


if __name__ == "__main__":
    main()

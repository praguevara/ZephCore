#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Serves a firmware package from this PC through a stock MeshCore companion (docs/MESHFW.md).

    holder.py /dev/ttyACM0  PACKAGE.mfw            companion on USB serial
    holder.py 192.168.1.20:5000  PACKAGE.mfw       companion on WiFi / TCP

The companion needs no special firmware: it sends what this program gives it (CMD_SEND_RAW_DATA) and passes on the raw packets
it hears (PUSH_CODE_RAW_DATA). On the repeater to update: `fw get <version>` when it hears the companion directly, or
`fw get <version> via <hash,hash,...>` with the repeaters from there to the companion, nearest to the updated one first.

This program follows lib/meshfw/PROTOCOL.md, "A holder without state": it answers a QUERY with the signed manifest and a WANT
with the missing pieces. It keeps to the air time budget of a node: --duty percent of any hour, every repeater on the way
counted, and nothing saved up from before the start. It cannot make a node install anything. Linux and macOS.
"""

import argparse
import collections
import hashlib
import math
import os
import random
import select
import socket
import struct
import sys
import time

CHUNK, TAG, FANOUT, INLINE_MAX = 152, 8, 19, 4  # lib/meshfw/zota.h
FIXED, TRAILER = 57, 66
QUERY, OFFER, WANT, PIECE = 0xD1, 0xD2, 0xD3, 0xD4
HOUR, DAY = 3600.0, 86400.0
COLLECT_S = 10.0
QUIET_S = 2.0
MAX_REPEATERS = 4
ROUTED_PATCH_MAX = 10 * 1024
LOADS_PER_DAY = 4
LINE_BYTES = 112  # the USB console takes lines of up to 255 characters

CMD_APP_START, CMD_SEND_RAW_DATA = 0x01, 0x19
RESP_ERR, RESP_SELF_INFO, PUSH_RAW_DATA, PUSH_LOG_RX = 0x01, 0x05, 0x84, 0x88


def divup(a, b):
    return -(-a // b)


class Package:
    def __init__(self, blob):
        self.raw = blob[1 : 1 + blob[0]]
        m = self.raw
        if (
            len(m) != blob[0]
            or not FIXED + TAG + TRAILER <= len(m) <= FIXED + INLINE_MAX * TAG + TRAILER
            or m[0] != 0xA1
        ):
            raise ValueError("not a firmware package")
        self.product, self.base = m[3:7], m[7:11]
        self.patch_size = int.from_bytes(m[46:49], "little")
        (self.version,) = struct.unpack_from("<I", m, 49)
        self.id = hashlib.sha256(m[:-TRAILER]).digest()[:4]
        chunks = divup(self.patch_size, CHUNK)
        pages = divup(chunks, FANOUT)
        levels = [chunks * TAG, self.patch_size]
        if pages > INLINE_MAX:
            levels.insert(0, pages * TAG)
        self.pieces, at = [], len(m) + 1
        for size in levels:
            self.pieces += [blob[at + i : at + min(i + CHUNK, size)] for i in range(0, size, CHUNK)]
            at += size
        self.tags = len(self.pieces) - chunks
        if at != len(blob):
            raise ValueError("the package file is cut short or has bytes to spare")
        self._check([len(range(0, size, CHUNK)) for size in levels])

    def _check(self, counts):
        """Every piece against its tag: a node drops a wrong one and asks for it for ever."""
        m, at, tags = self.raw, 0, self.raw[FIXED:-TRAILER]
        for level, count in zip(range(len(counts) - 1, -1, -1), counts):
            pieces = self.pieces[at : at + count]
            for i, data in enumerate(pieces):
                head = struct.pack("<BH", level, i) + m[11:19] + m[7:11] + m[3:7]
                if hashlib.sha256(head + data).digest()[:TAG] != tags[i * TAG : i * TAG + TAG]:
                    raise ValueError("the package file is damaged")
            tags, at = b"".join(pieces), at + count

    def version_text(self):
        return ".".join(str(self.version >> s & 255) for s in (24, 16, 8))


def load_lines(package):
    """`fw load` lines. One ends with the manifest: there the node checks the signature and clears its storage, and
    repeats that offset in its replies until it is ready."""
    cut = 1 + package[0]
    starts = [*range(0, cut, LINE_BYTES), *range(cut, len(package), LINE_BYTES)]
    return [
        f"fw load {i} {package[i : min(i + LINE_BYTES, cut if i < cut else len(package))].hex()}"
        for i in starts
    ]


class Radio:
    """Air time of a packet, as RadioLib and the nodes compute it (explicit header, CRC on)."""

    def __init__(self, bw_khz, sf, cr):
        self.symbol = (1 << sf) / bw_khz / 1000
        self.sf, self.cr = sf, cr
        self.preamble = 32 if sf <= 8 else 16

    def airtime(self, payload, path_bytes):
        bits = 8 * (payload + path_bytes + 2) - 4 * self.sf + 44
        slow = 2 if self.symbol > 0.016 else 0
        return (self.preamble + 4.25 + 8 + max(divup(bits, 4 * (self.sf - slow)) * self.cr, 0)) * self.symbol


class Holder:
    """The protocol, without I/O: feed it frames and the time, it says what to send. now is in seconds."""

    def __init__(self, package, radio, now, duty=1.0, force=False, rng=random, say=print):
        self.p, self.radio, self.duty, self.force, self.rng, self.say = (
            package,
            radio,
            duty / 100,
            force,
            rng,
            say,
        )
        self.id = rng.randbytes(4)
        self.start, self.free_at, self.heard_at = now, now, now - QUIET_S
        self.ctr = rng.randrange(256)
        self.air = collections.deque()  # (time, seconds)
        self.total_air = 0.0
        self.sent_day = collections.deque()  # times of pieces
        self.offer = None  # (due, path)
        self.want, self.path, self.want_due = [], b"\0", 0.0
        self.sent = 0

    @staticmethod
    def _path(b):
        """(path_len byte + hashes, repeaters) of a way back at the start of b, or None"""
        if not b:
            return None
        n, size = b[0] & 63, (b[0] >> 6) + 1
        if n > MAX_REPEATERS or size > 2 or len(b) < 1 + n * size or (n == 0 and b[0]):
            return None
        return bytes(b[: 1 + n * size]), n

    def heard(self, now):
        self.heard_at = now + self.rng.uniform(0, 1.5)  # or everybody who waited starts together

    def frame(self, f, now):
        if len(f) >= 20 and f[0] == QUERY:
            way = self._path(f[19:])
            if (
                way
                and len(f) == 19 + len(way[0])
                and f[7:11] == self.p.product
                and f[11:15] == self.p.base
                and f[15:19] == struct.pack("<I", self.p.version)
                and not self.offer
            ):
                if way[1] and self.p.patch_size > ROUTED_PATCH_MAX and not self.force:
                    self.say(
                        f"node {f[3:7].hex()} asks over {way[1]} repeaters, but the patch is larger than 10 KB: ignored "
                        "(--force serves it)"
                    )
                    return
                self.offer = now + self.rng.uniform(1, 8), way[0]
                self.say(f"node {f[3:7].hex()} asks for {self.p.version_text()}, {way[1]} repeaters between")
        elif len(f) > 16 and f[0] == WANT and f[3:7] == self.p.id and f[7:11] == self.id:
            way = self._path(f[15:])
            bits = f[15 + len(way[0]) :] if way else b""
            n = len(self.p.pieces)
            want = [i for i in range(len(bits) * 8) if bits[i // 8] >> i % 8 & 1]
            if not want or want[-1] >= n:
                return
            self.want, self.path, self.want_due, self.sent = want, way[0], now + COLLECT_S, 0
            cost = sum(self._cost(PIECE_HEAD + len(self.p.pieces[i])) for i in want)
            self.say(
                f"node {f[11:15].hex()} wants {len(want)} of {n} pieces: {cost:.0f} s of air in all, "
                f"{'at once' if self.duty >= 1 else f'about {cost / self.duty / 60:.0f} min at {self.duty * 100:g} %'}"
            )

    def _cost(self, payload, path=None):
        path = self.path if path is None else path
        return self.radio.airtime(payload, len(path) - 1) * ((path[0] & 63) + 1)

    def _budget_at(self, cost, now):
        """When `cost` seconds may be sent: now, or later."""
        while self.air and self.air[0][0] <= now - HOUR:
            self.air.popleft()
        used = sum(x for _, x in self.air)
        if used + cost <= self.duty * min(HOUR, now - self.start):
            return now
        if now - self.start < HOUR:
            return max(self.start + min((used + cost) / self.duty, HOUR), now + 1)
        return self.air[0][0] + HOUR + 0.001 if self.air else math.inf

    def step(self, now):
        """(frame for CMD_SEND_RAW_DATA or None, time to be called again)"""
        due = []
        if self.offer:
            due.append((self.offer[0], self.offer[1], None))
        if self.want:
            due.append((self.want_due, self.path, self.want[0]))
        if not due:
            return None, math.inf
        t, path, piece = min(due, key=lambda d: d[0])
        if piece is None:
            body = bytes([OFFER, 0, 0]) + self.id + self.p.raw
        else:
            while self.sent_day and self.sent_day[0] <= now - DAY:
                self.sent_day.popleft()
            if len(self.sent_day) >= LOADS_PER_DAY * len(self.p.pieces):
                t = max(t, self.sent_day[0] + DAY)
            body = bytes([PIECE, 0]) + self.p.id + struct.pack("<H", piece) + self.p.pieces[piece]
        cost = self._cost(len(body), path)
        t = max(t, self.free_at, self.heard_at + QUIET_S, self._budget_at(cost, now))
        if t > now:
            return None, t
        self.ctr = (self.ctr + 1) & 255  # repeaters drop a packet they have seen
        body = body[:1] + bytes([self.ctr]) + body[2:]
        self.air.append((now, cost))
        self.total_air += cost
        self.free_at = now + 2 * cost + (path[0] & 63) + 1
        if piece is None:
            self.offer = None
            self.say(f"offer sent, {self.total_air:.0f} s of air so far")
        else:
            self.want.pop(0)
            self.sent += 1
            self.sent_day.append(now)
            self.want_due = now + cost / self.duty  # spread evenly
            self.say(
                f"piece {piece}, {self.sent} of {self.sent + len(self.want)} in this round, "
                f"{self.total_air:.0f} s of air so far"
            )
            if not self.want:
                self.say("round complete; the node asks again if something is missing")
        return bytes([CMD_SEND_RAW_DATA]) + path + body, now


PIECE_HEAD = 8


class Companion:
    """The companion's framing on a serial port or a TCP socket: '<' or '>', length, payload."""

    def __init__(self, where):
        host, _, port = where.rpartition(":")
        if host and port.isdigit() and not os.path.exists(where):
            self.sock = socket.create_connection((host, int(port)), 10)
            self.fd = self.sock.fileno()
        else:
            import termios
            import tty

            self.fd = os.open(where, os.O_RDWR | os.O_NOCTTY)
            tty.setraw(self.fd)
            attr = termios.tcgetattr(self.fd)
            attr[4] = attr[5] = termios.B115200
            termios.tcsetattr(self.fd, termios.TCSANOW, attr)
        self.buf = b""

    def send(self, payload):
        data = b"<" + struct.pack("<H", len(payload)) + payload
        while data:
            data = data[os.write(self.fd, data) :]

    def receive(self, wait):
        """The next frame within `wait` seconds, or None."""
        end = time.monotonic() + wait
        while True:
            at = self.buf.find(b">")
            self.buf = self.buf[at:] if at >= 0 else b""
            if len(self.buf) >= 3:
                (n,) = struct.unpack_from("<H", self.buf, 1)
                if n > 300:  # not a frame: console text
                    self.buf = self.buf[1:]
                    continue
                if len(self.buf) >= 3 + n:
                    frame, self.buf = self.buf[3 : 3 + n], self.buf[3 + n :]
                    return frame
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.fd], [], [], left)[0]:
                return None
            data = os.read(self.fd, 4096)
            if not data:
                sys.exit("the companion closed the connection")
            self.buf += data

    def start(self):
        """Opens a session; the radio settings of the companion."""
        self.send(bytes([CMD_APP_START]) + b"\x03" + b" " * 6 + b"meshfw")
        end = time.monotonic() + 10
        while time.monotonic() < end:
            f = self.receive(end - time.monotonic())
            if f and f[0] == RESP_SELF_INFO and len(f) >= 58:
                bw, sf, cr = struct.unpack_from("<IBB", f, 52)
                return Radio(bw / 1000, sf, cr), f[58:].decode(errors="replace")
        sys.exit("no answer from the companion")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("companion")
    p.add_argument("package")
    p.add_argument("--duty", type=float, default=5.0, help="percent of any hour, 0.1 to 100 (default 5)")
    p.add_argument("--force", action="store_true", help="serve a patch over 10 KB through repeaters")
    a = p.parse_args()
    if not 0.1 <= a.duty <= 100:
        p.error("--duty is 0.1 to 100")
    with open(a.package, "rb") as f:
        try:
            package = Package(f.read())
        except (ValueError, IndexError) as e:
            sys.exit(f"{a.package}: {e or 'not a firmware package'}")
    link = Companion(a.companion)
    radio, name = link.start()

    def say(text):
        print(time.strftime("%H:%M:%S"), text, flush=True)

    h = Holder(package, radio, time.monotonic(), a.duty, a.force, say=say)
    say(
        f"companion {name}: holding {package.version_text()}, {len(package.pieces)} pieces, as {h.id.hex()}. Ctrl-C stops"
    )
    while True:
        out, again = h.step(time.monotonic())
        if out:
            link.send(out)
            continue
        f = link.receive(max(0.0, min(again - time.monotonic(), 60.0)))
        if f and f[0] == PUSH_RAW_DATA:
            h.heard(time.monotonic())
            h.frame(f[4:], time.monotonic())
        elif f and f[0] == RESP_ERR:
            say(f"the companion did NOT send the last packet (error {f[1] if len(f) > 1 else '?'})")
        elif f and f[0] == PUSH_LOG_RX:
            h.heard(time.monotonic())


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print()

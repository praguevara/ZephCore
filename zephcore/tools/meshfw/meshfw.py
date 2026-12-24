#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["pyserial>=3.5", "bleak>=0.22"]
# ///
# SPDX-License-Identifier: MIT
"""Updates MeshCore repeaters over LoRa, through a stock companion radio on this PC (docs/MESHFW.md).

    meshfw.py list                          the repeaters your companion knows
    meshfw.py status HILL ROOF              what their firmware is doing
    meshfw.py update HILL ROOF              newest release; `update HILL 1.19.2` for a certain one
    meshfw.py cmd HILL fw back              any repeater command, here: back to the previous release
    meshfw.py sign PACKAGE.mfw              with the key of your companion, for `load`
    meshfw.py load PACKAGE.mfw -c /dev/ttyACM0      put a package on a repeater that is on USB here

Repeaters are named as in the MeshCore app, or by the first digits of their key. The companion is found by itself on USB;
else say -c /dev/ttyACM0, COM5, 192.168.1.20:5000, ble or ble:NAME. Close the phone app meanwhile: a companion talks to one program.

`update` downloads the patch, signs it with the key of your companion and sends it. A repeater takes only patches signed with a key
it knows; the first time, this program offers to give it yours. Leave the program running until it says that everything
is delivered. Then the repeaters install by themselves, try the new release for a day and go back if it does not relay.
"""

import argparse
import collections
import getpass
import hashlib
import io
import json
import math
import os
from pathlib import Path
import queue
import random
import re
import shlex
import socket
import struct
import sys
import threading
import time
import urllib.error
import urllib.request
import zipfile

REPO = os.environ.get("MESHFW_REPO", "praguevara/ZephCore")

# lib/meshfw/zota.h, PROTOCOL.md
CHUNK, TAG, FANOUT, INLINE_MAX = 152, 8, 19, 4
FIXED, TRAILER = 57, 66
DOMAIN = b"ZephCore-OTA-v1\0"
QUERY, OFFER, WANT, PIECE = 0xD1, 0xD2, 0xD3, 0xD4
PIECE_HEAD = 8
MAX_REPEATERS = 4
ROUTED_PATCH_MAX = 20 * 1024
LOADS_PER_DAY = 20
COLLECT_S = 10.0
HOUR, DAY = 3600.0, 86400.0
LINE_BYTES = 112  # the USB console takes lines of up to 255 characters

# MeshCore companion protocol
CMD_APP_START, CMD_SEND_TXT, CMD_GET_CONTACTS, CMD_NEXT_MESSAGE = 1, 2, 4, 10
CMD_SEND_RAW, CMD_LOGIN, CMD_CONTACT_BY_KEY, CMD_SIGN_START, CMD_SIGN_DATA, CMD_SIGN_FINISH = 25, 26, 30, 33, 34, 35
OK, ERR, CONTACT, CONTACTS_END, SELF_INFO, SENT, MSG, NO_MORE, MSG3, SIGN_READY, SIGNATURE = (
    *(0, 1, 3, 4, 5, 6, 7, 10, 16, 19, 20),
)
PUSH_WAITING, PUSH_RAW, PUSH_LOGIN_OK, PUSH_LOGIN_FAIL = 0x83, 0x84, 0x85, 0x86
REPEATER, TXT_CLI, NO_PATH = 2, 1, 0xFF


class Failure(Exception):
    """Ends the command with this text."""


def divup(a, b):
    return -(-a // b)


def minutes(seconds):
    return f"{seconds / 3600:.1f} h" if seconds >= 5400 else f"{max(seconds / 60, 1):.0f} min"


# ---- packages ----

VERSION = r"\d+\.\d+\.\d+(?:-\d+)?"  # 1.19.2, or 1.19.2-1 for the first own release after it


def version_text(word):
    return ".".join(str(b) for b in word[:0:-1]) + (f"-{word[0]}" if word[0] else "")


def version_key(text):
    return tuple(int(x) for x in re.split("[.-]", text))


class Package:
    """A .mfw file: length, manifest (body, key hint, signature), tag pages, patch. From release.py it comes unsigned."""

    def __init__(self, blob):
        m = blob[1 : 1 + blob[0]] if blob else b""
        if not m or len(m) != blob[0] or m[0] != 0xA1 or not FIXED + TAG + TRAILER <= len(m) <= FIXED + INLINE_MAX * TAG + TRAILER:
            raise ValueError("not a firmware package")
        self.manifest, self.rest = m, blob[1 + len(m) :]
        self.product, self.base = m[3:7], m[7:11]
        self.patch_size = int.from_bytes(m[46:49], "little")
        self.version_word = m[49:53]
        self.version = version_text(self.version_word)
        self.id = hashlib.sha256(self.body).digest()[:4]
        chunks = divup(self.patch_size, CHUNK)
        pages = divup(chunks, FANOUT)
        levels = [chunks * TAG, self.patch_size]
        if pages > INLINE_MAX:
            levels.insert(0, pages * TAG)
        self.pieces, at, tags = [], 0, m[FIXED:-TRAILER]
        for i, size in enumerate(levels):
            level = [self.rest[at + k : at + min(k + CHUNK, size)] for k in range(0, size, CHUNK)]
            self._check(len(levels) - 1 - i, level, tags)
            self.pieces += level
            tags, at = b"".join(level), at + size
        if at != len(self.rest):
            raise ValueError("the package file is cut short or has bytes to spare")

    def _check(self, level, pieces, tags):
        """A node drops a wrong piece and asks for it for ever."""
        for i, data in enumerate(pieces):
            head = struct.pack("<BH", level, i) + self.manifest[11:19] + self.base + self.product
            if hashlib.sha256(head + data).digest()[:TAG] != tags[i * TAG : i * TAG + TAG]:
                raise ValueError("the package file is damaged")

    @property
    def body(self):
        return self.manifest[:-TRAILER]

    @property
    def signer(self):
        """First two bytes of the signer's key, None if unsigned"""
        return self.manifest[-TRAILER : -TRAILER + 2] if any(self.manifest[-TRAILER:]) else None

    def to_sign(self):
        return DOMAIN + self.body

    def signed(self, key, signature):
        self.manifest = self.body + key[:2] + signature

    def blob(self):
        return bytes([len(self.manifest)]) + self.manifest + self.rest


def load_lines(package):
    """`fw load` lines. One ends with the manifest: there the node checks the signature and clears its storage, and
    repeats that offset in its replies until it is ready."""
    cut = 1 + package[0]
    starts = [*range(0, cut, LINE_BYTES), *range(cut, len(package), LINE_BYTES)]
    return [f"fw load {i} {package[i : min(i + LINE_BYTES, cut if i < cut else len(package))].hex()}" for i in starts]


class Shelf:
    """The packages at hand: files given by the user, else those of a GitHub release, kept in a cache."""

    def __init__(self, files=(), say=print):
        self.say = say
        self.packages = []
        self.untried = set()  # releases that nobody has marked as proven on real boards
        for f in files:
            p = Path(f)
            for x in sorted(p.glob("*.mfw")) if p.is_dir() else [p]:
                if x.suffix == ".zip":
                    self._zip(x.read_bytes())
                else:
                    self._add(x.read_bytes(), x)
        self.local = bool(files)

    def _add(self, blob, name):
        try:
            self.packages.append(Package(blob))
        except (ValueError, IndexError) as e:
            raise Failure(f"{name}: {e or 'not a firmware package'}") from None

    def _zip(self, data):
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for name in z.namelist():
                if name.endswith(".mfw"):
                    self._add(z.read(name), name)

    @staticmethod
    def _get(url):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "meshfw"}), timeout=30) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code == 404:
                return None
            raise Failure(f"{url}: {e}") from None
        except OSError as e:
            raise Failure(f"cannot download {url}: {e}") from None

    def fetch(self, version):
        """Makes the packages that lead to `version` available (None: the newest); returns the version."""
        if self.local:
            have = sorted({p.version for p in self.packages}, key=version_key)
            if not have or (version and version not in have):
                raise Failure(f"no package for {version or 'any version'} in these files")
            return version or have[-1]
        if not version:
            found = []
            for r in json.loads(self._get(f"https://api.github.com/repos/{REPO}/releases?per_page=30") or b"[]"):
                m = re.fullmatch(f"({VERSION})-ota", r["tag_name"])
                if m and not r["draft"]:
                    found.append(m[1])
                    if r["prerelease"]:
                        self.untried.add(m[1])
            if not found:
                raise Failure(f"{REPO} has no release with updates yet; give package files with --package")
            version = max(found, key=version_key)
        cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "meshfw" / f"packages-{version}.zip"
        if not cache.exists():
            url = f"https://github.com/{REPO}/releases/download/{version}-ota/{cache.name}"
            self.say(f"downloading {url}")
            data = self._get(url)
            if data is None:
                raise Failure(f"{REPO} has no release {version} with updates")
            cache.parent.mkdir(parents=True, exist_ok=True)
            part = cache.with_suffix(".part")
            part.write_bytes(data)
            part.replace(cache)
        self._zip(cache.read_bytes())
        return version

    def find(self, product, base, version_word):
        for p in self.packages:
            if (p.product, p.base, p.version_word) == (product, base, version_word):
                return p
        return None


# ---- the way to the companion ----


class Framed:
    """USB serial and TCP: '<' or '>', length, payload."""

    def __init__(self):
        self.buf = b""

    def send(self, payload):
        self._write(b"<" + struct.pack("<H", len(payload)) + payload)

    def receive(self, wait):
        """The next frame within `wait` seconds, or None"""
        end = self.now() + wait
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
            left = end - self.now()
            if left <= 0:
                return None
            self.buf += self._read(min(left, 1.0))

    now = staticmethod(time.monotonic)


class Serial(Framed):
    def __init__(self, port):
        super().__init__()
        try:
            import serial
        except ImportError:
            raise Failure("needs pyserial: pip install pyserial, or start this program with `uv run`") from None
        try:
            self.port = serial.Serial(port, 115200, timeout=0)
        except (OSError, ValueError) as e:
            raise Failure(f"cannot open {port}: {e}") from None
        self.port.reset_input_buffer()

    def _write(self, data):
        self.port.write(data)

    def _read(self, wait):
        try:
            self.port.timeout = wait
            return self.port.read(1) + self.port.read(self.port.in_waiting)
        except OSError as e:
            raise Failure(f"the companion was unplugged: {e}") from None


class Tcp(Framed):
    def __init__(self, host, port):
        super().__init__()
        try:
            self.sock = socket.create_connection((host, port), 10)
        except OSError as e:
            raise Failure(f"cannot reach {host}:{port}: {e}") from None

    def _write(self, data):
        self.sock.settimeout(10)
        self.sock.sendall(data)

    def _read(self, wait):
        self.sock.settimeout(max(wait, 0.001))
        try:
            data = self.sock.recv(4096)
        except TimeoutError:
            return b""
        except OSError as e:
            raise Failure(f"lost the companion: {e}") from None
        if not data:
            raise Failure("the companion closed the connection")
        return data


class Ble:
    """Nordic UART service, one frame per write or notification. The PIN is asked by the system."""

    SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
    RX, TX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e", "6e400003-b5a3-f393-e0a9-e50e24dcca9e"
    now = staticmethod(time.monotonic)

    def __init__(self, name, say=print):
        try:
            import asyncio

            import bleak
        except ImportError:
            raise Failure("needs bleak: pip install bleak, or start this program with `uv run`") from None
        self.asyncio, self.bleak = asyncio, bleak
        self.frames = queue.Queue()
        self.loop = asyncio.new_event_loop()
        threading.Thread(target=self.loop.run_forever, daemon=True).start()
        say("looking for the companion over Bluetooth")
        self._run(self._connect(name))

    def _run(self, job):
        try:
            return self.asyncio.run_coroutine_threadsafe(job, self.loop).result(60)
        except (self.bleak.exc.BleakError, OSError, TimeoutError) as e:
            raise Failure(f"Bluetooth: {e or type(e).__name__}") from None

    async def _connect(self, name):
        def match(d, adv):
            label = (adv.local_name or d.name or "").lower()
            if name:
                return name.lower() in label or d.address.lower() == name.lower()
            return self.SERVICE in adv.service_uuids

        device = await self.bleak.BleakScanner.find_device_by_filter(match, timeout=15)
        if not device:
            raise Failure("no companion found over Bluetooth. Is the phone app still connected to it?")
        self.client = self.bleak.BleakClient(device, disconnected_callback=lambda _: self.frames.put(None))
        await self.client.connect()
        await self.client.start_notify(self.TX, lambda _, data: self.frames.put(bytes(data)))

    def send(self, payload):
        self._run(self.client.write_gatt_char(self.RX, payload, response=True))

    def receive(self, wait):
        try:
            f = self.frames.get(timeout=max(wait, 0.001))
        except queue.Empty:
            return None
        if f is None:
            raise Failure("lost the Bluetooth connection")
        return f


def connect(where, say=print):
    if not where:
        try:
            from serial.tools import list_ports
        except ImportError:
            raise Failure("needs pyserial: pip install pyserial, or start this program with `uv run`") from None
        ports = [p.device for p in list_ports.comports() if p.vid is not None]
        if len(ports) != 1:
            raise Failure(
                "which companion? Say -c "
                + (" or ".join(ports) if ports else "PORT; none is on USB. Others: ADDRESS:PORT for WiFi, ble for Bluetooth")
            )
        where = ports[0]
    if where == "ble" or where.startswith("ble:"):
        return Ble(where[4:], say)
    host, _, port = where.rpartition(":")
    if host and port.isdigit() and not os.path.exists(where):
        return Tcp(host, int(port))
    return Serial(where)


# ---- the companion ----


class Radio:
    """Air time of a packet, as RadioLib and the nodes compute it (explicit header, CRC on)"""

    def __init__(self, bw_khz, sf, cr):
        self.symbol = (1 << sf) / bw_khz / 1000
        self.sf, self.cr = sf, cr
        self.preamble = 32 if sf <= 8 else 16

    def airtime(self, payload, path_bytes):
        bits = 8 * (payload + path_bytes + 2) - 4 * self.sf + 44
        slow = 2 if self.symbol > 0.016 else 0
        return (self.preamble + 4.25 + 8 + max(divup(bits, 4 * (self.sf - slow)) * self.cr, 0)) * self.symbol


class Contact:
    def __init__(self, f):
        self.key, self.type, way = f[1:33], f[33], f[35]
        self.name = f[100:132].split(b"\0")[0].decode(errors="replace")
        self.hops = None if way == NO_PATH else way & 63
        size = (way >> 6) + 1
        # The path leads from here to the repeater. A frame has room for hashes of 2 bytes.
        self.path = [f[36 + i * size : 36 + (i + 1) * size][:2] for i in range(self.hops or 0)]

    def via(self):
        """For `fw update`: from the repeater to here"""
        return ",".join(h.hex() for h in reversed(self.path))


class Companion:
    def __init__(self, link, say=print):
        self.link, self.say = link, say
        self.pushed = collections.deque()  # frames for others than the one who waits
        self.count = random.randrange(100)
        self.contacts = {}
        info = self.ask(bytes([CMD_APP_START, 3]) + b" " * 6 + b"meshfw", SELF_INFO, wait=5, tries=3)
        if not info or len(info) < 58:
            raise Failure("no answer from the companion. Is it one (not a repeater), and is no app connected to it?")
        self.key = info[4:36]
        bw, sf, cr = struct.unpack_from("<IBB", info, 52)
        self.radio, self.name = Radio(bw / 1000, sf, cr), info[58:].decode(errors="replace")

    def receive(self, wait, types=None):
        """The next frame; with `types` the next of these, others are kept for later."""
        if types is None and self.pushed:
            return self.pushed.popleft()
        end = self.link.now() + wait
        while True:
            f = self.link.receive(max(end - self.link.now(), 0))
            if f is None:
                return None
            if types is None or f[:1] and f[0] in types:
                return f
            if f[:1] and f[0] in (PUSH_RAW, PUSH_WAITING):
                self.pushed.append(f)

    def ask(self, payload, *types, wait=5.0, tries=1):
        for _ in range(tries):
            self.link.send(payload)
            f = self.receive(wait, (*types, ERR))
            if f and f[0] != ERR:
                return f
        return None

    def load_contacts(self):
        self.link.send(bytes([CMD_GET_CONTACTS]))
        while f := self.receive(10, (CONTACT, CONTACTS_END, ERR)):
            if f[0] != CONTACT:
                break
            if len(f) >= 132:
                c = Contact(f)
                self.contacts[c.key] = c
        return [c for c in self.contacts.values() if c.type == REPEATER]

    def refresh(self, contact):
        f = self.ask(bytes([CMD_CONTACT_BY_KEY]) + contact.key, CONTACT)
        return Contact(f) if f and len(f) >= 132 else contact

    def sign(self, data):
        ok = self.ask(bytes([CMD_SIGN_START]), SIGN_READY)
        for i in range(0, len(data), 128):
            ok = ok and self.ask(bytes([CMD_SIGN_DATA]) + data[i : i + 128], OK)
        f = ok and self.ask(bytes([CMD_SIGN_FINISH]), SIGNATURE, wait=10)
        if not f or len(f) < 65:
            raise Failure("this companion cannot sign: update its firmware")
        return f[1:65]

    def login(self, contact, password):
        """True, False (refused or no admin), None (no answer)"""
        sent = self.ask(bytes([CMD_LOGIN]) + contact.key + password.encode(), SENT)
        if not sent:
            return None
        end = self.link.now() + struct.unpack_from("<I", sent, 6)[0] / 1000 + 5
        while f := self.receive(end - self.link.now(), (PUSH_LOGIN_OK, PUSH_LOGIN_FAIL)):
            if f[2:8] == contact.key[:6]:
                return f[0] == PUSH_LOGIN_OK and bool(f[1] & 1)
        return None

    def _messages(self):
        """Everything that waits in the companion, as (key start, type, text). Reading takes it away from the phone app."""
        while f := self.ask(bytes([CMD_NEXT_MESSAGE]), MSG, MSG3, 8, 17, 27, NO_MORE):
            if f[0] == NO_MORE:
                return
            at = {MSG: 1, MSG3: 4}.get(f[0])
            if at is None:
                self.say("a channel message arrived; the phone app will not show it: " + f[8:].decode(errors="replace"))
                continue
            yield f[at : at + 6], f[at + 7], f[at + 12 :].decode(errors="replace").rstrip("\0")

    def command(self, contact, text, tries=3):
        """A repeater command over the mesh; its reply, or None"""
        for _ in range(tries):
            self.count = (self.count + 1) % 100
            mark = f"{self.count:02d}|"
            head = bytes([CMD_SEND_TXT, TXT_CLI, 0]) + bytes(4) + contact.key[:6]
            sent = self.ask(head + (mark + text).encode(), SENT)
            if not sent:
                continue
            end = self.link.now() + struct.unpack_from("<I", sent, 6)[0] / 1000 + 4
            while self.link.now() < end:
                waiting = next((f for f in self.pushed if f[0] == PUSH_WAITING), None)
                if waiting:
                    self.pushed.remove(waiting)
                elif not self.receive(end - self.link.now(), (PUSH_WAITING,)):
                    break
                reply = None
                for key, kind, body in self._messages():
                    if key != contact.key[:6] or kind != TXT_CLI:
                        who = next((c.name for c in self.contacts.values() if c.key[:6] == key), key.hex())
                        self.say(f"message from {who}, which the phone app will not show any more: {body}")
                    elif body.startswith(mark):
                        reply = body[len(mark) :].strip().removeprefix("> ")
                if reply is not None:
                    return reply
        return None


# ---- sending ----


class Sender:
    """PROTOCOL.md, "A holder without state", for any number of packages. No I/O: it gets frames and the time and says what to send."""

    def __init__(self, find, radio, now, duty=5.0, force=False, rng=random, say=print):
        self.find, self.radio, self.duty, self.force, self.rng, self.say = find, radio, duty / 100, force, rng, say
        self.id = rng.randbytes(4)
        self.start = self.free_at = self.busy_at = now
        self.ctr = rng.randrange(256)
        self.air = collections.deque()  # (time, seconds)
        self.total_air = 0.0
        self.offers = {}  # asker: (due, path, package)
        self.rounds = {}  # (package id, path): [due, places, package]
        self.packages = {}
        self.pieces_day = collections.deque()
        self.unknown = set()
        self.sent = 0

    @staticmethod
    def _path(b):
        """path_len byte + hashes of a way back at the start of b, or None"""
        if not b:
            return None
        n, size = b[0] & 63, (b[0] >> 6) + 1
        if n > MAX_REPEATERS or size > 2 or len(b) < 1 + n * size or (n == 0 and b[0]):
            return None
        return bytes(b[: 1 + n * size])

    def frame(self, f, now):
        if len(f) >= 20 and f[0] == QUERY:
            way = self._path(f[19:])
            if way and len(f) == 19 + len(way):
                self._query(f, way, now)
        elif len(f) > 16 and f[0] == WANT and f[7:11] == self.id and f[3:7] in self.packages:
            way = self._path(f[15:])
            if way:
                self._want(self.packages[f[3:7]], way, f[15 + len(way) :], now)

    def _query(self, f, way, now):
        node, package = f[3:7].hex(), self.find(f[7:11], f[11:15], f[15:19])
        if not package:
            if f[7:15] not in self.unknown:
                self.unknown.add(f[7:15])
                self.say(f"a repeater asks for a patch to {version_text(f[15:19])} that does not exist for the exact build it runs")
            return
        hops = way[0] & 63
        if hops and package.patch_size > ROUTED_PATCH_MAX and not self.force:
            self.say(
                f"the patch has {package.patch_size / 1024:.0f} KB. Through {hops} repeater{'s' * (hops > 1)} it takes "
                f"{self._cost_of(package, way) / (hops + 1):.0f} s of air from each: --force does it"
            )
            return
        self.packages[package.id] = package
        self.offers.setdefault(node, (now + self.rng.uniform(0.5, 3), way, package))

    def _want(self, package, way, bits, now):
        places = {i for i in range(len(bits) * 8) if bits[i // 8] >> i % 8 & 1}
        if not places or max(places) >= len(package.pieces):
            return
        round_ = self.rounds.get((package.id, way))
        if round_:
            round_[1] |= places
            return
        self.rounds[package.id, way] = [now + COLLECT_S, places, package]
        cost = sum(self._cost(PIECE_HEAD + len(package.pieces[i]), way) for i in places)
        self.say(f"sending {len(places)} of {len(package.pieces)} pieces, about {minutes(cost / self.duty)} at {self.duty * 100:g} % duty")

    def _cost(self, payload, way):
        return self.radio.airtime(payload, len(way) - 1) * ((way[0] & 63) + 1)

    def _cost_of(self, package, way):
        return sum(self._cost(PIECE_HEAD + len(p), way) for p in package.pieces)

    def _budget_at(self, cost, now):
        """When `cost` seconds may be sent: now, or later"""
        while self.air and self.air[0][0] <= now - HOUR:
            self.air.popleft()
        used = sum(x for _, x in self.air)
        if used + cost <= self.duty * min(HOUR, now - self.start):
            return now
        if now - self.start < HOUR:
            return max(self.start + min((used + cost) / self.duty, HOUR), now + 1)
        return self.air[0][0] + HOUR + 0.001 if self.air else math.inf

    def step(self, now):
        """(payload for CMD_SEND_RAW or None, time to be called again)"""
        due = [(t, 0, k) for k, (t, _, _) in self.offers.items()] + [(r[0], 1, k) for k, r in self.rounds.items()]
        if not due:
            return None, math.inf
        t, is_piece, key = min(due, key=lambda d: d[:2])
        if is_piece:
            _, places, package = self.rounds[key]
            way, piece = key[1], min(places)
            body = bytes([PIECE, 0]) + package.id + struct.pack("<H", piece) + package.pieces[piece]
            while self.pieces_day and self.pieces_day[0] <= now - DAY:
                self.pieces_day.popleft()
            if len(self.pieces_day) >= LOADS_PER_DAY * sum(len(p.pieces) for p in self.packages.values()):
                t = max(t, self.pieces_day[0] + DAY)
        else:
            _, way, package = self.offers[key]
            body = bytes([OFFER, 0, 0]) + self.id + package.manifest
        cost = self._cost(len(body), way)
        t = max(t, self.free_at, self._budget_at(cost, now))
        if t > now:
            return None, t
        self.ctr = (self.ctr + 1) & 255  # repeaters drop a packet they have seen
        self.air.append((now, cost))
        self.total_air += cost
        self.free_at = now + 2 * cost + (way[0] & 63) + (1 if way[0] & 63 else 0.3)
        self.busy_at = now
        if is_piece:
            places.remove(piece)
            self.sent += 1
            self.pieces_day.append(now)
            self.rounds[key][0] = now + cost / self.duty  # spread evenly
            if not places:
                del self.rounds[key]
        else:
            del self.offers[key]
        return bytes([CMD_SEND_RAW]) + way + body[:1] + bytes([self.ctr]) + body[2:], now

    def left(self):
        return sum(len(r[1]) for r in self.rounds.values())


# ---- commands ----

HAS_ALL = ("building", "ready", "installing", "trial", "holding", "going back")


def quoted(node):
    return f'"{node.name}"' if os.name == "nt" else shlex.quote(node.name)


def state_of(reply):
    return reply.split(":")[0]


class Program:
    def __init__(self, companion, yes=False, password=None, say=print, prompt=input, secret=getpass.getpass):
        self.co, self.yes, self.password, self.say, self.prompt, self.secret = companion, yes, password, say, prompt, secret
        self.key = companion.key

    def confirm(self, question):
        return self.yes or self.prompt(f"{question} [Y/n] ").strip().lower() in ("", "y", "yes")

    def pick(self, names):
        repeaters, out = self.co.load_contacts(), []
        for name in names:
            n = name.lower()
            hits = [c for c in repeaters if c.name.lower() == n]
            hits = hits or [c for c in repeaters if c.name.lower().startswith(n)]
            if not hits and len(n) >= 4:
                hits = [c for c in repeaters if c.key.hex().startswith(n)]
            if len(hits) != 1:
                raise Failure(
                    f"{name}: " + ("fits " + ", ".join(c.name for c in hits) if hits else "your companion knows no such repeater")
                )
            out += [c for c in hits if c not in out]
        return out

    def open(self, node):
        """First contact: the reply to `fw`. Logs in if this companion is not yet an admin there."""
        reply = self.co.command(node, "fw", tries=1)
        for _ in range(3):
            if reply is not None:
                break
            if self.password is None:
                self.password = self.secret(f"admin password of {node.name}: ")
            if self.co.login(node, self.password):
                reply = self.co.command(node, "fw")
                break
            # A repeater does not answer a wrong password.
            self.say(f"{node.name}: no answer. Wrong admin password, or out of reach")
            self.password = None
        if reply is None:
            raise Failure(f"{node.name} does not answer")
        if not re.match(r"[a-z ]+: ", reply):
            raise Failure(f"{node.name} has no firmware with updates over LoRa yet; the first one goes on by cable ({reply})")
        return reply

    def trust(self, node):
        """Makes sure that the node takes our signature."""
        reply = self.co.command(node, "fw keys") or ""
        keys = re.findall(r"key(\d) (\w+)", reply)
        if len(keys) != 2:
            raise Failure(f"{node.name}: no answer about its keys ({reply})")
        if any(k == self.key[:8].hex() for _, k in keys):
            return
        free = next((i for i, k in keys if k == "none"), None)
        if free is None:
            raise Failure(
                f"{node.name} takes updates from two other keys only ({', '.join(k for _, k in keys)}). To replace the second one with "
                f"yours: meshfw.py cmd {quoted(node)} set fw.key2 {self.key.hex()}"
            )
        if not self.confirm(f"{node.name} does not know your companion yet. Let {self.co.name} sign updates for it?"):
            raise Failure(f"{node.name}: not updated")
        reply = self.co.command(node, f"set fw.key{free} {self.key.hex()}") or "no answer"
        if self.key[:8].hex() not in reply:
            raise Failure(f"{node.name}: {reply}")

    def signed(self, package):
        if package and package.signer != self.key[:2]:
            package.signed(self.key, self.co.sign(package.to_sign()))
        return package

    def list(self):
        nodes = self.co.load_contacts()
        for c in sorted(nodes, key=lambda c: c.name.lower()):
            way = "path unknown" if c.hops is None else "direct" if not c.hops else "via " + ",".join(h.hex() for h in c.path)
            self.say(f"{c.name:32} {c.key[:4].hex()}  {way}")
        if not nodes:
            self.say("your companion knows no repeaters yet")

    def status(self, nodes):
        for n in nodes:
            try:
                self.say(f"{n.name}: {self.open(n)}")
            except Failure as e:
                self.say(str(e) if str(e).startswith(n.name) else f"{n.name}: {e}")

    def cmd(self, node, text):
        self.open(node)
        # Once: a second `reboot` would not be the same as one.
        self.say(self.co.command(node, text, tries=1) or "sent, but no answer came")

    def _start(self, node, version, force, install):
        """Tells one node to ask for its patch. True: we have to send."""
        reply = self.open(node)
        running = re.search(f"running ({VERSION})", reply)
        if running and version_key(running[1]) >= version_key(version):
            self.say(f"{node.name}: already runs {running[1]}")
            return False
        if version in reply and state_of(reply) in HAS_ALL[:4]:
            self.say(f"{node.name}: {reply}")
            return False
        self.trust(node)
        node = self.co.refresh(node)
        if node.hops is not None and node.hops > MAX_REPEATERS:
            raise Failure(f"{node.name} is {node.hops} repeaters away; {MAX_REPEATERS} are the limit. Go nearer")
        line = f"fw {'update' if install else 'get'} {version}" + (f" via {node.via()}" if node.path else "")
        reply = self.co.command(node, line + (" force" if force else "")) or "no answer"
        if state_of(reply) not in ("asking", "getting", "listening"):
            raise Failure(f"{node.name}: {reply}")
        self.say(f"{node.name}: {reply}")
        return True

    def update(self, nodes, shelf, version=None, duty=5.0, force=False, install=True):
        version = shelf.fetch(version)
        if version in shelf.untried and not self.confirm(f"{version} is a pre-release: built and tested by a machine only. Go on?"):
            return False
        self.say(f"release {version}, signed by your companion {self.co.name}")
        now = self.co.link.now
        sender = Sender(lambda *a: self.signed(shelf.find(*a)), self.co.radio, now(), duty, force, say=self.say)
        todo, failed = {}, False
        for n in nodes:
            try:
                if self._start(n, version, force, install):
                    todo[n.key] = n
            except Failure as e:
                failed = True
                self.say(str(e))
        if todo:
            self.say("sending. Leave this running; Ctrl-C stops it, and the same command goes on later")
        look, shown = now() + 300, now()
        while todo:
            out, again = sender.step(now())
            if out:
                self.co.link.send(out)
                look = max(look, now() + 120)
                if now() - shown > 60 and sender.left():
                    shown = now()
                    self.say(f"  {sender.left()} pieces left in this round")
                continue
            due = again if sender.rounds or sender.offers else look
            f = self.co.receive(min(max(due - now(), 0.01), 60.0))
            if f and f[0] == PUSH_RAW:
                before = len(sender.unknown)
                sender.frame(f[4:], now())
                if len(sender.unknown) > before:
                    look = min(look, now() + 60)
            elif f and f[0] == ERR:
                self.say("the companion could not send a packet; the repeater will ask for it again")
            if now() >= look and not sender.rounds and not sender.offers:
                for key, n in list(todo.items()):
                    reply = self.co.command(n, "fw", tries=2)
                    if reply and (state_of(reply) in HAS_ALL or f"running {version}" in reply):
                        del todo[key]
                        self.say(f"{n.name}: has everything. {reply}")
                    elif reply and sender.unknown and state_of(reply) == "asking":
                        del todo[key]
                        failed = True
                        self.co.command(n, "fw drop")
                        self.say(
                            f"{n.name}: there is no patch from the build it runs to {version}. An older version may be a step on the way "
                            f"(meshfw.py update {quoted(n)} VERSION); else the cable"
                        )
                    elif reply:
                        self.say(f"{n.name}: {reply}")
                look = now() + 600
        if not failed:
            self.say(
                f"done. The repeaters go on by themselves; look with: meshfw.py status {' '.join(map(quoted, nodes))}"
            )
        return not failed


class Console:
    """The USB console of a repeater"""

    def __init__(self, path):
        self.link = Serial(path)

    def ask(self, line, wait=10.0):
        """One command; its reply, or None. The console echoes the line and answers `  -> reply`."""
        self.link._write(line.encode() + b"\r")
        buf, end = b"", time.monotonic() + wait
        while time.monotonic() < end:
            buf += self.link._read(0.2)
            m = re.search(rb"  -> ([^\r\n]*)\r\n", buf)
            if m:
                return m[1].decode(errors="replace")
        return None


def load(console, package, say=print):
    """`fw load` lines until the node has it all; its last reply"""
    lines = {int(x.split()[2]): x for x in load_lines(package)}
    off, last, since = 0, -1, time.monotonic()
    while True:
        reply = console.ask(lines.get(off) or f"fw load {off} {package[off : off + LINE_BYTES].hex()}")
        if reply is None:
            raise Failure("no answer from the repeater")
        m = re.search(r"\bat (\d+)$", reply)
        if not m:
            return reply  # "loaded: ..." or a refusal
        off = int(m[1])
        if off < last:
            raise Failure(f"the repeater started over at {off}: {reply}")
        if off != last:
            last, since = off, time.monotonic()
            say(f"\r{off} of {len(package)} bytes", end="", flush=True)
        elif time.monotonic() - since > 60:
            raise Failure(f"stuck: {reply}")
        else:
            time.sleep(0.2)


def arguments():
    p = argparse.ArgumentParser(prog="meshfw.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument(
        "-c", "--companion", default=os.environ.get("MESHFW_COMPANION"), help="serial port, ADDRESS:PORT, ble or ble:NAME"
    )
    common.add_argument("-y", "--yes", action="store_true", help="do not ask")
    sub = p.add_subparsers(dest="command", required=True)
    sub.add_parser("list", parents=[common], help="repeaters that the companion knows")
    sub.add_parser("status", parents=[common], help="what their firmware is doing").add_argument("repeater", nargs="+")
    u = sub.add_parser("update", parents=[common], help="bring repeaters to a release")
    u.add_argument("repeater", nargs="+", help="names; a version such as 1.19.2 at the end, else the newest")
    u.add_argument("--package", action="append", default=[], help="own package files or a folder with them, instead of a download")
    u.add_argument("--duty", type=float, default=5.0, help="percent of any hour that all senders may use, 0.1 to 100 (default 5)")
    u.add_argument("--force", action="store_true", help="also patches over 20 KB through repeaters")
    u.add_argument("--no-install", action="store_true", help="only deliver; install later with `cmd REPEATER fw install VERSION`")
    x = sub.add_parser("cmd", parents=[common], help="send a command to a repeater")
    x.add_argument("repeater")
    x.add_argument("text", nargs="+")
    x = sub.add_parser("sign", parents=[common], help="sign package files with the key of the companion")
    x.add_argument("package", nargs="+")
    x = sub.add_parser("load", parents=[common], help="put a signed package on a repeater that is on USB here")
    x.add_argument("package")
    return p


def run(a, p):
    if a.command == "load":
        package = Path(a.package).read_bytes()
        if not Shelf([a.package]).packages[0].signer:
            raise Failure(f"{a.package} is not signed yet: meshfw.py sign {a.package}")
        if not a.companion:
            p.error("load needs -c PORT, the USB port of the repeater")
        reply = load(Console(a.companion), package)
        if "loaded " not in reply:
            raise Failure(f"NOT loaded: {reply}")
        print(f"\n{reply}")
        return True
    version = None
    if a.command == "update":
        if not 0.1 <= a.duty <= 100:
            p.error("--duty is 0.1 to 100")
        if re.fullmatch(VERSION, a.repeater[-1]):
            version = a.repeater.pop()
        if not a.repeater:
            p.error("which repeater?")

    def say(text):
        print(time.strftime("%H:%M:%S"), text, flush=True) if a.command == "update" else print(text, flush=True)

    program = Program(Companion(connect(a.companion, say), say), a.yes, os.environ.get("MESHFW_PASSWORD"), say)
    if a.command == "list":
        program.list()
    elif a.command == "sign":
        for f in a.package:
            Path(f).write_bytes(program.signed(Shelf([f]).packages[0]).blob())
            say(f"{f}: signed by {program.co.name}")
    elif a.command == "status":
        program.status(program.pick(a.repeater))
    elif a.command == "cmd":
        program.cmd(program.pick([a.repeater])[0], " ".join(a.text))
    else:
        return program.update(
            program.pick(a.repeater), Shelf(a.package, say), version, a.duty, a.force, install=not a.no_install
        )
    return True


def main():
    p = arguments()
    try:
        sys.exit(0 if run(p.parse_args(), p) else 1)
    except Failure as e:
        sys.exit(str(e))
    except OSError as e:
        sys.exit(f"{e}")
    except KeyboardInterrupt:
        sys.exit("\nstopped; the same command goes on where it was")


if __name__ == "__main__":
    main()

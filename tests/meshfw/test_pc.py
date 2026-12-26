#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The PC program (tools/meshfw/meshfw.py) against real node code: bench.c simulates the nodes, the repeaters and the radio, and this
file plays the stock companion between them, as zephcore/app/CompanionMesh.cpp behaves. Time is simulated.

    test_pc.py BENCH IMAGES"""

import collections
import io
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "zephcore/tools/meshfw"))
import meshfw  # noqa: E402


class Bench:
    def __init__(self, nodes, relays, loss):
        self.p = subprocess.Popen(
            [sys.argv[1], sys.argv[2], str(nodes), str(relays), str(loss)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            text=True,
        )

    def ask(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        out = []
        while (x := self.p.stdout.readline().rstrip("\n")) != ".":
            assert self.p.poll() is None, "the bench stopped"
            out.append(x)
        return out

    def close(self):
        self.p.stdin.close()
        assert self.p.wait() == 0, "the world found a broken rule"


class Link:
    """A stock companion with `nodes` repeaters as contacts, each behind `relays` stock repeaters"""

    PASSWORD = "secret"

    def __init__(self, nodes=1, relays=0, loss=0.0, size=2, stock=(), deaf=0):
        self.bench, self.t, self.out = Bench(nodes, relays, loss), 0.0, collections.deque()
        self.nodes = {bytes([0x50 + i]) * 32: i for i in range(nodes)}
        self.admin, self.queue = set(), collections.deque()
        self.path = [bytes([0xA0 + i, 0x11])[:size] for i in reversed(range(relays))]
        self.size, self.stock, self.deaf, self.said, self.sent = size, stock, deaf, [], 0

    def now(self):
        return self.t

    def receive(self, wait):
        end = self.t + wait
        while not self.out:
            if self.t >= end:
                return None
            step = min(end - self.t, 0.25)
            self.t += step
            for x in self.bench.ask(f"run {round(step * 1000)}"):
                self.out.append(bytes([meshfw.PUSH_RAW, 20, 200, 0xFF]) + bytes.fromhex(x.split()[1]))
        return self.out.popleft()

    def contact(self, key):
        i = self.nodes[key]
        way = bytes([(self.size - 1) << 6 | len(self.path)]) if self.path else b"\0"
        return (
            bytes([3]) + key + bytes([2, 0]) + way + b"".join(self.path).ljust(64, b"\0") + f"Hill {i}".encode().ljust(32, b"\0") + bytes(16)
        )

    def message(self, frame):
        self.queue.append(frame)
        self.out.append(bytes([meshfw.PUSH_WAITING]))

    def send(self, f):
        assert len(f) <= 172
        c, ok, out = f[0], bytes([0]), self.out.append
        if c == meshfw.CMD_APP_START:
            out(bytes([5, 1, 22, 22]) + bytes(range(32)) + bytes(12) + struct.pack("<IIBB", 869618, 62500, 8, 8) + b"Pablo")
        elif c == meshfw.CMD_GET_CONTACTS:
            out(bytes([2]) + bytes(4))
            for k in self.nodes:
                out(self.contact(k))
            out(bytes([4]) + bytes(4))
        elif c == meshfw.CMD_CONTACT_BY_KEY:
            out(self.contact(f[1:33]))
        elif c == meshfw.CMD_LOGIN:
            right = f[33:].decode() == self.PASSWORD
            out(bytes([6, 0]) + f[1:5] + struct.pack("<I", 3000))
            self.t += 2
            if right:  # a repeater says nothing to a wrong password
                self.admin.add(f[1:33])
                out(bytes([0x85, 1]) + f[1:7])
        elif c == meshfw.CMD_SEND_TXT:
            assert f[1] == 1
            key = next(k for k in self.nodes if k[:6] == f[7:13])
            out(bytes([6, 0]) + bytes(4) + struct.pack("<I", 4000))
            self.deaf -= 1
            if key in self.admin and self.deaf < 0:
                mark, text = f[13:16], f[16:].decode()
                self.said.append(text)
                reply = "Unknown command" if self.nodes[key] in self.stock else self.bench.ask(f"cli {self.nodes[key]} {text}")[0]
                self.message(bytes([16, 0, 0, 0]) + key[:6] + bytes([255, 1]) + bytes(4) + mark + reply.encode())
        elif c == meshfw.CMD_NEXT_MESSAGE:
            out(self.queue.popleft() if self.queue else bytes([10]))
        elif c == meshfw.CMD_SEND_RAW:
            n = 1 + (f[1] & 63) * ((f[1] >> 6) + 1)
            self.sent += 1
            self.bench.ask(f"send {f[1 : 1 + n].hex()} {f[1 + n :].hex()}")
            out(ok)
        else:
            out(bytes([1, 1]))

    def image(self, i):
        return tuple(map(int, self.bench.ask(f"image {i}")[0].split()))


V1190, V1191 = 1, 2
log = []


def program(link, secret=lambda _: Link.PASSWORD, prompt=lambda _: ""):
    return meshfw.Program(meshfw.Companion(link, log.append), prompt=prompt, secret=secret, say=log.append)


def shelf(link):
    s = meshfw.Shelf(say=log.append)
    s.packages, s.local = [meshfw.Package(bytes.fromhex(link.bench.ask("package")[0]))], True
    return s


def names(link):
    return [f"Hill {i}" for i in range(len(link.nodes))]


def update(link, **kw):
    p = program(link)
    return p.update(p.pick(names(link)), shelf(link), **kw)


def later(link, hours):
    end = link.t + hours * 3600
    while link.t < end:
        link.receive(end - link.t)


def direct():
    link = Link()
    assert update(link)
    assert any("has everything" in x for x in log)
    later(link, 2)
    assert link.image(0) == (V1191, 1), "it should be on trial"
    later(link, 27)
    assert link.image(0) == (V1191, 0), "and then kept"
    program(link).status(program(link).pick(["hill"]))
    assert "running 1.19.1" in log[-1]
    before = link.sent
    assert update(link) and "already runs" in " ".join(log[-3:]) and link.sent == before
    return link


def through_repeaters():
    link = Link(relays=3, loss=0.1)
    assert update(link)
    later(link, 3)
    assert link.image(0)[0] == V1191
    assert any(re.fullmatch("fw update 1.19.1 [0-9a-f]{32} via a011,a111,a211", x) for x in link.said), link.said
    return link


def short_hashes():
    link = Link(relays=1, size=1)
    assert update(link)
    assert any(re.fullmatch("fw update 1.19.1 [0-9a-f]{32} via a0", x) for x in link.said), link.said
    return link


def four_at_once():
    link = Link(nodes=4, loss=0.1)
    assert update(link)
    assert link.sent < 2.2 * 58, f"{link.sent} packets: they should overhear each other's"
    return link


def stop_and_go_on():
    link = Link()

    class Stop(Exception):
        pass

    send = link.send

    def cut(f):
        send(f)
        if f[0] == meshfw.CMD_SEND_RAW and link.sent == 20:
            raise Stop

    link.send = cut
    try:
        update(link)
        raise AssertionError("not stopped")
    except Stop:
        link.send = send
    link.out.clear()
    later(link, 1)
    log.clear()
    assert update(link)
    asked = int(next(x for x in log if x.startswith("sending ") and "pieces" in x).split()[1])
    assert asked < 50, f"it should not start over, but asks for {asked}"
    return link


def passwords():
    link = Link(deaf=1)
    answers = ["wrong", Link.PASSWORD]
    p = program(link, secret=lambda _: answers.pop(0))
    assert p.open(p.pick(["Hill 0"])[0]).startswith("idle")
    assert not answers and not any("usual password" in x for x in log)
    link.bench.close()
    link = Link()
    link.PASSWORD = "password"
    p = program(link, secret=lambda _: "password")
    p.open(p.pick(["Hill 0"])[0])
    assert any("usual password" in x for x in log)
    return link


def refusals():
    link = Link(nodes=2, stock=(1,))
    s = shelf(link)
    s.untried.add("1.19.1")
    p = program(link, prompt=lambda _: "n")
    assert not p.update(p.pick(names(link)), s) and set(link.said) == {"fw", "fw id"}, link.said
    p = program(link)
    p.cmd(p.pick(["Hill 0"])[0], "set fw.lock usb")
    assert not p.update(p.pick(names(link)), s)
    assert any("fw.lock is usb" in x for x in log) and any("Hill 1 has no firmware with updates" in x for x in log)
    try:
        p.pick(["valley"])
        raise AssertionError("no such repeater")
    except meshfw.Failure:
        pass
    return link


def no_patch():
    """The node runs a build that no patch is made for."""
    link = Link(nodes=2)
    p, s = program(link), shelf(link)
    s.packages[0].base = b"else"
    start = link.t
    assert not p.update(p.pick(names(link)), s)
    assert link.t - start < 60, "it knows before it orders anything"
    assert not any("fw update" in x for x in link.said) and "no patch from the build it runs" in " ".join(log), log
    return link


def in_a_trial():
    link = Link()
    assert update(link)
    later(link, 2)
    assert link.image(0) == (V1191, 1)
    s = shelf(link)
    s.packages[0].version = "1.19.2"
    p = program(link)
    assert not p.update(p.pick(["Hill 0"]), s) and "still busy with the last update" in log[-1]
    return link


def once():
    """A command that gets no answer is not repeated."""
    link = Link()
    p = program(link)
    node = p.pick(["Hill 0"])[0]
    p.open(node)
    sent, send = [], link.send

    def silent(f):
        if f[0] == meshfw.CMD_SEND_TXT:
            sent.append(f[16:])
            link.out.append(bytes([6, 0]) + bytes(4) + struct.pack("<I", 4000))
            if b"reboot" in f:
                return
            link.out.pop()
        send(f)

    link.send = silent
    p.cmd(node, "reboot")
    assert sent.count(b"reboot") == 1 and "no answer came" in log[-1], sent
    return link


def newest():
    """Without a version: the newest release of the firmware that a node runs. If no patch leads there, the newest that one leads to."""
    link = Link()
    patch = link.bench.ask("package")[0]
    names = ("1.19.1-ota", "1.19.1-ztc.2-ota", "1.19.2-ztc.1-ota", "1.19.3-ota", "1.19.2-1-ota", "1.19.4-zephcore")
    asked = []

    def get(url):
        asked.append(url.split("/")[-1])
        if "api.github.com" in url:
            return json.dumps([{"tag_name": n, "draft": False, "prerelease": True} for n in names]).encode()
        out = io.BytesIO()
        with zipfile.ZipFile(out, "w") as z:
            if "packages-1.19.1.zip" in url:
                z.writestr("a.mfw", bytes.fromhex(patch))
        return out.getvalue()

    with tempfile.TemporaryDirectory() as cache:
        os.environ["XDG_CACHE_HOME"] = cache
        s = meshfw.Shelf(say=log.append)
        s._get = get
        assert s.versions("ZephtaCore") == ["1.19.2-ztc.1", "1.19.1-ztc.2"]
        assert s.versions("ZephCore") == ["1.19.3", "1.19.2-1", "1.19.1"]
        p = program(link)
        assert p.update(p.pick(["Hill 0"]), s)
        assert asked[1:] == ["packages-1.19.3.zip", "packages-1.19.2-1.zip", "packages-1.19.1.zip"], asked
        assert any("no patch leads straight from 1.19.0 to 1.19.3, so 1.19.1 first" in x for x in log)
        later(link, 30)
        log.clear()
        assert not p.update(p.pick(["Hill 0"]), s) and "to 1.19.3: this takes the cable" in log[-1], log
        assert not p.update(p.pick(["Hill 0"]), s, "1.19.2-ztc.1") and "It runs ZephCore, that is ZephtaCore" in log[-1], log
    return link


def a_newer_format():
    blob = bytes([58 + 8, 0xA3]) + bytes(100)
    try:
        meshfw.Package(blob)
        raise AssertionError("it cannot know this format")
    except ValueError as e:
        assert "newer meshfw.py" in str(e)


def versions():
    for text, rev in (("1.19.1", 0), ("1.19.1-2", 2), ("1.19.1-ztc.3", 130), ("1.19.1-ztc.3.1", 131), ("1.19.1-ztc.12.9", 229)):
        word = bytes([rev, 1, 19, 1])
        assert meshfw.version_text(word) == text and meshfw.version_word(text).to_bytes(4, "little") == word
        assert re.fullmatch(meshfw.VERSION, text)
    order = ["1.19.1-ztc.2", "1.19.1-ztc.2.1", "1.19.1-ztc.3", "1.19.1-ztc.10", "1.19.2-ztc.1"]
    assert sorted(reversed(order), key=meshfw.version_word) == order
    assert meshfw.version_text(bytes([0, 1, 19, 1])) == "1.19.1" and meshfw.version_text(bytes([2, 1, 19, 1])) == "1.19.1-2"
    order = ["1.9.0", "1.19.1", "1.19.1-2", "1.19.1-10", "1.19.2"]
    assert sorted(reversed(order), key=meshfw.version_word) == order
    a = meshfw.arguments().parse_args(["cmd", "Hill 0", "fw", "back", "-c", "COM5"])
    assert (a.text, a.companion) == (["fw", "back"], "COM5")
    a = meshfw.arguments().parse_args(["update", "HILL", "1.19.1-2"])
    assert a.repeater == ["HILL", "1.19.1-2"]


def other_messages():
    link = Link()
    link.message(bytes([16, 0, 0, 0]) + bytes([0x99]) * 6 + bytes([255, 0]) + bytes(4) + b"see you at 8")
    p = program(link)
    p.status(p.pick(["Hill 0"]))
    assert any("see you at 8" in x for x in log)
    return link


def framing():
    class Wire(meshfw.Framed):
        def __init__(self, data):
            super().__init__()
            self.data, self.t = data, 0.0

        def now(self):
            self.t += 0.1
            return self.t

        def _read(self, wait):
            x, self.data = self.data[:3], self.data[3:]
            return x

    w = Wire(b"boot text > here\r\n>\x02\x00ab>\x01\x00c")
    got = [w.receive(9), w.receive(9)]
    assert got == [b"ab", b"c"], got


TESTS = (direct, through_repeaters, short_hashes, four_at_once, stop_and_go_on, passwords, refusals, no_patch, in_a_trial, once, other_messages, newest, a_newer_format, versions, framing)

if __name__ == "__main__":
    bad = 0
    for t in TESTS:
        log.clear()
        try:
            link = t()
            if link:
                link.bench.close()
            print(f"ok    {t.__name__}")
        except (AssertionError, meshfw.Failure) as e:
            bad += 1
            print(f"FAIL  {t.__name__}: {type(e).__name__} {e}", *log[-15:], sep="\n      ")
    print(f"{len(TESTS)} tests, {bad} failed")
    sys.exit(bad != 0)

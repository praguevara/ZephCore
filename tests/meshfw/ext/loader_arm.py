#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""loader_arm.py meshfw-loader.bin: the loader of a P1 build as it goes into flash, on an emulated Cortex-M4 (needs unicorn).

Two images of a few pages, the new one waiting in the external flash. The loader has to swap them, count the trial starts, bring
the old one back, and leave the pins, the chip and the vector table as the application wants them. The C of the loader has its power
cuts in flash.c; this is about the binary: registers, stack, vectors, jump, timing."""

import random
import struct
import sys

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_MCLASS, UC_MODE_THUMB, Uc
from unicorn.arm_const import UC_ARM_REG_MSP, UC_ARM_REG_PC

BASE, SLOT_A, PAGE, CHIP_B = 0x27000, 0x2A000, 4096, 0x100000
SCK, CS, IO0, IO1, IO2, IO3 = 21, 25, 20, 24, 22, 23
FF = 0xFFFFFFFF


def crc(data):
    c = FF
    for (w,) in struct.iter_unpack("<I", data):
        c ^= w
        for _ in range(32):
            c = c >> 1 ^ (0xEDB88320 if c & 1 else 0)
    return c


def job(new, old, seq=1):
    h = [0x4A42435A, seq, len(new) // PAGE, len(old) // PAGE, crc(new), crc(old), 0]
    c = 0x5AFEB007
    for x in h:
        c = ((c << 7 | c >> 25) + (x ^ 0x9E3779B9) * 0x01000193) & FF
    return struct.pack("<8I", *h, c)


class Node:
    def __init__(self, loader):
        self.flash = bytearray(b"\xff" * 0x100000)
        self.chip = bytearray(random.randbytes(0x200000))
        self.flash[BASE : BASE + len(loader)] = loader
        self.asleep, self.busy, self.gpregret = True, 0, 0

    # ---- pins and chip ----
    def pins(self, level, dir_):
        was, clock = self.selected, self.level >> SCK & 1
        self.level, self.dir = level, dir_
        self.selected = bool(dir_ >> CS & 1) and not level >> CS & 1
        if not was and self.selected:
            assert not level >> SCK & 1
            self.bits, self.bytes, self.shift = 0, bytearray(), 0
        elif was and not self.selected:
            self.done()
        elif self.selected and not clock and level >> SCK & 1:
            assert level >> IO2 & 1 and level >> IO3 & 1
            self.shift = self.shift << 1 & 0xFF | level >> IO0 & 1
            self.bits += 1
            if self.bits % 8 == 0:
                self.bytes.append(self.shift)

    @property
    def address(self):
        return int.from_bytes(self.bytes[1:4], "big")

    def done(self):
        op = self.bytes[0] if self.bytes else 0
        if self.asleep and op != 0xAB:
            return
        if self.busy:
            assert op in (0x05, 0xAB, 0x9F)
            self.busy -= op == 0x9F  # time passes
        elif op == 0xAB:
            self.asleep = False
        elif op == 0xB9:
            self.asleep = True
        elif op == 0x06:
            self.may_write = True
        elif op == 0x20:
            assert self.may_write and self.address % PAGE == 0 and len(self.bytes) == 4
            self.chip[self.address : self.address + PAGE] = b"\xff" * PAGE
            self.may_write, self.busy = False, 9
        elif op == 0x02:
            data, at = self.bytes[4:], self.address
            assert self.may_write and at % 256 + len(data) <= 256 and self.bits % 8 == 0
            assert all(x == 0xFF for x in self.chip[at : at + len(data)])
            self.chip[at : at + len(data)] = data
            self.may_write, self.busy = False, 3
        else:
            assert op in (0x03, 0x05, 0x9F), hex(op)

    def out(self):
        if not self.selected or self.asleep or len(self.bytes) < 1 or self.bits < 9:
            return 1
        op, k = self.bytes[0], self.bits - 1
        if self.busy and op != 0x05:
            return 1
        if op == 0x03 and k >= 32:
            v = self.chip[self.address + (k - 32) // 8]
        elif op == 0x05:
            v = 1 if self.busy else 0
            if k % 8 == 7 and self.busy:
                self.busy -= 1
        elif op == 0x9F:
            v = (0x85, 0x60, 0x15)[min(k // 8 - 1, 2)]
        else:
            return 1
        return v >> 7 - k % 8 & 1

    # ---- a start ----
    def start(self):
        """Address that the loader jumps to, or None if it asks the bootloader for help"""
        self.level = self.dir = self.nvmc = self.timer = self.bits = 0
        self.selected = self.may_write = False
        self.bytes, self.pin_cnf, self.vtor, self.acl = bytearray(), {}, None, {}
        self.clocks = 0
        uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.mem_map(0x20000000, 0x40000)
        # Code runs from ordinary memory: what is behind functions cannot be executed.
        uc.mem_map(BASE, PAGE)
        uc.mem_write(BASE, bytes(self.flash[BASE : BASE + PAGE]))
        rest = BASE + PAGE
        read = lambda u, a, n, d: int.from_bytes(self.flash[rest + a : rest + a + n], "little")  # noqa: E731
        uc.mmio_map(rest, 0x100000 - rest, read, None, lambda u, a, n, v, d: self.write(rest + a, n, v), None)
        uc.mmio_map(0x40000000, 0x20000, self.apb_read, None, self.apb_write, None)
        uc.mmio_map(0x50000000, 0x1000, self.gpio_read, None, self.gpio_write, None)
        uc.mmio_map(0xE000E000, 0x1000, lambda *a: 0, None, self.scs_write, None)
        sp, pc = struct.unpack_from("<2I", self.flash, BASE)
        uc.reg_write(UC_ARM_REG_MSP, sp)
        self.result, self.end = None, False
        self.low = sp

        def step(u, a, size, _):
            self.clocks += 1
            self.low = min(self.low, u.reg_read(UC_ARM_REG_MSP)) if self.clocks % 64 == 0 else self.low
            if not BASE <= a < BASE + PAGE:
                self.result = (a, u.reg_read(UC_ARM_REG_MSP))
                u.emu_stop()

        uc.hook_add(UC_HOOK_CODE, step)
        self.uc = uc
        try:
            uc.emu_start(pc, 0xFFFFFFFE)
        except Exception as e:  # the jump lands in memory that cannot be executed
            a = uc.reg_read(UC_ARM_REG_PC)
            if self.end:
                return None
            if self.result is None and SLOT_A <= a < 0xCD000:
                self.result = (a, uc.reg_read(UC_ARM_REG_MSP))
            if self.result is None:
                raise AssertionError(f"stopped at {a:#x}: {e}") from None
        return None if self.end else self.result

    def write(self, a, n, v):
        assert self.nvmc == 1 and n == 4 and 0x28000 <= a < 0xCD000, hex(a)
        old = struct.unpack_from("<I", self.flash, a)[0]
        struct.pack_into("<I", self.flash, a, old & v)

    def apb_read(self, uc, a, n, _):
        if a == 0x1E400:
            return 1
        if a == 0x8540:
            self.timer += 100000
            return self.timer
        assert 0x1E800 <= a < 0x1E880, hex(a)
        return self.acl.get(a, 0)

    def apb_write(self, uc, a, n, v, _):
        if a == 0x1E504:
            self.nvmc = v
        elif a == 0x1E508:
            assert self.nvmc == 2 and v % PAGE == 0 and 0x28000 <= v < 0xCD000
            self.flash[v : v + PAGE] = b"\xff" * PAGE
        elif a == 0x51C:
            self.gpregret = v
        elif 0x1E800 <= a < 0x1E880:
            self.acl[a] = v
        elif a == 0x800C:
            self.timer = 0

    def gpio_read(self, uc, a, n, _):
        if a == 0x510:
            return self.out() << IO1
        assert a == 0x514, hex(a)
        return self.dir

    def gpio_write(self, uc, a, n, v, _):
        if a == 0x508:
            self.pins(self.level | v, self.dir)
        elif a == 0x50C:
            self.pins(self.level & ~v, self.dir)
        else:
            assert 0x700 <= a < 0x780, hex(a)
            p = (a - 0x700) // 4
            self.pin_cnf[p] = v
            self.pins(self.level, self.dir | 1 << p if v & 1 else self.dir & ~(1 << p))

    def scs_write(self, uc, a, n, v, _):
        if a == 0xD08:
            self.vtor = v
        elif a == 0xD0C:
            self.end = True
            uc.emu_stop()


def image(pages, seed):
    r = random.Random(seed)
    return struct.pack("<2I", 0x20030000 + 8 * seed, SLOT_A + 0x101 + 2 * seed) + r.randbytes(pages * PAGE - 8)


def main():
    loader = open(sys.argv[1], "rb").read()
    node = Node(loader)
    old, new = image(2, 1), image(3, 2)

    def boots(img):
        r = node.start()
        assert r == (SLOT_A + 0x100 + 2 * (1 if img is old else 2), struct.unpack_from("<I", img)[0]), r
        assert node.vtor == SLOT_A and node.flash[SLOT_A : SLOT_A + len(img)] == img
        assert not node.dir and node.acl.get(0x1E800) == BASE, "pins or write protection"
        return node.clocks

    node.flash[SLOT_A : SLOT_A + len(old)] = old
    boots(old)
    assert not node.pin_cnf, "nothing to do: it should leave the pins alone"
    node.chip[CHIP_B + PAGE : CHIP_B + PAGE + len(new)] = new
    node.flash[BASE + PAGE : BASE + PAGE + 32] = job(new, old)
    node.asleep, node.busy = False, 5  # and the chip is still at work when the loader starts
    clocks = boots(new)
    assert node.asleep and node.pin_cnf[CS] == 0xE and all(node.pin_cnf[p] == 2 for p in (SCK, IO0, IO1, IO2, IO3))
    assert node.chip[CHIP_B : CHIP_B + len(old)] == old, "the old image should be in the chip"
    print(f"swap of {len(new) // PAGE} pages: {clocks / 1e6:.1f} million instructions, stack {0x20040000 - node.low} bytes")
    boots(new)
    boots(new)
    boots(old)  # three starts without a confirmation
    boots(old)
    node.flash[SLOT_A : SLOT_A + 8] = bytes(8)
    assert node.start() is None and node.gpregret == 0xA8, "nothing to boot: Bluetooth update"
    print("PASS loader on an emulated nRF52840")


main()

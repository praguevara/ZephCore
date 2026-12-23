#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""mdz: relocation-aware patches for Cortex-M firmware images (encoder). The decoder is lib/meshfw/mdz.c;
both keep the same model, step by step, so a change here needs the same change there."""

import argparse
import bisect
import collections
import math
import struct
import subprocess
import tempfile
import bsdiff4.core
from classes import LO, HI

NK = len(set(LO))


# ---------------------------------------------------------------- Thumb helpers
def branch_offset(h1, h2):
    s = h1 >> 10 & 1
    i1 = 1 ^ (h2 >> 13 & 1) ^ s
    i2 = 1 ^ (h2 >> 11 & 1) ^ s
    v = s << 24 | i1 << 23 | i2 << 22 | (h1 & 0x3FF) << 12 | (h2 & 0x7FF) << 1
    return v - (1 << 25) if s else v


def branch_code(h1, h2, v):
    v &= 0x1FFFFFF
    s = v >> 24 & 1
    i1 = v >> 23 & 1
    i2 = v >> 22 & 1
    return 0xF000 | s << 10 | (v >> 12 & 0x3FF), (h2 & 0xD000) | (1 ^ i1 ^ s) << 13 | (1 ^ i2 ^ s) << 11 | (
        v >> 1 & 0x7FF
    )


def signed16(v):
    return v - 65536 if v > 32767 else v


def is_wide(h):
    return h >> 11 >= 29


def is_branch(h1, h2):
    return h1 >> 11 == 30 and h2 >> 14 & 2 and h2 >> 12 & 1  # BL, B.W (T4)


# ---------------------------------------------------------------- context layout (mirrored in mdz.c)
# C_x: first context of value x in Model.probs. NUM contexts code an unsigned number, SNUM a signed one.
# Common short names: h, h2 the two halfwords of an instruction; o, n, l offset in the old image, in the new one, length.
NUM = 96
SNUM = 98
_n = 0


def _alloc(k):
    global _n
    r = _n
    _n += k
    return r


C_MCNT = _alloc(NUM)
C_MADR = _alloc(NUM)
C_MDEL = _alloc(SNUM)
C_INS = _alloc(NUM)
C_LEN = _alloc(NUM)
C_OFF = _alloc(SNUM)
C_FLAG = _alloc(13 * 4 * 2 * 4)
C_FDAT = _alloc(4)
C_BYT = _alloc(1)
C_VKEY = _alloc(13 * 4)
C_VHIT = _alloc(13)
C_V4 = _alloc(3)
C_VRANK = _alloc(NUM)
C_VAL = _alloc(SNUM)
C_TOK = _alloc(2 * 4 * 2)
C_SRC = _alloc(2)
C_MLEN = _alloc(2 * NUM)
C_MOLD = _alloc(2 * SNUM)
C_MNEW = _alloc(2 * NUM)
C_CTYP = _alloc(1)
C_COLD = _alloc(SNUM)
C_CREL = _alloc(SNUM)
NCTX = _n
L_BVAL = 0
L_DAT = 256
L_LO = 256 + 2 * 256
L_HI = L_LO + NK * 256
NLIT = L_HI + NK * 256
RATE = [1, 2, 3, 3, 4]
PMIN = 32
KB = 9
NMTF = 32
WARM = 1024


def updated(p, b, sh):
    p = p + ((65535 - p) >> sh) if b else p - (p >> sh)
    return min(max(p, PMIN), 65535 - PMIN)


def field_hash(c, h, h2):
    """hash of the instruction field that a layout or struct change would alter"""
    if c == 12:
        v = 0
    elif c == 1:
        v = h & 0xFFC0
    elif c == 7:
        v = (h & 0xF0) << 8 | (h2 & 0xFFF)
    elif c in (2, 3, 4):
        v = h & 0xF8FF
    elif c == 5:
        v = h & 0xFFC0
    elif c == 8:
        v = (h & 0x5F0) << 8 | (h2 & 0x70FF)
    elif c == 6:
        v = h & 0xFF00
    elif c == 9:
        v = h2 & 0xD000
    else:
        v = h & 0xFFF0
    return ((v * 0x9E3779B1 + c * 0x7F4A7C15) & 0xFFFFFFFF) >> (32 - KB)


def opcode_class(h, h2):
    t = h >> 12
    if 6 <= t <= 8:
        return 1
    if t == 9:
        return 2
    if h >> 11 == 9:
        return 3
    if h >> 13 == 1:
        return 4
    if h >> 11 == 3:
        return 5
    if t == 13 or h >> 11 == 28:
        return 6
    if is_wide(h):
        if h >> 10 == 0x3E:
            return 7
        if h >> 11 == 30:
            return 9 if h2 >> 15 else 8
        return 10
    return 11


class Model:
    def __init__(self):
        self.probs = [32768] * NCTX
        self.lits = [32768] * NLIT
        self.tag = "hdr"
        self.bits = collections.Counter()

    def bit(self, c, b):
        """context probability: 13 bits + 3-bit age (fast start, then shift 4)"""
        v = self.probs[c]
        n = v & 7
        p = max(v & 0xFFF8, PMIN)
        self.emit(p, b)
        self.probs[c] = updated(p, b, RATE[n]) & 0xFFF8 | min(n + 1, 4)

    def lbit(self, c, b):
        p = self.lits[c]
        self.emit(p, b)
        self.lits[c] = updated(p, b, 4)

    def tree(self, c, v):
        k = 1
        for i in range(7, -1, -1):
            b = v >> i & 1
            self.lbit(c + k, b)
            k = k * 2 + b

    def num(self, c, v):
        v += 1
        n = v.bit_length() - 1
        assert n < 24
        for i in range(n):
            self.bit(c + i, 1)
        self.bit(c + n, 0)
        k = 1
        for i in range(n - 1, -1, -1):
            b = v >> i & 1
            if n - 1 - i < 2:
                self.bit(c + 24 + 3 * n + k - 1, b)
                k = k * 2 + b
            else:
                self.emit(32768, b)

    def snum(self, c, v):
        self.bit(c + 96, int(v != 0))
        if v:
            self.bit(c + 97, int(v < 0))
            self.num(c, abs(v) - 1)

    def prime(self, a, t0, t1):
        l = self.lits

        def tr(c, v):
            k = 1
            for i in range(7, -1, -1):
                b = v >> i & 1
                l[c + k] = updated(l[c + k], b, 5)
                k = k * 2 + b

        ph = 0
        for i in range(t0, t1 - 1, 2):
            tr(L_HI + HI[ph] * 256, a[i + 1])
            tr(L_LO + LO[a[i + 1]] * 256, a[i])
            ph = a[i + 1]

    # prices from current state, in bits
    def pb(self, c, b):
        p = max(self.probs[c] & 0xFFF8, PMIN)
        return -math.log2((p if b else 65536 - p) / 65536)

    def ptree(self, c, v):
        k = 1
        r = 0.0
        for i in range(7, -1, -1):
            b = v >> i & 1
            p = self.lits[c + k]
            r -= math.log2((p if b else 65536 - p) / 65536)
            k = k * 2 + b
        return r

    def pnum(self, c, v):
        v += 1
        n = v.bit_length() - 1
        r = sum(self.pb(c + i, 1) for i in range(n)) + self.pb(c + n, 0) + max(n - 2, 0)
        k = 1
        for i in range(n - 1, max(n - 3, -1), -1):
            b = v >> i & 1
            r += self.pb(c + 24 + 3 * n + k - 1, b)
            k = k * 2 + b
        return r

    def psnum(self, c, v):
        return (
            self.pb(c + 96, 0)
            if v == 0
            else self.pb(c + 96, 1) + self.pb(c + 97, int(v < 0)) + self.pnum(c, abs(v) - 1)
        )


class Cost(Model):
    def emit(self, p, b):
        self.bits[self.tag] -= math.log2((p if b else 65536 - p) / 65536)

    def finish(self):
        return None


class RangeCoder(Cost):
    """carry-propagating binary range coder (LZMA style, 16-bit probabilities)"""

    def __init__(self):
        super().__init__()
        self.low = 0
        self.range = 0xFFFFFFFF
        self.cache = None
        self.pending = 0
        self.out = bytearray()

    def emit(self, p, b):
        super().emit(p, b)
        bd = self.range * p >> 16
        if b:
            self.range = bd
        else:
            self.low += bd
            self.range -= bd
        while self.range < 1 << 24:
            self.range = self.range << 8 & 0xFFFFFFFF
            self.shift()

    def shift(self):
        if self.low < 0xFF000000 or self.low >> 32:
            if self.cache is not None:
                self.out.append(self.cache + (self.low >> 32) & 255)
            self.out += bytes([255 + (self.low >> 32) & 255]) * self.pending
            self.pending = 0
            self.cache = self.low >> 24 & 255
        else:
            self.pending += 1
        self.low = (self.low & 0xFFFFFF) << 8

    def finish(self):
        # any value in [low, low+rng) decodes; take the one with most trailing zero bytes, the decoder pads with zeros
        for k in (24, 16, 8, 0):
            v = (self.low + (1 << k) - 1) >> k << k
            if v < self.low + self.range:
                self.low = v
                break
        for _ in range(5):
            self.shift()
        while self.out and self.out[-1] == 0:
            self.out.pop()
        return bytes(self.out)


# ---------------------------------------------------------------- analysis
def data_context(b, i):
    return 256 if i and b[i - 1] >> 6 == 1 else 0


class Image:
    """An image and its layout: code from text_start to text_end, linked at base; RAM at ram"""

    def __init__(self, b, t0, t1, base, ram, ramlen):
        self.data = b
        self.text_start = t0
        self.text_end = t1 & ~1
        self.base = base
        self.ram = ram
        self.ram_len = ramlen


def match_blocks(a, b):
    """bsdiff's approximate matcher: [(old,new,len)]"""
    c, _, _ = bsdiff4.core.diff(a, b)

    def signed(v):
        return -(v & (1 << 63) - 1) if v >> 63 else v

    r = []
    o = n = 0
    for t in struct.iter_unpack("<QQQ", c):
        x, y, z = map(signed, t)
        if x:
            r.append((o, n, x))
        n += x + y
        o += x + z
    return r


def address_votes(so, sn, bl):
    """(old target, delta) pairs seen by lining up the address sites of matched code"""
    K = [x[0] for x in so]
    r = collections.Counter()
    for o, n, l in bl:
        for i, k, v in so[bisect.bisect_left(K, o) : bisect.bisect_right(K, o + l - 4)]:
            w = sn.get(i - o + n)
            if w and w[0] == k:
                r[(v, w[1] - v)] += 1
    return r


def fit_map(vt, seg, miss=2.6):
    """piecewise-constant old->new map minimising seg*segments + miss*mispredicted sites (Viterbi)"""
    T = collections.defaultdict(dict)
    for (t, d), c in vt.items():
        T[t][d] = c
    cur = {0: (0.0, None)}
    for t in sorted(T):
        tot = sum(T[t].values())
        lo = min(c for c, _ in cur.values())
        g = min((d for d in cur if cur[d][0] == lo), key=lambda d: (abs(d), d))
        nx = {}
        for d in sorted(set(cur) | set(T[t])):
            c = cur.get(d, (math.inf, None))
            if c[0] > lo + seg:
                c = (lo + seg, (t, d, cur[g][1]))
            nx[d] = (c[0] + (tot - T[t].get(d, 0)) * miss, c[1])
        m = min(c for c, _ in nx.values())
        cur = {d: v for d, v in nx.items() if v[0] <= m + seg + 1e-9}
    l = min(cur.items(), key=lambda x: (x[1][0], x[0]))[1][1]
    r = []
    while l:
        r.append(l[:2])
        l = l[2]
    return r[::-1]


def with_resolved_addresses(b, ss, segs):
    """replace every address site by a hash of its (mapped) target, so that moved code compares equal"""
    o = bytearray(b)
    k = [x for x, _ in segs]
    for i, _, v in ss:
        j = bisect.bisect_right(k, v) - 1
        v += segs[j][1] if j >= 0 else 0
        o[i : i + 4] = struct.pack("<I", v * 2654435761 & 0xFFFFFFFF)
    return bytes(o)


class Codec:
    def __init__(self, old, new, maxmap=512):
        self.old_img = old
        self.new_img = new
        self.old = old.data
        self.new = new.data
        self.span = max(len(self.old), len(self.new))
        self.maxmap = maxmap

    def isptr(self, v):
        return (
            self.old_img.base <= v < self.old_img.base + self.span
            or self.old_img.ram <= v < self.old_img.ram + self.old_img.ram_len
        )

    def units(self, im, o, l):
        """instruction-synchronous walk of im.b[o:o+l] -> (off,width,kind,target). kind: 0 plain, 1 branch, 2 pointer, 3 bytes"""
        b = im.data
        end = o + l
        while o < end:
            if o < im.text_start or o >= im.text_end:
                w = min(4 - (o & 3), end - o)
                if w == 4:
                    v = struct.unpack_from("<I", b, o)[0]
                    if self.isptr(v):
                        yield o, 4, 2, v
                        o += 4
                        continue
                yield o, w, 3, None
                o += w
                continue
            lim = min(end, im.text_end)
            if o & 1 or o + 2 > lim:
                yield o, 1, 3, None
                o += 1
                continue
            marks = set()
            i = max(im.text_start, o - WARM)
            while i + 2 <= lim:
                if not i & 3 and i in marks:
                    if i < o and i + 4 <= o:
                        i += 4
                        continue
                    if i >= o and i + 4 <= lim:
                        v = struct.unpack_from("<I", b, i)[0]
                        yield i, 4, (2 if self.isptr(v) else 0), v
                        i += 4
                        continue
                h = b[i] | b[i + 1] << 8
                w = 2
                k = 0
                t = None
                if h >> 11 == 9:
                    marks.add((i + 4 & ~3) + (h & 255) * 4)
                elif is_wide(h) and i + 4 <= im.text_end:
                    h2 = b[i + 2] | b[i + 3] << 8
                    if h == 0xF8DF and h2 & 0xFFF <= 1020 and not h2 & 3:
                        marks.add((i + 4 & ~3) + (h2 & 0xFFF))
                    if i < o:
                        w = min(4, o - i)
                    elif i + 4 <= lim:
                        w = 4
                        if is_branch(h, h2):
                            k = 1
                            t = im.base + i + 4 + branch_offset(h, h2)
                if i >= o:
                    yield i, w, k, t
                i += w
            o = i

    def allsites(self, im):
        return {o: (k, t) for o, w, k, t in self.units(im, 0, len(im.data)) if k in (1, 2)}

    def prep(self, iters=3):
        """choose copy blocks and address map: match, vote, fit the map, resolve addresses through it, match again"""
        so = self.allsites(self.old_img)
        sn = self.allsites(self.new_img)
        lo = sorted((o, k, t) for o, (k, t) in so.items())
        ln = [(o, k, t) for o, (k, t) in sn.items()]
        bl = match_blocks(self.old, self.new)
        segs = []
        for it in range(iters):
            cost = 3.5
            while True:
                segs = [(x & ~1, d) for x, d in fit_map(address_votes(lo, sn, bl), cost)]
                if len(segs) <= self.maxmap:
                    break
                cost *= 1.5
            if it < iters - 1:
                bl = match_blocks(
                    with_resolved_addresses(self.old, lo, segs), with_resolved_addresses(self.new, ln, [])
                )
        # an address below a region's first segment does not move, so regions are independent
        self.flash_map = [
            (x - self.old_img.base, d) for x, d in segs if self.old_img.base <= x < self.old_img.ram
        ]
        self.ram_map = [(x - self.old_img.ram, d) for x, d in segs if x >= self.old_img.ram]
        self.blocks = self.clean(bl)

    def clean(self, bl):
        r = []
        for o, n, l in bl:
            if n & 1 and o & 1 and l and n < self.new_img.text_end:
                o += 1
                n += 1
                l -= 1
            if (n + l) & 1 and n + l < self.new_img.text_end:
                l -= 1
            if n < self.new_img.text_end and (o ^ n) & 1:
                continue
            if l > 0:
                r.append((o, n, l))
        return r

    def map(self, v):
        if self.old_img.ram <= v < self.old_img.ram + self.old_img.ram_len:
            t, b = self.ram_map, self.old_img.ram
        else:
            t, b = self.flash_map, self.old_img.base
        i = bisect.bisect_right(t, (v - b, 1 << 40)) - 1
        return v + (t[i][1] if i >= 0 else 0)

    def predict(self, o, n, l):
        """[(newoff,width,kind,bytes)]"""
        for i, w, k, t in self.units(self.old_img, o, l):
            q = i - o + n
            x = self.old[i : i + w]
            if k == 2:
                x = struct.pack("<I", self.map(t) & 0xFFFFFFFF)
            elif k == 1:
                x = struct.pack(
                    "<HH", *branch_code(0, x[2] | x[3] << 8, self.map(t) - (self.new_img.base + q + 4))
                )
            yield q, w, k, x

    # -------------------------------------------------------- LZ for inserted bytes
    def index(self):
        self.old4 = collections.defaultdict(list)
        self.old3 = collections.defaultdict(list)
        a = self.old
        for i in range(self.old_img.text_start, self.old_img.text_end - 3, 2):
            self.old4[a[i : i + 4]].append(i)
        for i in range(self.old_img.text_end, len(a) - 2):
            self.old3[a[i : i + 3]].append(i)
        self.bl_at = [
            i
            for i in range(self.old_img.text_start, self.old_img.text_end - 3, 2)
            if a[i + 1] >> 3 == 30 and a[i + 3] >> 4 & 13 == 13
        ]  # BL-looking halfword pairs
        self.bl_target = [
            self.old_img.base + i + 4 + branch_offset(a[i] | a[i + 1] << 8, a[i + 2] | a[i + 3] << 8)
            for i in self.bl_at
        ]
        self.bl_by_target = collections.defaultdict(list)
        for k, t in enumerate(self.bl_target):
            self.bl_by_target[self.map(t)].append(k)
        self.new4 = collections.defaultdict(list)
        self.new3 = collections.defaultdict(list)
        self.indexed = 0

    def feed(self, to):
        b = self.new
        for i in range(self.indexed, to):
            if i + 4 <= len(b) and not i & 1:
                self.new4[b[i : i + 4]].append(i)
            if i + 3 <= len(b):
                self.new3[b[i : i + 3]].append(i)
        self.indexed = max(self.indexed, to)

    def cands(self, i, e, ref, halfwords):
        b = self.new
        a = self.old
        u = 2 if halfwords else 1
        res = {}

        def add(src, js):
            for j in js:
                x = a if src else b
                l = 0
                while (
                    i + l + u <= e
                    and j + l + u <= (len(a) if src else len(b))
                    and x[j + l : j + l + u] == b[i + l : i + l + u]
                ):
                    l += u
                res.setdefault((src, j), l)

        if halfwords:
            k = b[i : i + 4]
            c = self.old4.get(k, ())
            z = bisect.bisect_left(c, ref)
            add(1, c[max(0, z - 60) : z + 60])
            add(0, self.new4.get(k, ())[-60:])
            if not ref & 1 and 0 <= ref < len(a) and a[ref : ref + 4] == k:
                add(1, [ref])
        else:
            k = b[i : i + 3]
            c = self.old3.get(k, ())
            z = bisect.bisect_left(c, ref)
            add(1, c[max(0, z - 60) : z + 60])
            add(0, self.new3.get(k, ())[-60:])
        return res

    def callcost(self, m, i, ref):
        """best coding of the BL at new offset i, or None"""
        h1 = self.new[i] | self.new[i + 1] << 8
        h2 = self.new[i + 2] | self.new[i + 3] << 8
        if not (h1 >> 11 == 30 and h2 >> 12 & 13 == 13):
            return None
        t = self.new_img.base + i + 4 + branch_offset(h1, h2)
        best = (
            m.pb(C_CTYP, 0) + m.psnum(C_CREL, (t - self.new_img.base - i) >> 1),
            0,
            (t - self.new_img.base - i) >> 1,
        )
        z = bisect.bisect_left(self.bl_at, ref)
        ks = self.bl_by_target.get(t, ())
        if ks:
            q = bisect.bisect_left(ks, z)
            for k in ks[max(0, q - 1) : q + 1]:
                c = m.pb(C_CTYP, 1) + m.psnum(C_COLD, k - z)
                if c < best[0]:
                    best = (c, 1, k - z)
        return best

    def insert(self, m, st, e):
        """DP parse of new[st:e], then emit"""
        m.tag = "ctl"
        m.num(C_INS, e - st)
        if e == st:
            return
        self.feed(st)
        self.ref = self.old_pos
        self.last_kind = 0
        for i, op in self.cheapest(m, st, e):
            self.emit_op(m, i, e, op)
        self.feed(e)

    def cheapest(self, m, st, e):
        """[(offset, operation)] with the fewest bits for new[st:e], at the prices of this moment"""
        b = self.new
        best = {  # offset -> cost, way back, expected place in the old image, kind of the last operation
            st: (0.0, None, self.old_pos, 0)
        }
        for i in range(st, e):
            if i not in best:
                continue
            c0, _, ref, pk = best[i]
            halfwords = i >= self.new_img.text_start and i + 2 <= min(e, self.new_img.text_end) and not i & 1
            u = 2 if halfwords else 1
            r = 0 if halfwords else 1
            tk = C_TOK + (pk * 2 + r) * 2

            def rel(j, c, ref2, k, op, i=i):
                if j not in best or c < best[j][0] - 1e-9:
                    best[j] = (c, (i, op), ref2, k)

            if halfwords:
                ph = b[i - 1]
                lc = (
                    m.pb(tk, 0)
                    + m.pb(tk + 1, 0)
                    + m.ptree(L_HI + HI[ph] * 256, b[i + 1])
                    + m.ptree(L_LO + LO[b[i + 1]] * 256, b[i])
                )
                if i + 4 <= min(e, self.new_img.text_end):
                    k = self.callcost(m, i, ref)
                    if k:
                        rel(i + 4, c0 + m.pb(tk, 0) + m.pb(tk + 1, 1) + k[0], ref + 4, 2, ("c", k[1], k[2]))
            else:
                lc = m.pb(tk, 0) + m.ptree(L_DAT + data_context(b, i), b[i])
            rel(i + u, c0 + lc, ref + u, 0, ("l",))
            self.feed(i)
            mn = 2 if halfwords else 3
            for (src, j), l in self.cands(i, e, ref, halfwords).items():
                l //= u
                if l < mn:
                    continue
                if src:
                    d = j - (ref & ~1 if halfwords else ref)
                    oc = m.pb(C_SRC + r, 1) + m.psnum(C_MOLD + r * SNUM, d // u)
                else:
                    d = i - j
                    if halfwords and d & 1:
                        continue
                    oc = m.pb(C_SRC + r, 0) + m.pnum(C_MNEW + r * NUM, d // u - 1)
                for q in range(mn, l + 1) if l < 24 else [l]:
                    rel(
                        i + q * u,
                        c0 + m.pb(tk, 1) + oc + m.pnum(C_MLEN + r * NUM, q - mn),
                        (j + q * u if src else ref + q * u),
                        1,
                        ("m", src, d // u, q),
                    )
        path = []
        i = e
        while i != st:
            _, (p, op), _, _ = best[i]
            path.append((p, op))
            i = p
        return path[::-1]

    def emit_op(self, m, i, e, op):
        b = self.new
        ref, pk = self.ref, self.last_kind
        halfwords = i >= self.new_img.text_start and i + 2 <= min(e, self.new_img.text_end) and not i & 1
        u = 2 if halfwords else 1
        r = 0 if halfwords else 1
        tk = C_TOK + (pk * 2 + r) * 2
        m.tag = "tok"
        m.bit(tk, int(op[0] == "m"))
        if op[0] == "m":
            _, src, d, q = op
            m.tag = "match"
            m.bit(C_SRC + r, src)
            if src:
                m.snum(C_MOLD + r * SNUM, d)
                ref = (ref & ~1 if halfwords else ref) + d * u
            else:
                m.num(C_MNEW + r * NUM, d - 1)
            m.num(C_MLEN + r * NUM, q - (2 if halfwords else 3))
            ref += q * u
            pk = 1
        elif op[0] == "c":
            m.bit(tk + 1, 1)
            m.tag = "call"
            m.bit(C_CTYP, op[1])
            m.snum(C_COLD if op[1] else C_CREL, op[2])
            ref += 4
            pk = 2
        else:
            if halfwords:
                m.bit(tk + 1, 0)
                m.tag = "lit"
                m.tree(L_HI + HI[b[i - 1]] * 256, b[i + 1])
                m.tree(L_LO + LO[b[i + 1]] * 256, b[i])
            else:
                m.tag = "litd"
                m.tree(L_DAT + data_context(b, i), b[i])
            ref += u
            pk = 0
        self.ref, self.last_kind = ref, pk

    # -------------------------------------------------------- copy with residuals
    def copy(self, m, o, n, l):
        m.tag = "ctl"
        m.num(C_LEN, l - 1)
        m.snum(C_OFF, o - self.old_pos)
        b = self.new
        for q, w, k, x in self.predict(o, n, l):
            y = b[q : q + w]
            ch = int(x != y)
            m.tag = "flag"
            if k == 3:
                m.bit(C_FDAT + (self.history & 3), ch)
                self.history = self.history * 2 + ch
                m.tag = "val"
                if ch:
                    for j in range(w):
                        if w > 1:
                            m.bit(C_BYT, int(x[j] != y[j]))
                        if x[j] != y[j]:
                            m.tree(L_BVAL, y[j] - x[j] & 255)
                continue
            h = x[0] | x[1] << 8
            h2 = x[2] | x[3] << 8 if w == 4 else 0
            c = 12 if k == 2 or (w == 4 and not is_wide(h)) else opcode_class(h, h2)
            d = q - self.last
            near = 0 if d < 32 else 1 if d < 128 else 2 if d < 1024 else 3
            K = field_hash(c, h, h2)
            kh = self.key_heat[K]
            m.bit(C_FLAG + ((c * 4 + kh) * 2 + (self.history & 1)) * 4 + near, ch)
            self.history = self.history * 2 + ch
            self.key_heat[K] = (3 if kh > 1 else 2) if ch else (2 if kh == 3 else 1)
            if not ch:
                continue
            m.tag = "val"
            self.last = q
            v1 = (y[0] | y[1] << 8) - h & 0xFFFF
            v2 = (y[2] | y[3] << 8) - h2 & 0xFFFF if w == 4 else 0
            dv = v2 << 16 | v1
            kd = self.key_delta[K]
            self.key_delta[K] = dv
            if kd:
                m.bit(C_VKEY + c * 4 + kh, int(kd == dv))
            if kd == dv:
                if dv in self.recent:
                    self.recent.remove(dv)
            else:
                hit = dv in self.recent
                m.bit(C_VHIT + c, int(hit))
                if hit:
                    r = self.recent.index(dv)
                    m.num(C_VRANK, r)
                    self.recent.pop(r)
                else:
                    if w == 4:
                        m.bit(C_V4, int(v1 != 0))
                    if v1:
                        m.snum(C_VAL, signed16(v1))
                    if w == 4 and v1:
                        m.bit(C_V4 + 1, int(v2 != 0))
                    if v2:
                        m.snum(C_VAL, signed16(v2))
            self.recent.insert(0, dv)
            del self.recent[NMTF:]

    def header(self):
        def vi(v):
            r = b""
            while v > 127:
                r += bytes([v & 127 | 128])
                v >>= 7
            return r + bytes([v])

        o, n = self.old_img, self.new_img
        return b"MZ\x01" + b"".join(
            map(
                vi,
                (
                    len(self.old),
                    len(self.new),
                    o.text_start,
                    o.text_end >> 1,
                    n.text_end >> 1,
                    o.base >> 8,
                    o.ram >> 20,
                    o.ram_len >> 10,
                ),
            )
        )

    def run(self, m):
        self.old_pos = pn = 0
        self.history = 0
        self.last = -9999
        self.recent = []
        self.key_heat = [0] * (1 << KB)
        self.key_delta = [0] * (1 << KB)
        self.index()
        m.prime(self.old, self.old_img.text_start, self.old_img.text_end)
        m.tag = "map"
        for t in (self.flash_map, self.ram_map):
            m.num(C_MCNT, len(t))
            q = pd = 0
            for x, d in t:
                m.num(C_MADR, x - q >> 1)
                m.snum(C_MDEL, d - pd)
                q = x
                pd = d
        for o, n, l in self.blocks:
            self.insert(m, pn, n)
            self.copy(m, o, n, l)
            self.old_pos = o + l
            pn = n + l
        if pn < len(self.new):
            self.insert(m, pn, len(self.new))
        return m.finish()

    def encode(self):
        m = RangeCoder()
        r = self.run(m)
        return self.header() + r, m


def load(path, ram=0x20000000, ram_len=0x40000):
    """image and layout from an ELF, or from .bin/.uf2/.hex with the end of text found through .ARM.exidx"""
    d = open(path, "rb").read()
    g = {}
    if d[:4] == b"\x7fELF":
        from elftools.elf.elffile import ELFFile
        import io

        e = ELFFile(io.BytesIO(d))
        t = e.get_section_by_name("text")
        for q in e.iter_sections():  # what objcopy would write: sections at their load address, gaps 0xff
            if q["sh_flags"] & 2 and q["sh_type"] != "SHT_NOBITS" and q["sh_size"]:
                for p in e.iter_segments():
                    if (
                        p["p_type"] == "PT_LOAD"
                        and p["p_offset"] <= q["sh_offset"] < p["p_offset"] + p["p_filesz"]
                    ):
                        g[p["p_paddr"] + q["sh_offset"] - p["p_offset"]] = q.data()
                        break
        base = min(g)
        t0, t1 = t["sh_addr"] - base, t["sh_addr"] + t["sh_size"] - base
    elif path.endswith(".uf2"):
        for i in range(0, len(d), 512):
            w = struct.unpack_from("<8I", d, i)
            if not w[2] & 1:
                g[w[3]] = d[i + 32 : i + 32 + w[4]]
        t1 = None
    elif path.endswith(".hex"):
        up = 0
        t1 = None
        for l in d.decode().split():
            r = bytes.fromhex(l[1:])
            n, a, ty = r[0], r[1] << 8 | r[2], r[3]
            if ty == 4:
                up = int.from_bytes(r[4:6], "big") << 16
            elif ty == 2:
                up = int.from_bytes(r[4:6], "big") << 4
            elif ty == 0:
                g[up + a] = r[4 : 4 + n]
    else:
        raise SystemExit("need .elf, .uf2 or .hex: " + path)
    base = min(g)
    o = bytearray(b"\xff" * (max(a + len(x) for a, x in g.items()) - base))
    for a, x in g.items():
        o[a - base : a - base + len(x)] = x
    if t1 is None:
        t0 = 0
        while t0 < 0x400 and not any(
            struct.unpack_from("<I", o, t0 + 4 * j)[0] - base - 1 not in range(len(o)) for j in range(4)
        ):
            t0 += 16
        t0 = 0x100 if t0 <= 0x100 else t0
        c = [
            i
            for i in range(t0, len(o) - 8, 4)
            if struct.unpack_from("<I", o, i + 4)[0] == 1
            and base + t0 <= (struct.unpack_from("<I", o, i)[0] + base + i & 0x7FFFFFFF) < base + i
            and struct.unpack_from("<I", o, i)[0] >> 24 == 0x7F
        ]
        t1 = c[0] if c else t0
    return Image(bytes(o), t0, t1, base, ram, ram_len)


def make(old, new):
    c = Codec(old, new)
    c.prep()
    return c.encode()


def main():
    a = argparse.ArgumentParser(description="make a patch; inputs are zephyr.elf (preferred), .uf2 or .hex")
    a.add_argument("old")
    a.add_argument("new")
    a.add_argument("patch")
    a.add_argument("--verify", metavar="MDZ_CLI", help="decode with this binary and compare")
    a.add_argument("-v", action="store_true")
    a = a.parse_args()
    o, n = load(a.old), load(a.new)
    assert o.base == n.base, "images are linked at different addresses"
    p, m = make(o, n)
    open(a.patch, "wb").write(p)
    print(f"{a.patch}: {len(p)} bytes for a {len(n.data)}-byte image")
    if a.v:
        print({k: round(v / 8) for k, v in m.bits.items()})
    if a.verify:
        with tempfile.TemporaryDirectory() as d:
            open(d + "/o", "wb").write(o.data)
            subprocess.run([a.verify, d + "/o", a.patch, d + "/n"], check=True)
            if open(d + "/n", "rb").read() != n.data:
                raise SystemExit("verify: MISMATCH")
        print("verify: ok")


if __name__ == "__main__":
    main()

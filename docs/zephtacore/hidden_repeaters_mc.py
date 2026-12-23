#!/usr/bin/env python3
"""Monte Carlo of two forwarders that cannot hear each other (hidden terminals) and a common neighbour, Bob.
Results and reading: HIDDEN_REPEATERS_STUDY.md. Run: python3 hidden_repeaters_mc.py [trials] (default 20000).
Timing helpers copied from forward_slot_mc.py (FORWARD_SLOT_TIE_STUDY.md); the seed is fixed.

Model (all ms, t = 0 = end of X's frame at both forwarders R1 and R2, which do not hear each other):
- a ZephtaCore forwarder starts its CAD at max(draw, lag + 1) + U(0, 1) and transmits CAD + 3 ms later; the CAD
  never sees the other forwarder, so nothing defers;
- Bob hears both, not X. Overlapping copies (start gap below one airtime) are decoded only by capture:
  - the earlier copy survives when it is at least CTH dB stronger;
  - a later, stronger copy that starts inside the earlier copy's preamble destroys both (no re-capture,
    Haxhibeqiri et al. 2017); with `recapture` it is taken when it starts inside the earlier copy's header
    (8 symbols after the preamble), as they measured on SX127x;
  - otherwise Bob decodes neither;
- copy powers at Bob differ by a fixed DP or by shadowing (each link N(0, 6 dB)).
"""
import math
import random
import statistics
import sys

TTA = 3.0
LAG = [(0.90, 2, 6), (0.09, 6, 40), (0.01, 40, 136)]  # LLD 02 §20, build h
PL = 116  # flood advert, as MeshBench and FORWARD_SLOT_TIE_STUDY.md

PRESETS = [  # name, BW kHz, SF, CR (4/(4+CR))
	("Portugal 868 (SF7/62.5, CR 4/6)", 62.5, 7, 2),
	("EU/UK Narrow (SF8/62.5, CR 4/8)", 62.5, 8, 4),
	("MeshBench (SF8/62.5, CR 4/5)", 62.5, 8, 1),
	("SF10/250, CR 4/5", 250.0, 10, 1),
	("EU/UK Long Range (SF11/250, CR 4/5)", 250.0, 11, 1),
]


def tsym(sf, bw):
	return (1 << sf) / bw


def preamble(sf):
	return 32 if sf <= 8 else 16  # LoRaRadio.cpp preambleLengthForSF


def airtime(sf, bw, cr, pl=PL):
	ts = tsym(sf, bw)
	de = 1 if ts > 16 else 0
	n = 8 + max(math.ceil((8 * pl - 4 * sf + 28 + 16) / (4 * (sf - 2 * de))) * (cr + 4), 0)
	return (preamble(sf) + 4.25) * ts + n * ts


def slot_ms(sf, bw):
	return math.ceil(4 * tsym(sf, bw) + TTA)  # LoRaRadio::getLbtSlotMs


def mt_slot_ms(sf, bw):
	return 2.5 * tsym(sf, bw) + 7.6  # Meshtastic computeSlotTimeMsec, NUM_SYM_CAD = 2


def lag(rng):
	u = rng.random()
	for p, lo, hi in LAG:
		if u < p:
			return rng.uniform(lo, hi)
		u -= p
	return 4.0


class Ctx:
	def __init__(self, preset, rng, w=10):
		self.name, self.bw, self.sf, self.cr = preset
		self.rng, self.w = rng, w
		self.ts = tsym(self.sf, self.bw)
		self.s = slot_ms(self.sf, self.bw)
		self.lead = 4 * self.ts + TTA
		self.air = airtime(self.sf, self.bw, self.cr)
		self.pre = (preamble(self.sf) + 4.25) * self.ts

	def zc_start(self, draw):
		return max(draw, lag(self.rng) + 1) + self.rng.random() + self.lead

	def window(self):
		return self.s * (1 + self.rng.randrange(self.w))


# Each scheme returns the two transmit start times (R1, R2) for one flood.
def today(ctx, snr, rank, known):
	return [ctx.zc_start(ctx.window()) for _ in range(2)]


def upstream(ctx, snr, rank, known):
	t = 0.5 * ctx.air  # tx_delay_factor 0.5, MyMesh::getRetransmitDelay
	return [lag(ctx.rng) + ctx.rng.uniform(0, 5 * t) + TTA for _ in range(2)]


def mt_client(ctx, snr, rank, known):
	out = []
	for x in snr:
		cw = int(min(max((x + 20) * 5 / 30 + 3, 3), 8))
		d = (2 * 8 + ctx.rng.randrange(1 << cw)) * mt_slot_ms(ctx.sf, ctx.bw)
		out.append(lag(ctx.rng) + d + 2.5 * ctx.ts + TTA)
	return out


def mt_router(ctx, snr, rank, known):
	out = []
	for x in snr:
		cw = int(min(max((x + 20) * 5 / 30 + 3, 3), 8))
		out.append(lag(ctx.rng) + ctx.rng.randrange(2 * cw) * mt_slot_ms(ctx.sf, ctx.bw) + 2.5 * ctx.ts + TTA)
	return out


def superslots(k):
	"""Random choice among k back-to-back windows, each one airtime plus the slot window long."""
	def draw(ctx, snr, rank, known):
		step = ctx.air + ctx.w * ctx.s + 2 * ctx.s
		return [ctx.zc_start(ctx.window() + step * ctx.rng.randrange(k)) for _ in range(2)]
	return draw


def weak_defers(ctx, snr, rank, known):
	"""A forwarder that heard X below the median SNR waits one airtime plus the window."""
	step = ctx.air + ctx.w * ctx.s + 2 * ctx.s
	return [ctx.zc_start(ctx.window() + (step if x < 0 else 0)) for x in snr]


def hpd(ctx, snr, rank, known):
	"""Hidden-pair deferral: of two forwarders that know they share X but cannot hear each other, the one with
	the lower rank H(key, packet) waits one airtime plus the window. known[i]: i has the other in its table."""
	step = ctx.air + ctx.w * ctx.s + 2 * ctx.s
	low = 0 if rank[0] < rank[1] else 1
	return [ctx.zc_start(ctx.window() + (step if (i == low and known[i]) else 0)) for i in range(2)]


def bob_decodes(ctx, starts, power, cth, recapture):
	a, b = (0, 1) if starts[0] <= starts[1] else (1, 0)
	gap = starts[b] - starts[a]
	if gap >= ctx.air:
		return True
	if power[a] - power[b] >= cth:
		return True
	return recapture and power[b] - power[a] >= cth and ctx.pre <= gap <= ctx.pre + 8 * ctx.ts


def run(ctx, scheme, trials, dp=None, cth=6.0, recapture=False, know_p=1.0):
	rng = ctx.rng
	lost = 0
	first, second = [], []
	for _ in range(trials):
		snr = [rng.gauss(0, 5) for _ in range(2)]
		rank = [rng.random(), rng.random()]
		known = [rng.random() < know_p for _ in range(2)]
		s = scheme(ctx, snr, rank, known)
		if dp is None:
			power = [rng.gauss(0, 6), rng.gauss(0, 6)]
		else:
			power = [dp, 0.0] if rng.random() < 0.5 else [0.0, dp]
		if not bob_decodes(ctx, s, power, cth, recapture):
			lost += 1
		first.append(min(s))
		second.append(max(s))
	return 100 * lost / trials, statistics.mean(first), statistics.mean(second)


SCHEMES = [
	("ZephtaCore today, W = 10", today, 10, {}),
	("Window floor 16", today, 16, {}),
	("Window floor 20", today, 20, {}),
	("Upstream MeshCore 0..5t", upstream, 10, {}),
	("Meshtastic CLIENT window", mt_client, 10, {}),
	("Meshtastic ROUTER window", mt_router, 10, {}),
	("Random of 2 airtime windows", superslots(2), 10, {}),
	("Random of 4 airtime windows", superslots(4), 10, {}),
	("Weak link defers one airtime", weak_defers, 10, {}),
	("HPD, both know", hpd, 10, {"know_p": 1.0}),
	("HPD, each knows with p = 0.5", hpd, 10, {"know_p": 0.5}),
	("HPD + floor 16, both know", hpd, 16, {"know_p": 1.0}),
]


def main():
	trials = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
	rng = random.Random(20261218)
	print("## Timings, 116-byte flood")
	print("| Preset | Tsym ms | LBT slot ms | W=10 window ms | preamble ms | airtime ms | upstream 0..5t ms |")
	print("|---|---|---|---|---|---|---|")
	for p in PRESETS:
		c = Ctx(p, rng)
		print(f"| {c.name} | {c.ts:.2f} | {c.s} | {10 * c.s} | {c.pre:.0f} | {c.air:.0f} | {2.5 * c.air:.0f} |")

	cols = [("no capture", 0.0, 6.0, False), ("dP 10 dB", 10.0, 6.0, False), ("shadowing", None, 6.0, False),
		("shadowing, CTH 3 dB", None, 3.0, False), ("shadowing, header re-capture", None, 6.0, True)]
	for p in PRESETS:
		print(f"\n## {p[0]}: Bob loses the flood (%), first / second forward mean ms. {trials} trials per cell")
		print("| Scheme | " + " | ".join(c[0] for c in cols) + " | first / second ms |")
		print("|---|" + "---|" * (len(cols) + 1))
		for name, fn, w, kw in SCHEMES:
			cells = []
			lat = None
			for _, dp, cth, rec in cols:
				loss, f, s = run(Ctx(p, rng, w), fn, trials, dp=dp, cth=cth, recapture=rec, **kw)
				cells.append(f"{loss:.1f}")
				lat = lat or (f, s)
			print(f"| {name} | " + " | ".join(cells) + f" | {lat[0]:.0f} / {lat[1]:.0f} |")


if __name__ == "__main__":
	main()

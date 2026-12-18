#!/usr/bin/env python3
"""Monte Carlo of forward-slot ties between ZephtaCore forwarders that heard the same flood.
Results and reading: FORWARD_SLOT_TIE_STUDY.md. Run: python3 forward_slot_mc.py [trials] (default 40000).

Timing model (all ms, t=0 = end of the reception that carried the flood at every forwarder):
- each forwarder starts its LBT CAD at s = max(draw, lag + 1) + U(0, 1) (Mesh::computeForwardDelay() subtracts the
  processing lag; a draw shorter than the lag becomes "at once after processing", LLD 02 §20);
- CAD lasts Tcad = 4 symbols, the transmit starts Tta = 3 ms later (LBT_TURNAROUND_US);
- a later CAD sees an earlier transmit only if it starts at or after that transmit (vulnerable time V = Tcad + Tta);
- a forwarder whose CAD lands inside a transmit it can hear waits for the reception end and draws again
  (Dispatcher::checkSend wait_rx_end, TRNG draw over the same window); one due after the end just sends;
- Bob hears every forwarder and decodes a copy only when no other copy overlaps it (no capture unless asked).
"""
import math
import random
import statistics
import sys

BW = 62.5
CR = 1  # 4/5, as MeshBench
TTA = 3.0
LAG = [(0.90, 2, 6), (0.09, 6, 40), (0.01, 40, 136)]  # LLD 02 §20, build h: median 4, p90 6, p99 99, max 136


def tsym(sf, bw=BW):
	return (1 << sf) / bw


def preamble(sf):
	return 32 if sf <= 8 else 16  # LoRaRadio.cpp preambleLengthForSF


def airtime(sf, pl, bw=BW):
	ts = tsym(sf, bw)
	de = 1 if ts > 16 else 0
	n = 8 + max(math.ceil((8 * pl - 4 * sf + 28 + 16) / (4 * (sf - 2 * de))) * (CR + 4), 0)
	return (preamble(sf) + 4.25) * ts + n * ts


def slot_ms(sf, bw=BW):
	return math.ceil(4 * tsym(sf, bw) + TTA)  # LoRaRadio::getLbtSlotMs


def lag(rng):
	u = rng.random()
	for p, lo, hi in LAG:
		if u < p:
			return rng.uniform(lo, hi)
		u -= p
	return 4.0


class Ctx:
	def __init__(self, sf, pl, w, rng, guard=0, v_cad_share=1.0):
		self.sf, self.pl, self.w, self.rng = sf, pl, w, rng
		self.s = slot_ms(sf) + guard
		self.tcad = 4 * tsym(sf)
		self.v = v_cad_share * self.tcad + TTA
		self.air = airtime(sf, pl)


def slotted(ctx, i, snr):
	return ctx.s * (1 + ctx.rng.randrange(ctx.w))


def continuous(ctx, i, snr):
	return ctx.rng.uniform(ctx.s, ctx.s * (ctx.w + 1))


def snr_bands(direction, db_per_slot=3.0):
	"""Slot offset from the received SNR plus the usual draw. direction +1: weaker copies first."""
	def draw(ctx, i, snr):
		x = min(max(snr, -20.0), 10.0)  # Meshtastic SNR_MIN..SNR_MAX
		off = int(((x + 20) if direction > 0 else (10 - x)) / db_per_slot)
		return ctx.s * (1 + off + ctx.rng.randrange(ctx.w))
	return draw


def snr_window(ctx, i, snr):
	"""Meshtastic getTxDelayMsecWeighted (client): window 2^cw slots, cw 3..8 from SNR -20..+10, our slot."""
	cw = int(min(max((snr + 20) * 5 / 30 + 3, 3), 8))
	return ctx.s * (1 + ctx.rng.randrange(1 << cw))


def ramp(ctx, i, snr):
	"""Linearly decreasing slot probability over 1..L, L = 1.5 W (same mean wait as uniform over W)."""
	l = int(round(1.5 * ctx.w))
	while True:
		k = 1 + ctx.rng.randrange(l)
		if ctx.rng.random() < (l - k + 1) / l:
			return ctx.s * k


def measure_snr(true_snr, rng):
	return round((true_snr + rng.gauss(0, 0.75)) * 4) / 4


def nadd_slots(ctx, n, know, extra):
	"""Neighbour-aware deterministic draw: every forwarder draws r = H(own key, packet) % W and a rank
	H'(own key, packet); a node that knows its neighbours' keys computes their draws too and settles ties
	greedily in rank order (a tied lower rank moves to the next slot no known neighbour holds).
	know[i][j]: i has j in its neighbour table. extra: known neighbours that did not hear this packet."""
	r = [ctx.rng.randrange(ctx.w) for _ in range(n + extra)]
	rank = [ctx.rng.random() for _ in range(n + extra)]
	out = []
	for i in range(n):
		view = [i] + [j for j in range(n) if j != i and know[i][j]] + list(range(n, n + extra))
		taken = {}
		for j in sorted(view, key=lambda j: (r[j], rank[j])):
			k = r[j]
			while k in taken:
				k += 1
			taken[k] = j
			if j == i:
				out.append(ctx.s * (1 + k))
				break
	return out


def nadd_lite_slots(ctx, n, know, extra):
	"""One-pass rule: a node moves up one slot while a known neighbour of higher rank drew that slot."""
	r = [ctx.rng.randrange(ctx.w) for _ in range(n + extra)]
	rank = [ctx.rng.random() for _ in range(n + extra)]
	out = []
	for i in range(n):
		view = [j for j in range(n) if j != i and know[i][j]] + list(range(n, n + extra))
		k = r[i]
		while any(r[j] == k and rank[j] > rank[i] for j in view):
			k += 1
		out.append(ctx.s * (1 + k))
	return out


def nadd_probe_slots(ctx, n, know, extra):
	"""Rank-order probing: nodes of the view take, in descending rank, the first slot of their own hash
	sequence H(key, packet, 0..) that no higher-ranked node of the view took. The view is capped at W."""
	perm = []
	for _ in range(n + extra):
		p = list(range(ctx.w))
		ctx.rng.shuffle(p)
		perm.append(p)
	rank = [ctx.rng.random() for _ in range(n + extra)]
	out = []
	for i in range(n):
		view = [i] + [j for j in range(n) if j != i and know[i][j]] + list(range(n, n + extra))
		view = view[:ctx.w]
		taken = set()
		for j in sorted(view, key=lambda j: -rank[j]):
			k = next((x for x in perm[j] if x not in taken), ctx.w + len(taken))
			taken.add(k)
			if j == i:
				out.append(ctx.s * (1 + k))
				break
	return out


def start_times(ctx, draws):
	return [max(d, lag(ctx.rng) + 1) + ctx.rng.random() for d in draws]


def run_mutual(ctx, n, scheme, snrs, trials, know_p=1.0, extra=0, capture_db=None, upstream=False):
	"""n forwarders that all hear each other; Bob hears them all."""
	rng = ctx.rng
	lost = tied_first = 0
	first, clean_t, wasted = [], [], 0
	for _ in range(trials):
		meas = [measure_snr(x, rng) for x in snrs]
		if scheme in ("nadd", "lite", "probe"):
			know = [[rng.random() < know_p for _ in range(n)] for _ in range(n)]
			draws = {"nadd": nadd_slots, "lite": nadd_lite_slots, "probe": nadd_probe_slots}[scheme](ctx, n, know, extra)
		elif upstream:
			draws = [upstream_delay(ctx) for _ in range(n)]
		else:
			draws = [scheme(ctx, i, meas[i]) for i in range(n)]
		if upstream:
			s = [lag(rng) + d for d in draws]
			v, lead = upstream_v(ctx), TTA
		else:
			s = start_times(ctx, draws)
			v, lead = ctx.v, ctx.tcad + TTA
		pending = set(range(n))
		got = None
		t_first = None
		first_round = True
		power = [rng.gauss(0, 6) for _ in range(n)]
		while pending:
			m = min(s[i] for i in pending)
			group = [i for i in pending if s[i] < m + v]
			end = max(s[i] for i in group) + lead + ctx.air
			if t_first is None:
				t_first = m + lead
			if len(group) == 1:
				if got is None:
					got = m + lead + ctx.air
			else:
				wasted += 1
				if first_round:
					tied_first += 1
				if capture_db is not None and got is None:
					p = sorted((power[i] for i in group), reverse=True)
					if p[0] - p[1] >= capture_db:
						got = end
			first_round = False
			pending -= set(group)
			for j in pending:
				if s[j] < end:
					if upstream:
						t = s[j]
						while t < end:
							t += 120 * rng.randint(1, 3)
						s[j] = t
					else:
						s[j] = end + max(ctx.s * (1 + rng.randrange(ctx.w)), lag(rng) + 1) + rng.random()
		first.append(t_first)
		if got is None:
			lost += 1
		else:
			clean_t.append(got - ctx.air)
	return {
		"tie_first": tied_first / trials,
		"loss": lost / trials,
		"first_ms": statistics.mean(first),
		"first_p50": statistics.median(first),
		"clean_p50": statistics.median(clean_t) if clean_t else float("nan"),
		"wasted": wasted / trials,
	}


def upstream_delay(ctx):
	t = airtime(ctx.sf, ctx.pl) * 0.5  # tx_delay_factor 0.5
	return ctx.rng.uniform(0, 5 * t)


def upstream_v(ctx):
	return 6 * tsym(ctx.sf) + TTA + 1  # preamble detected after ~6 symbols, turnaround, loop


def run_hidden(ctx, scheme, snrs, trials, upstream=False, know_p=0.0):
	"""Two forwarders that cannot hear each other; Bob hears both. Lost when the copies overlap."""
	rng = ctx.rng
	lost = 0
	for _ in range(trials):
		meas = [measure_snr(x, rng) for x in snrs]
		if scheme == "nadd":
			draws = nadd_slots(ctx, 2, [[False, False], [False, False]], 0)
			s = start_times(ctx, draws)
		elif upstream:
			s = [lag(rng) + upstream_delay(ctx) for _ in range(2)]
		else:
			s = start_times(ctx, [scheme(ctx, i, meas[i]) for i in range(2)])
		if abs(s[0] - s[1]) < ctx.air:
			lost += 1
	return lost / trials


def main():
	trials = int(sys.argv[1]) if len(sys.argv) > 1 else 40000
	rng = random.Random(20261218)
	pl = 116
	print("## Timings, BW 62.5 kHz, CR 4/5, 116-byte flood")
	print("| SF | Tsym ms | LBT slot ms | airtime ms | W=10 window ms | upstream 0..5t ms |")
	print("|---|---|---|---|---|---|")
	for sf in range(7, 12):
		print(f"| {sf} | {tsym(sf):.2f} | {slot_ms(sf)} | {airtime(sf, pl):.0f} | {10 * slot_ms(sf)} | "
		      f"{5 * 0.5 * airtime(sf, pl):.0f} |")

	sf = 8
	schemes = [
		("slotted W=10 (today)", slotted, 10, {}),
		("slotted W=16", slotted, 16, {}),
		("slotted W=20", slotted, 20, {}),
		("continuous over 10 slots", continuous, 10, {}),
		("ramp, mean of W=10", ramp, 10, {}),
		("SNR bands weak-first + W=10", snr_bands(+1), 10, {}),
		("SNR bands strong-first + W=10", snr_bands(-1), 10, {}),
		("Meshtastic 2^cw(SNR) window", snr_window, 10, {}),
		("NADD W=10, all known", "nadd", 10, {"know_p": 1.0}),
		("NADD W=10, half known", "nadd", 10, {"know_p": 0.5}),
		("NADD W=10, all known + 5 idle neighbours", "nadd", 10, {"know_p": 1.0, "extra": 5}),
		("NADD W=10, all known + 20 idle neighbours", "nadd", 10, {"know_p": 1.0, "extra": 20}),
		("NADD-lite W=10, all known", "lite", 10, {"know_p": 1.0}),
		("NADD-lite W=10, half known", "lite", 10, {"know_p": 0.5}),
		("NADD-lite W=10, all known + 20 idle neighbours", "lite", 10, {"know_p": 1.0, "extra": 20}),
		("NADD-lite W=16, all known", "lite", 16, {"know_p": 1.0}),
		("NADD-probe W=10, all known", "probe", 10, {"know_p": 1.0}),
		("NADD-probe W=10, half known", "probe", 10, {"know_p": 0.5}),
		("NADD-probe W=10, all known + 7 idle in view (cap W)", "probe", 10, {"know_p": 1.0, "extra": 7}),
		("NADD-probe W=16, all known", "probe", 16, {"know_p": 1.0}),
		("NADD-probe W=16, half known", "probe", 16, {"know_p": 0.5}),
		("upstream MeshCore 0..5t + isReceiving", None, 10, {"upstream": True}),
	]
	cases = [
		("2 fwd, equal SNR", 2, [5.0, 5.0]),
		("2 fwd, SNR 6 dB apart", 2, [2.0, 8.0]),
		("2 fwd, both strong (+12, +15 dB)", 2, [12.0, 15.0]),
		("3 fwd, equal SNR", 3, [5.0, 5.0, 5.0]),
		("3 fwd, SNR -6/0/+6", 3, [-6.0, 0.0, 6.0]),
	]
	print(f"\n## SF{sf}/62.5, mutually hearing forwarders, Bob hears all (no capture). {trials} trials per cell")
	for cname, n, snrs in cases:
		print(f"\n### {cname}")
		print("| scheme | first-slot tie | Bob loses flood | first TX mean (p50) ms | first clean copy p50 ms | colliding groups / flood |")
		print("|---|---|---|---|---|---|")
		for name, fn, w, kw in schemes:
			ctx = Ctx(sf, pl, w, rng)
			up = kw.get("upstream", False)
			res = run_mutual(ctx, n, fn, snrs, trials, know_p=kw.get("know_p", 1.0), extra=kw.get("extra", 0),
					 upstream=up)
			print(f"| {name} | {100 * res['tie_first']:.1f} % | {100 * res['loss']:.1f} % | "
			      f"{res['first_ms']:.0f} ({res['first_p50']:.0f}) | {res['clean_p50']:.0f} | {res['wasted']:.3f} |")

	print(f"\n## SF{sf}/62.5, 2 fwd equal SNR, capture at Bob when one copy is >= 6 dB stronger (power spread N(0, 6 dB))")
	print("| scheme | Bob loses flood |")
	print("|---|---|")
	for name, fn, w, kw in [s for s in schemes if s[0] in ("slotted W=10 (today)", "slotted W=16", "slotted W=20", "NADD-probe W=10, all known", "NADD-probe W=16, half known")]:
		ctx = Ctx(sf, pl, w, rng)
		res = run_mutual(ctx, 2, fn, [5.0, 5.0], trials, know_p=kw.get("know_p", 1.0), capture_db=6.0)
		print(f"| {name} | {100 * res['loss']:.1f} % |")

	print("\n## Where the residual ties come from: SF8, 2 fwd, equal SNR")
	print("| model | W=10 slotted | NADD-probe W=10 all known |")
	print("|---|---|---|")
	for label, guard, share in (("V = CAD + 3 ms, slot rounded up only (as today)", 0, 1.0),
				   ("same, slot + 2 ms guard", 2, 1.0),
				   ("V = half the CAD + 3 ms (detects a preamble that covers half its CAD)", 0, 0.5)):
		a = run_mutual(Ctx(8, pl, 10, rng, guard, share), 2, slotted, [5.0, 5.0], trials)
		b = run_mutual(Ctx(8, pl, 10, rng, guard, share), 2, "probe", [5.0, 5.0], trials)
		print(f"| {label} | {100 * a['loss']:.1f} % / {a['first_ms']:.0f} ms | {100 * b['loss']:.1f} % / {b['first_ms']:.0f} ms |")
	print("| analytic 1/W, no jitter, no lag | 10.0 % | 0 % |")

	print("\n## Slotted window sweep, SF8, 2 fwd: what each tie rate costs")
	print("| W | Bob loses | first TX mean ms |")
	print("|---|---|---|")
	for w in (10, 16, 20, 32, 40, 64):
		a = run_mutual(Ctx(8, pl, w, rng), 2, slotted, [5.0, 5.0], trials // 2)
		print(f"| {w} | {100 * a['loss']:.1f} % | {a['first_ms']:.0f} |")

	print("\n## Hidden forwarders (cannot hear each other), Bob hears both: copies overlap")
	print("| SF | W=10 | W=20 | W=64 | Meshtastic 2^cw, SNR 5 dB | upstream 0..5t |")
	print("|---|---|---|---|---|---|")
	for sf in range(7, 12):
		row = []
		for w in (10, 20, 64):
			row.append(run_hidden(Ctx(sf, pl, w, rng), slotted, [5.0, 5.0], trials // 4))
		row.append(run_hidden(Ctx(sf, pl, 10, rng), snr_window, [5.0, 5.0], trials // 4))
		row.append(run_hidden(Ctx(sf, pl, 10, rng), None, [5.0, 5.0], trials // 4, upstream=True))
		print(f"| {sf} | " + " | ".join(f"{100 * x:.0f} %" for x in row) + " |")

	print("\n## Per SF, 2 mutually hearing forwarders, equal SNR: Bob loses / first TX mean ms")
	print("| SF | W=10 | W=16 | W=20 | NADD-probe W=10 all known | NADD-probe W=16 half known | upstream 0..5t |")
	print("|---|---|---|---|---|---|---|")
	for sf in range(7, 12):
		cells = []
		for fn, w, kw in ((slotted, 10, {}), (slotted, 16, {}), (slotted, 20, {}), ("probe", 10, {"know_p": 1.0}),
				  ("probe", 16, {"know_p": 0.5}), (None, 10, {"upstream": True})):
			res = run_mutual(Ctx(sf, pl, w, rng), 2, fn, [5.0, 5.0], trials // 2, know_p=kw.get("know_p", 1.0),
					 upstream=kw.get("upstream", False))
			cells.append(f"{100 * res['loss']:.1f} % / {res['first_ms']:.0f}")
		print(f"| {sf} | " + " | ".join(cells) + " |")


if __name__ == "__main__":
	main()

/*
 * SPDX-License-Identifier: MIT
 * ExitFinder - see ExitFinder.h.
 */

#include "ExitFinder.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The posterior is kept on this grid. */
static const float A[] = {0.0f, 0.2f, 0.5f, 0.8f, 0.95f, 0.99f};
/* Prior of a: most neighbours have other ways to get a flood. */
static const float LOG_A[] = {-3.9f, -3.9f, -2.8f, -1.6f, -1.05f, -1.05f};
static const float P[] = {0.005f, 0.02f, 0.06f, 0.15f, 0.35f, 0.65f, 0.92f};

static const int NA = sizeof(A) / sizeof(A[0]), NP = sizeof(P) / sizeof(P[0]);

static unsigned pct(float x) { return (unsigned)(100 * x + 0.5f); }

int ExitFinder::find(uint16_t k) const
{
	for (int i = 0; i < NEIGHBOURS; i++) {
		if (_nb[i].used && _nb[i].key == k) return i;
	}
	return -1;
}

ExitFinder::Mask ExitFinder::noteCopy(const mesh::Packet* pkt, const uint8_t* self)
{
	int hops = pkt->getPathHashCount(), sz = pkt->getPathHashSize();
	if (hops == 0 || sz < 2) return 0;
	uint16_t last = key(&pkt->path[(hops - 1) * sz]);
	if (last == key(self)) return 0;

	Mask lost = 0;
	int i = find(last);
	if (i < 0) {   /* a free slot, or the longest unheard, those that never answered us first */
		auto old = [this](int j) { return _nb[j].idle + (_nb[j].answered() ? 0 : 256); };
		i = 0;
		for (int j = 0; j < NEIGHBOURS; j++) {
			if (!_nb[j].used) { i = j; break; }
			if (old(j) > old(i)) i = j;
		}
		if (_nb[i].used) lost = (Mask)1 << i;
		_nb[i] = Neighbour{};
		_nb[i].key = last;
		_nb[i].used = true;
		draw(_nb[i]);
	}
	_nb[i].idle = 0;

	/* What came before the first neighbour on the path is behind that one. A path
	 * through us says nothing: we sent it there. */
	uint32_t before = 0;
	int gate = -1;
	for (int h = 0; h < hops; h++) {
		uint16_t k = key(&pkt->path[h * sz]);
		if (k == key(self)) return lost;
		if (gate < 0 && (gate = find(k)) < 0) before |= bit(k);
	}
	_nb[gate].behind |= before;
	return lost;
}

ExitFinder::Mask ExitFinder::neighboursIn(const mesh::Packet* pkt, int first) const
{
	Mask m = 0;
	int sz = pkt->getPathHashSize();
	for (int h = first; h < pkt->getPathHashCount(); h++) {
		const uint8_t* hash = &pkt->path[h * sz];
		for (int i = 0; i < NEIGHBOURS; i++) {
			if (_nb[i].used && (sz == 1 ? (_nb[i].key >> 8) == hash[0] : _nb[i].key == key(hash))) {
				m |= (Mask)1 << i;
			}
		}
	}
	return m;
}

float ExitFinder::gain(Mask have, int n, Mask by) const
{
	if (n >= ROUNDS) return 0;
	/* What is behind a neighbour that has the flood may still be cut off from it, by
	 * a weak link of its own: reached = behind two of them. */
	uint32_t one = 0, reached = 0;
	for (int i = 0; i < NEIGHBOURS; i++) {
		if (!(have >> i & 1)) continue;
		uint32_t b = _nb[i].behind | _nb[i].behind_old;
		reached |= one & b;
		one |= b;
	}
	/* Each repeater counts once, for the likeliest of the neighbours before it. */
	uint8_t best[32] = {};
	float sum = 0;
	for (int i = 0; i < NEIGHBOURS; i++) {
		const Neighbour& x = _nb[i];
		if (!x.used || (have >> i & 1) || !(by >> i & 1) || x.idle >= GONE) continue;
		sum += x.chance[n];
		uint32_t b = (x.behind | x.behind_old) & ~reached;
		for (int k = 0; k < 32; k++) {
			if ((b >> k & 1) && x.chance[n] > best[k]) best[k] = x.chance[n];
		}
	}
	for (uint8_t b : best) sum += b;
	return sum / 255;
}

bool ExitFinder::isOpening(const mesh::Packet* pkt, Mask have, float min_gain) const
{
	int hops = pkt->getPathHashCount();
	if (hops == 0) return false;
	Mask last = neighboursIn(pkt, hops - 1) & ~have;
	return last && gain(have, 1, last) >= min_gain;
}

void ExitFinder::count(Neighbour& n, uint8_t* what)
{
	/* Halved together, so the past fades and the doubt returns. */
	if (++*what < 200) return;
	n.other /= 2;
	for (int r = 0; r < ROUNDS; r++) {
		n.ours[r] /= 2;
		n.silent[r] /= 2;
	}
}

void ExitFinder::noteHeard(Mask ours, Mask others, int round)
{
	for (int i = 0; i < NEIGHBOURS; i++) {
		if (ours >> i & 1) count(_nb[i], &_nb[i].ours[round]);
		else if (others >> i & 1) count(_nb[i], &_nb[i].other);
	}
}

void ExitFinder::noteSilent(Mask have, int round)
{
	_floods++;
	for (int i = 0; i < NEIGHBOURS; i++) {
		Neighbour& n = _nb[i];
		if (!n.used) continue;
		if ((_floods & 7) == 0 && n.idle < 255) n.idle++;
		if ((_floods & 511) == 0) {
			n.behind_old = n.behind;
			n.behind = 0;
		}
		if (!(have >> i & 1)) count(n, &n.silent[round]);
	}
	/* One new draw per flood, in turn: the posterior is the costly part. */
	for (int k = 0; k < NEIGHBOURS; k++) {
		_next = (_next + 1) % NEIGHBOURS;
		if (!_nb[_next].used || _nb[_next].idle >= GONE) continue;
		draw(_nb[_next]);
		break;
	}
}

/* Log weight of a grid point: prior and all that was heard. */
float ExitFinder::weigh(const Neighbour& n, int ia, int ip, int ih)
{
	float a = A[ia], p = P[ip], h = P[ih];
	/* Prior: the two directions of a link are alike, more often than not. */
	int apart = ip > ih ? ip - ih : ih - ip;
	float l = LOG_A[ia] - 0.5f * apart;
	/* In round 0 our copy races the others: first by a half when both arrive. */
	float other = a * h * (1 - 0.5f * p), lacks = 1 - a, silent = 1 - other;
	if (n.other) l += n.other * logf(other + 1e-4f);
	for (int r = 0; r < ROUNDS; r++) {
		float heard = r == 0 ? p * h * (1 - 0.5f * a) : lacks * p * h;
		lacks *= 1 - p;
		silent -= heard;
		if (n.ours[r]) l += n.ours[r] * logf(heard);
		if (n.silent[r]) l += n.silent[r] * logf(silent > 1e-6f ? silent : 1e-6f);
	}
	return l;
}

/* Chance that resend 1 reaches it, then 2 ..., each given the silence so far. */
void ExitFinder::chances(float a, float p, float h, float out[ROUNDS])
{
	float lacks = (1 - a) * (1 - p), silent = 1 - (1 - lacks) * h;
	out[0] = 0;
	for (int r = 1; r < ROUNDS; r++) {
		float reach = lacks * p;
		out[r] = reach / silent;
		lacks -= reach;
		silent -= reach * h;
	}
}

/* Draws (a, p, h) from the posterior, and from them the chance of each resend. */
void ExitFinder::draw(Neighbour& n)
{
	float best = -1e30f, a = 0, p = 0, h = 0;
	for (int ia = 0; ia < NA; ia++) for (int ip = 0; ip < NP; ip++) for (int ih = 0; ih < NP; ih++) {
		/* Largest of (log weight + Gumbel noise) = one draw by weight. */
		_rng ^= _rng << 13; _rng ^= _rng >> 17; _rng ^= _rng << 5;
		float l = weigh(n, ia, ip, ih) - logf(-logf(((_rng >> 8) + 0.5f) / 16777216.0f));
		if (l > best) { best = l; a = A[ia]; p = P[ip]; h = P[ih]; }
	}
	float c[ROUNDS];
	chances(a, p, h, c);
	for (int r = 0; r < ROUNDS; r++) n.chance[r] = (uint8_t)(255 * c[r]);
}

const char* ExitFinder::describe(int slot, View& v) const
{
	const Neighbour& n = _nb[slot];
	v = View{};
	if (!n.used) return nullptr;
	v.key = n.key;
	v.behind = (uint8_t)__builtin_popcount(n.behind | n.behind_old);
	v.idle = n.idle * 8;
	v.other = n.other;
	for (int r = 0; r < ROUNDS; r++) {
		v.ours += n.ours[r];
		if (r) v.late += n.ours[r];
		v.silent += n.silent[r];
	}

	/* Means over the posterior; the first pass finds the scale. */
	float top = -1e30f, sum = 0;
	for (int pass = 0; pass < 2; pass++) {
		for (int ia = 0; ia < NA; ia++) for (int ip = 0; ip < NP; ip++) for (int ih = 0; ih < NP; ih++) {
			float l = weigh(n, ia, ip, ih);
			if (pass == 0) { if (l > top) top = l; continue; }
			float w = expf(l - top), c[ROUNDS];
			chances(A[ia], P[ip], P[ih], c);
			sum += w;
			v.a += w * A[ia]; v.p += w * P[ip]; v.h += w * P[ih]; v.next += w * c[1];
		}
	}
	v.a /= sum; v.p /= sum; v.h /= sum; v.next /= sum;

	if (n.idle >= GONE) return "gone";
	if (v.ours + v.other + v.silent < 12) return "new";
	if (v.next * (1 + v.behind) >= MIN_GAIN) return "exit";
	if (v.a >= 0.8f) return "served";
	if (v.p >= 0.6f) return "good";
	return v.p < 0.05f ? "deaf" : "weak";
}

int ExitFinder::formatNodes(int from, char* buf, int cap) const
{
	int len = 0, seen = 0;
	if (cap > 0) buf[0] = '\0';
	for (int i = 0; i < NEIGHBOURS; i++) {
		if (!_nb[i].used || seen++ < from) continue;
		View v;
		const char* kind = describe(i, v);
		char one[24];
		int n = snprintf(one, sizeof(one), "%s%04X %s %u", len ? ", " : "", v.key, kind, v.behind);
		if (len + n >= cap) return seen - 1;   /* the first that did not fit */
		len += snprintf(&buf[len], cap - len, "%s", one);
	}
	return 0;
}

bool ExitFinder::formatNode(uint16_t k, char* buf, int cap) const
{
	int i = find(k);
	if (i < 0) return false;
	View v;
	const char* kind = describe(i, v);
	snprintf(buf, cap, "%04X %s: alone %u%% gets %u%% heard %u%%, resend %u%% x %u; direct %u late %u other %u silent %u, idle %u",
		 v.key, kind, pct(v.a), pct(v.p), pct(v.h), pct(v.next), v.behind + 1,
		 v.ours, v.late, v.other, v.silent, v.idle);
	return true;
}

int ExitFinder::formatExits(char* buf, int cap) const
{
	int n = 0, len = 0;
	if (cap > 0) buf[0] = '\0';
	for (int i = 0; i < NEIGHBOURS; i++) {
		const Neighbour& x = _nb[i];
		if (!x.used || x.idle >= GONE || x.chance[1] * (1 + __builtin_popcount(x.behind | x.behind_old)) < MIN_GAIN * 255) {
			continue;
		}
		n++;
		if (len + 6 <= cap) len += snprintf(&buf[len], cap - len, len ? " %04X" : "%04X", x.key);
	}
	return n;
}

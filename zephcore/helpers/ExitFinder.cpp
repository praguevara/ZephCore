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

float ExitFinder::gain(Mask have, int n) const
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
		if (!x.used || (have >> i & 1) || x.idle >= GONE) continue;
		sum += x.chance[n];
		uint32_t b = (x.behind | x.behind_old) & ~reached;
		for (int k = 0; k < 32; k++) {
			if ((b >> k & 1) && x.chance[n] > best[k]) best[k] = x.chance[n];
		}
	}
	for (uint8_t b : best) sum += b;
	return sum / 255;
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

/* Draws (a, p, h) from the posterior, and from them the chance of each resend. */
void ExitFinder::draw(Neighbour& n)
{
	float best = -1e30f, ba = 0, bp = 0, bh = 0;
	for (int ia = 0; ia < 6; ia++) for (int ip = 0; ip < 7; ip++) for (int ih = 0; ih < 7; ih++) {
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
		/* Largest of (log weight + Gumbel noise) = one draw by weight. */
		_rng ^= _rng << 13; _rng ^= _rng >> 17; _rng ^= _rng << 5;
		l -= logf(-logf(((_rng >> 8) + 0.5f) / 16777216.0f));
		if (l > best) { best = l; ba = a; bp = p; bh = h; }
	}

	float lacks = (1 - ba) * (1 - bp), silent = 1 - (1 - lacks) * bh;
	n.chance[0] = 0;
	for (int r = 1; r < ROUNDS; r++) {
		float reach = lacks * bp;
		n.chance[r] = (uint8_t)(255 * reach / silent);   /* given the silence so far */
		lacks -= reach;
		silent -= reach * bh;
	}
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

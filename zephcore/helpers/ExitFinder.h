/*
 * SPDX-License-Identifier: MIT
 * ExitFinder - is sending a flood again worth it? (`flood.retry.prefixes auto`)
 *
 * Silence after a transmission has several causes. For each neighbour three
 * unknowns explain what is heard of it:
 *   a  it gets a flood without us (high in a well-knit mesh)
 *   p  it receives one transmission of ours
 *   h  we hear it when it passes the flood on, which it does once
 * What is heard tells them apart: its copy came straight from us, in round 0 (the
 * forward) or 1.. (a resend), or by another way, or it stayed silent. The joint
 * posterior gives the chance that the next resend is the one that reaches it. That chance times the repeaters only reached through
 * it is what a resend gains; below MIN_GAIN new repeaters it is not sent.
 * One draw from the posterior decides, not its mean (Thompson sampling), so a
 * doubtful neighbour is still tried now and then, and a hopeless one hardly.
 *
 * Learns from paths with 2- or 3-byte hashes; one byte does not tell repeaters apart.
 */

#pragma once

#include <mesh/Packet.h>
#include <helpers/FloodRetryPrefs.h>
#include <stdint.h>

#ifdef CONFIG_ZEPHCORE_FLOOD_RETRY_AUTO

class ExitFinder {
public:
	static constexpr int NEIGHBOURS = 24;
	static constexpr int ROUNDS = FLOOD_RETRY_COUNT_MAX + 1;
	static constexpr uint8_t GONE = 40;         /* unheard for 8 times as many floods: no resends */
	static constexpr float MIN_GAIN = 1.0f;   /* what a transmission of an ordinary flood brings, about */

	typedef uint32_t Mask;                      /* bit = neighbour slot */

	/* A flood copy was received: who is near, and what is behind whom. Returns the
	 * slot of a neighbour that had to make room for this one, else 0. */
	Mask noteCopy(const mesh::Packet* pkt, const uint8_t* self);

	/* Neighbours among the path's hashes from hop `first` on. */
	Mask neighboursIn(const mesh::Packet* pkt, int first) const;

	/* New repeaters expected from resend `n` (1..) of a flood that the neighbours
	 * in `have` are known to have; through those in `by` alone. */
	float gain(Mask have, int n, Mask by = ~(Mask)0) const;

	/* The last hop of a copy just heard, if a flood it lacks is worth sending now. */
	bool isOpening(const mesh::Packet* pkt, Mask have, float min_gain) const;

	/* Heard with a flood for the first time: with our copy of this round, and with
	 * one that did not come straight from us. */
	void noteHeard(Mask ours, Mask others, int round);
	/* A flood is over after `round`; all but `have` stayed silent. */
	void noteSilent(Mask have, int round);

	/* Neighbours a resend would now be sent for, as "05C3 A53B"; returns their number. */
	int formatExits(char* buf, int cap) const;

	/* What it makes of a neighbour, for people. NULL = empty slot, else
	 *   new     too little heard yet          gone    not heard for long
	 *   exit    worth a resend, on average    good    gets our floods at once
	 *   served  gets floods without us        weak    gets some; too little behind it
	 *   deaf    hardly ever gets ours */
	struct View {
		float a, p, h, next;               /* posterior means; next = chance of resend 1 */
		uint16_t key, ours, late, other, silent, idle;
		uint8_t behind;
	};
	const char* describe(int slot, View& v) const;
	/* "BEEB exit 7, A53B good 1" (the number: repeaters behind it), from the
	 * from-th on. Returns where to go on, 0 = that was all. */
	int formatNodes(int from, char* buf, int cap) const;
	bool formatNode(uint16_t k, char* buf, int cap) const;

private:
	struct Neighbour {
		uint32_t behind, behind_old;  /* repeaters whose floods it brings, a bit each by hash */
		uint16_t key;
		uint8_t other, ours[ROUNDS], silent[ROUNDS];  /* floods, halved together */
		uint8_t chance[ROUNDS];  /* [n]: the drawn chance that resend n reaches it, of 255 */
		uint8_t idle;            /* floods since it was last heard, in 8s */
		bool used;

		bool answered() const
		{
			for (uint8_t n : ours) if (n) return true;
			return false;
		}
	};
	Neighbour _nb[NEIGHBOURS] = {};
	uint16_t _floods = 0;
	uint8_t _next = 0;
	uint32_t _rng = 2463534242u;

	static uint16_t key(const uint8_t* hash) { return (uint16_t)(hash[0] << 8 | hash[1]); }
	static uint32_t bit(uint16_t k) { return (uint32_t)1 << ((uint16_t)(k * 40503u) >> 11); }
	int find(uint16_t k) const;
	void count(Neighbour& n, uint8_t* what);
	void draw(Neighbour& n);
	static float weigh(const Neighbour& n, int ia, int ip, int ih);
	static void chances(float a, float p, float h, float out[ROUNDS]);
};

#else  /* built without it: nothing is learned and nothing is worth a resend */

class ExitFinder {
public:
	static constexpr float MIN_GAIN = 1.0f;
	typedef uint32_t Mask;
	Mask noteCopy(const mesh::Packet*, const uint8_t*) { return 0; }
	Mask neighboursIn(const mesh::Packet*, int) const { return 0; }
	float gain(Mask, int, Mask = 0) const { return 0; }
	void noteHeard(Mask, Mask, int) {}
	void noteSilent(Mask, int) {}
	bool isOpening(const mesh::Packet*, Mask, float) const { return false; }
	int formatExits(char* buf, int cap) const { if (cap > 0) buf[0] = '\0'; return 0; }
	int formatNodes(int, char* buf, int cap) const { return formatExits(buf, cap); }
	bool formatNode(uint16_t, char*, int) const { return false; }
};

#endif

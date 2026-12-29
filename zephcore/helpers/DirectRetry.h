/*
 * SPDX-License-Identifier: MIT
 * DirectRetry - sends a routed packet again when the next repeater on its path is
 * not heard passing it on (`direct.retry.count`, off by default).
 *
 * The next repeater takes its own hash off the path, so the same packet with fewer
 * hops left shows that it got there. The last hop is not watched: the recipient
 * passes nothing on, and its sender's app tries again by itself.
 *
 * Knows nothing of queues or radios, like FloodRetry.
 */

#pragma once

#include <mesh/Packet.h>
#include <stdint.h>

class DirectRetry {
public:
	static constexpr int SLOTS = 4;
	static constexpr uint32_t STALE_MS = 15000;  /* a resend still queued then is of no use */

	struct Stats {
		uint32_t watched, heard, resent, unanswered;
	};

	/* Messages, ACKs, paths, requests and their answers. */
	static bool appliesTo(const mesh::Packet* pkt);

	/* A packet was transmitted, by whatever way it was queued; `count` resends allowed. */
	void noteSent(const mesh::Packet* pkt, uint8_t count, uint32_t now_ms, uint32_t wait_ms);
	/* A packet was received. True: a resend of it is queued and no longer needed. */
	bool noteHeard(const mesh::Packet* pkt);

	/* As in FloodRetry. */
	const mesh::Packet* nextDue(uint32_t now_ms, bool may_send);
	void noteQueued(const mesh::Packet* pkt, uint32_t now_ms);
	void giveUp(const mesh::Packet* pkt);
	const mesh::Packet* nextStale(uint32_t now_ms);
	uint32_t msUntilNext(uint32_t now_ms) const;

	void clear();
	void clearStats() { _stats = Stats(); }
	const Stats& stats() const { return _stats; }

	/* Type and payload of the same routed packet, whatever is left of its path. */
	static bool samePacket(const mesh::Packet* a, const mesh::Packet* b);

private:
	enum State : uint8_t { FREE, LISTENING, QUEUED };
	struct Slot {
		mesh::Packet pkt;
		uint32_t at;
		uint8_t left;   /* resends still allowed */
		State state = FREE;
	};
	Slot _slots[SLOTS];
	Stats _stats = Stats();

	Slot* find(const mesh::Packet* pkt);
};

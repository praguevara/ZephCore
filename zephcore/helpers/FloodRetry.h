/*
 * SPDX-License-Identifier: MIT
 * FloodRetry - sends a forwarded flood again when no repeater that counts is
 * heard passing it on (`flood.retry.*`, off by default).
 *
 * Every hop a copy took after it left the path we got it by is a repeater that
 * has it. With `flood.retry.prefixes` set only those count; else any. Those in
 * `flood.retry.ignore` never do. A 1- or 2-byte path hash is compared on the bytes
 * it has. With `auto` ExitFinder decides for each resend whether it is worth it.
 *
 * Channel messages with no answer can be held (`flood.retry.hold`): a link that
 * faded is still faded seconds later, but whenever a repeater that counts is heard
 * it is open, and the flood is sent then.
 *
 * Knows nothing of queues or radios: the role sends and removes the packets.
 */

#pragma once

#include <mesh/Packet.h>
#include <helpers/ExitFinder.h>
#include <helpers/NodePrefs.h>
#include <stdint.h>

class FloodRetry {
public:
	static constexpr int SLOTS = 8;                      /* floods watched at once */
	static constexpr uint32_t OPEN_MS = 1500;            /* let the one that was heard finish and listen */
	static constexpr uint8_t HOLD_TRIES = 2;             /* resends when an exit is heard, after the others */
	static constexpr uint16_t HOLD_FLOODS = 60;          /* not held longer: others forget a flood after 160 packets */
	static constexpr float HOLD_GAIN = 0.5f;             /* auto: new repeaters expected, by the link's average */
	static constexpr uint8_t MAX_PRIVATE = 2;            /* resends of what a client awaits: it soon retries itself */
	static constexpr uint32_t UNSENT_MS = 60000;         /* forget a forward not transmitted by then */

	struct Stats {
		uint32_t watched;     /* floods forwarded and watched */
		uint32_t heard;       /* passed on by a repeater that counts */
		uint32_t resent;      /* transmissions added */
		uint32_t unanswered;  /* not heard after the last resend */
		uint32_t held;        /* kept until an exit was heard */
	};

	/* Types worth the airtime: messages, their ACKs and paths, logins. Never
	 * REQ (pollers), adverts or unknown types. */
	static bool appliesTo(const mesh::Packet* pkt);

	static bool isAuto(const NodePrefs& p) { return p.flood_retry_prefixes[0] == 'a'; }

	/* Does a copy that this repeater passed on count (not for auto)? */
	static bool counts(const NodePrefs& p, const uint8_t* hop, uint8_t hop_len);

	/* pkt was accepted for forwarding; its path is as received. */
	void noteForward(const NodePrefs& p, const mesh::Packet* pkt, uint32_t now_ms);

	/* A flood copy was received; a resend waits until no more come. True when that ends the watch on a flood whose
	 * resend is queued but not sent: the caller drops it from the queue. */
	bool noteHeard(const NodePrefs& p, const mesh::Packet* pkt, const uint8_t* self, uint32_t now_ms);

	/* pkt was transmitted; the next resend is due after wait_ms without a copy. */
	void noteSent(const mesh::Packet* pkt, uint32_t now_ms, uint32_t wait_ms);

	bool isWatched(const mesh::Packet* pkt) const { return find(pkt) >= 0; }

	/* A packet to send again now, or NULL. Valid until the next call; after
	 * queueing it the caller calls noteQueued(). Closes finished watches: without
	 * may_send (airtime budget low) all that are due. */
	const mesh::Packet* nextDue(const NodePrefs& p, uint32_t now_ms, bool may_send);
	void noteQueued(const mesh::Packet* pkt, uint32_t now_ms);
	/* Not queued (no free packet): ask again in wait_ms. */
	void postpone(const mesh::Packet* pkt, uint32_t now_ms, uint32_t wait_ms);

	/* A resend that stayed queued for UNSENT_MS, or NULL: the caller drops it from
	 * the queue. Call until NULL. */
	const mesh::Packet* nextStale(uint32_t now_ms);

	/* Until nextDue() or nextStale() has work, or mesh::MAINTENANCE_IDLE. */
	uint32_t msUntilNext(uint32_t now_ms) const;

	/* The same flood: type and payload, whatever its path. */
	static bool samePacket(const mesh::Packet* a, const mesh::Packet* b);

	void clear();
	void clearStats() { _stats = Stats(); }
	const Stats& stats() const { return _stats; }
	const ExitFinder& exitFinder() const { return _exit; }

private:
	enum State : uint8_t {
		FREE,
		UNSENT,     /* our forward is queued */
		LISTENING,  /* sent; at `at` it is sent again, or given up */
		QUEUED,     /* a resend is queued */
		OPEN,       /* an exit was just heard: send now */
		HELD,       /* silent so far: waits until `at` for an exit to be heard */
	};
	struct Slot {
		mesh::Packet pkt;    /* as transmitted, once sent */
		uint32_t at, wait;
		uint32_t until;      /* the end of holding */
		uint8_t path_len;    /* as received; the path itself stays in pkt */
		uint8_t resends, holds;
		uint16_t flood;      /* _floods when it was forwarded */
		ExitFinder::Mask have;  /* auto: neighbours known to have it */
		State state = FREE;
	};
	Slot _slots[SLOTS];
	Stats _stats = Stats();
	uint16_t _floods = 0;
	ExitFinder _exit;

	bool wanted(const NodePrefs& p, const Slot& s) const;
	bool hold(const NodePrefs& p, Slot& s, uint32_t now_ms);
	void releaseHeld(const NodePrefs& p, const mesh::Packet* heard, const uint8_t* self, uint32_t now_ms);
	int find(const mesh::Packet* pkt) const;
};

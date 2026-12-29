/*
 * SPDX-License-Identifier: MIT
 * FloodRetry - see FloodRetry.h.
 */

#include "FloodRetry.h"

#include <helpers/FloodRetryPrefs.h>
#include <mesh/Maintenance.h>
#include <string.h>

bool FloodRetry::appliesTo(const mesh::Packet* pkt)
{
	if (!pkt->isRouteFlood()) return false;
	switch (pkt->getPayloadType()) {
	case PAYLOAD_TYPE_RESPONSE:
	case PAYLOAD_TYPE_TXT_MSG:
	case PAYLOAD_TYPE_ACK:
	case PAYLOAD_TYPE_GRP_TXT:
	case PAYLOAD_TYPE_GRP_DATA:
	case PAYLOAD_TYPE_ANON_REQ:
	case PAYLOAD_TYPE_PATH:
		return true;
	default:
		return false;
	}
}

bool FloodRetry::counts(const NodePrefs& p, const uint8_t* hop, uint8_t hop_len)
{
	if (floodRetryListHas(p.flood_retry_ignore, hop, hop_len)) return false;
	return p.flood_retry_prefixes[0] == '\0' || floodRetryListHas(p.flood_retry_prefixes, hop, hop_len);
}

bool FloodRetry::samePacket(const mesh::Packet* a, const mesh::Packet* b)
{
	return a->getPayloadType() == b->getPayloadType() && a->payload_len == b->payload_len &&
	       memcmp(a->payload, b->payload, a->payload_len) == 0;
}

int FloodRetry::find(const mesh::Packet* pkt) const
{
	for (int i = 0; i < SLOTS; i++) {
		if (_slots[i].state != FREE && samePacket(&_slots[i].pkt, pkt)) return i;
	}
	return -1;
}

void FloodRetry::noteForward(const NodePrefs& p, const mesh::Packet* pkt, uint32_t now_ms)
{
	uint8_t hops = pkt->getPathHashCount();
	_floods++;
	if (p.flood_retry_count == 0 || hops > p.flood_retry_path || !appliesTo(pkt) || find(pkt) >= 0) return;

	/* With a list, a flood from a repeater that counts is already where it should get. */
	uint8_t len = pkt->getPathHashSize();
	bool listed = !isAuto(p) && (p.flood_retry_prefixes[0] != '\0' || p.flood_retry_ignore[0] != '\0');
	for (int h = 0; listed && h < hops; h++) {
		if (counts(p, &pkt->path[h * len], len)) return;
	}

	/* A free slot, else that of the flood held longest. */
	Slot* use = nullptr;
	for (Slot& s : _slots) {
		if (s.state == FREE) { use = &s; break; }
		if (s.state == HELD && (!use || (int32_t)(s.until - use->until) < 0)) use = &s;
	}
	if (use) {
		Slot& s = *use;
		if (s.state == HELD) _stats.unanswered++;
		s.pkt = *pkt;
		s.at = now_ms + UNSENT_MS;
		s.path_len = pkt->path_len;
		s.resends = 0;
		s.holds = 0;
		s.flood = _floods;
		s.have = isAuto(p) ? _exit.neighboursIn(pkt, 0) : 0;
		s.state = UNSENT;
		_stats.watched++;
	}
}

bool FloodRetry::noteHeard(const NodePrefs& p, const mesh::Packet* pkt, const uint8_t* self, uint32_t now_ms)
{
	if (p.flood_retry_count == 0) return false;
	if (isAuto(p)) {
		ExitFinder::Mask lost = _exit.noteCopy(pkt, self);
		if (lost) for (Slot& s : _slots) s.have &= ~lost;
	}
	releaseHeld(p, pkt, self, now_ms);
	int i = find(pkt);
	if (i < 0) return false;

	Slot& s = _slots[i];
	if (s.state == LISTENING) s.at = now_ms + s.wait;

	/* The hops this copy does not share with the path we got it by. */
	uint8_t len = pkt->getPathHashSize(), hops = pkt->getPathHashCount();
	uint8_t first = 0;
	while (first < hops && first < (s.path_len & 63) &&
	       memcmp(&pkt->path[first * len], &s.pkt.path[first * len], len) == 0) {
		first++;
	}

	if (isAuto(p)) {
		ExitFinder::Mask fresh = _exit.neighboursIn(pkt, first) & ~s.have;
		if (!fresh) return false;
		s.have |= fresh;
		/* While a resend is queued, what is heard still answers the one before. */
		int round = s.state == QUEUED ? s.resends - 1 : s.resends;
		if (len > 1 && s.holds == 0) {   /* a held one was sent at a good moment: no sample */
			int us = first;
			while (us < hops && memcmp(&pkt->path[us * len], self, len) != 0) us++;
			ExitFinder::Mask later = _exit.neighboursIn(pkt, us + 2);
			_exit.noteHeard(_exit.neighboursIn(pkt, us + 1) & ~later & fresh, fresh, round);
		}
		if (s.holds) {
			if (wanted(p, s)) return false;
			bool drop = s.state == QUEUED;
			_stats.heard++;
			s.state = FREE;
			return drop;
		}
		if (s.state != QUEUED || _exit.gain(s.have, s.resends) >= ExitFinder::MIN_GAIN) return false;
		s.resends--;
		s.at = now_ms + s.wait;
		s.state = LISTENING;
		return true;
	}

	bool out = false;
	for (int h = first; h < hops && !out; h++) {
		const uint8_t* hop = &pkt->path[h * len];
		out = memcmp(hop, self, len) != 0 && counts(p, hop, len);
	}
	if (!out) return false;
	bool queued = s.state == QUEUED;
	_stats.heard++;
	s.state = FREE;
	return queued;
}

void FloodRetry::noteSent(const mesh::Packet* pkt, uint32_t now_ms, uint32_t wait_ms)
{
	if (!pkt->isRouteFlood()) return;
	int i = find(pkt);
	if (i < 0) return;

	Slot& s = _slots[i];
	if (s.state == QUEUED) _stats.resent++;
	s.pkt = *pkt;
	s.wait = wait_ms;
	s.at = now_ms + wait_ms;
	s.state = LISTENING;
}

static bool isGroup(const mesh::Packet& pkt)
{
	uint8_t t = pkt.getPayloadType();
	return t == PAYLOAD_TYPE_GRP_TXT || t == PAYLOAD_TYPE_GRP_DATA;
}

static uint8_t maxResends(const NodePrefs& p, const mesh::Packet& pkt)
{
	return isGroup(pkt) || p.flood_retry_count < FloodRetry::MAX_PRIVATE ? p.flood_retry_count : FloodRetry::MAX_PRIVATE;
}

/* Is a held flood still worth sending? */
bool FloodRetry::wanted(const NodePrefs& p, const Slot& s) const
{
	return !isAuto(p) || _exit.gain(s.have, 1) >= HOLD_GAIN;
}

/* Keeps an unanswered channel message for the next time an exit is heard. */
bool FloodRetry::hold(const NodePrefs& p, Slot& s, uint32_t now_ms)
{
	bool listed = p.flood_retry_prefixes[0] != '\0' || p.flood_retry_ignore[0] != '\0';
	if (p.flood_retry_hold == 0 || !listed || !isGroup(s.pkt) || s.holds >= HOLD_TRIES || !wanted(p, s)) return false;
	if (s.holds == 0) {
		s.until = now_ms + p.flood_retry_hold * 60000u;
		_stats.held++;
	}
	if ((int32_t)(now_ms - s.until) >= 0) return false;
	s.holds++;
	s.at = s.until;
	s.state = HELD;
	return true;
}

/* A repeater was heard with another flood: the link to it is open. */
void FloodRetry::releaseHeld(const NodePrefs& p, const mesh::Packet* heard, const uint8_t* self, uint32_t now_ms)
{
	uint8_t hops = heard->getPathHashCount(), len = heard->getPathHashSize();
	if (hops == 0) return;
	const uint8_t* last = &heard->path[(hops - 1) * len];
	if (memcmp(last, self, len) == 0) return;
	for (Slot& s : _slots) {
		if (s.state != HELD || samePacket(&s.pkt, heard)) continue;
		if ((uint16_t)(_floods - s.flood) > HOLD_FLOODS) {
			s.state = FREE;
			_stats.unanswered++;
		} else if (isAuto(p) ? _exit.isOpening(heard, s.have, HOLD_GAIN) : counts(p, last, len)) {
			s.state = OPEN;
			s.at = now_ms + OPEN_MS;
		}
	}
}

const mesh::Packet* FloodRetry::nextStale(uint32_t now_ms)
{
	for (Slot& s : _slots) {
		if (s.state != QUEUED || (int32_t)(now_ms - s.at) < 0) continue;
		s.state = FREE;
		return &s.pkt;
	}
	return nullptr;
}

const mesh::Packet* FloodRetry::nextDue(const NodePrefs& p, uint32_t now_ms, bool may_send)
{
	for (Slot& s : _slots) {
		if (s.state == FREE || s.state == QUEUED || (int32_t)(now_ms - s.at) < 0) continue;
		if (s.state == OPEN && may_send) return &s.pkt;
		if (s.state == LISTENING) {
			bool more = may_send && s.holds == 0 && s.resends < maxResends(p, s.pkt);
			bool worth = !isAuto(p) || (s.holds ? wanted(p, s) : _exit.gain(s.have, s.resends + 1) >= ExitFinder::MIN_GAIN);
			if (more && worth) return &s.pkt;
			if (isAuto(p) && s.pkt.getPathHashSize() > 1 && s.holds == 0) _exit.noteSilent(s.have, s.resends);
			if (hold(p, s, now_ms)) continue;
			(worth ? _stats.unanswered : _stats.heard)++;
		} else if (s.state != UNSENT) {
			_stats.unanswered++;
		}
		s.state = FREE;
	}
	return nullptr;
}

void FloodRetry::noteQueued(const mesh::Packet* pkt, uint32_t now_ms)
{
	int i = find(pkt);
	if (i < 0) return;
	_slots[i].resends++;
	_slots[i].at = now_ms + UNSENT_MS;
	_slots[i].state = QUEUED;
}

void FloodRetry::postpone(const mesh::Packet* pkt, uint32_t now_ms, uint32_t wait_ms)
{
	int i = find(pkt);
	if (i >= 0) _slots[i].at = now_ms + wait_ms;
}

uint32_t FloodRetry::msUntilNext(uint32_t now_ms) const
{
	uint32_t next = mesh::MAINTENANCE_IDLE;
	for (const Slot& s : _slots) {
		if (s.state != FREE) next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now_ms, s.at));
	}
	return next;
}

void FloodRetry::clear()
{
	for (Slot& s : _slots) s.state = FREE;
}

/*
 * SPDX-License-Identifier: MIT
 * DirectRetry - see DirectRetry.h.
 */

#include "DirectRetry.h"

#include <mesh/Maintenance.h>
#include <string.h>

bool DirectRetry::appliesTo(const mesh::Packet* pkt)
{
	if (!pkt->isRouteDirect() || pkt->getPathHashCount() == 0) return false;
	switch (pkt->getPayloadType()) {
	case PAYLOAD_TYPE_REQ:
	case PAYLOAD_TYPE_RESPONSE:
	case PAYLOAD_TYPE_TXT_MSG:
	case PAYLOAD_TYPE_ACK:
	case PAYLOAD_TYPE_ANON_REQ:
	case PAYLOAD_TYPE_PATH:
		return true;
	default:
		return false;
	}
}

bool DirectRetry::samePacket(const mesh::Packet* a, const mesh::Packet* b)
{
	return a->isRouteDirect() && b->isRouteDirect() && a->getPayloadType() == b->getPayloadType() &&
	       a->payload_len == b->payload_len && memcmp(a->payload, b->payload, a->payload_len) == 0;
}

DirectRetry::Slot* DirectRetry::find(const mesh::Packet* pkt)
{
	for (Slot& s : _slots) {
		if (s.state != FREE && samePacket(&s.pkt, pkt)) return &s;
	}
	return nullptr;
}

void DirectRetry::noteSent(const mesh::Packet* pkt, uint8_t count, uint32_t now_ms, uint32_t wait_ms)
{
	if (count == 0 || !appliesTo(pkt)) return;
	Slot* s = find(pkt);
	if (s) {
		if (s->state == QUEUED) _stats.resent++;
	} else {
		for (Slot& f : _slots) if (f.state == FREE) { s = &f; break; }
		if (!s) return;
		s->pkt = *pkt;
		s->left = count;
		_stats.watched++;
	}
	s->at = now_ms + wait_ms;
	s->state = LISTENING;
}

bool DirectRetry::noteHeard(const mesh::Packet* pkt)
{
	Slot* s = pkt->isRouteDirect() ? find(pkt) : nullptr;
	/* As many hops left as ours: the one before us, sending it again. */
	if (!s || pkt->getPathHashCount() >= s->pkt.getPathHashCount()) return false;
	bool queued = s->state == QUEUED;
	s->state = FREE;
	_stats.heard++;
	return queued;
}

const mesh::Packet* DirectRetry::nextDue(uint32_t now_ms, bool may_send)
{
	for (Slot& s : _slots) {
		if (s.state != LISTENING || (int32_t)(now_ms - s.at) < 0) continue;
		if (s.left > 0 && may_send) return &s.pkt;
		s.state = FREE;
		_stats.unanswered++;
	}
	return nullptr;
}

void DirectRetry::noteQueued(const mesh::Packet* pkt, uint32_t now_ms)
{
	Slot* s = find(pkt);
	if (!s) return;
	s->left--;
	s->at = now_ms + STALE_MS;
	s->state = QUEUED;
}

void DirectRetry::giveUp(const mesh::Packet* pkt)
{
	Slot* s = find(pkt);
	if (!s) return;
	s->state = FREE;
	_stats.unanswered++;
}

const mesh::Packet* DirectRetry::nextStale(uint32_t now_ms)
{
	for (Slot& s : _slots) {
		if (s.state != QUEUED || (int32_t)(now_ms - s.at) < 0) continue;
		s.state = FREE;
		_stats.unanswered++;
		return &s.pkt;
	}
	return nullptr;
}

uint32_t DirectRetry::msUntilNext(uint32_t now_ms) const
{
	uint32_t next = mesh::MAINTENANCE_IDLE;
	for (const Slot& s : _slots) {
		if (s.state != FREE) next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now_ms, s.at));
	}
	return next;
}

void DirectRetry::clear()
{
	for (Slot& s : _slots) s.state = FREE;
}

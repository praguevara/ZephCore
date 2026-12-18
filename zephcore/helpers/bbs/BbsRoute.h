#pragma once

#include <stdint.h>
#include <string.h>

namespace bbs {

/* Only a subsequent B1 request can trigger rediscovery. Never replay a write. */
class DirectRequest {
	uint8_t peer[32]{};
	uint32_t route = 0, ack = 0, sent = 0, wait = 0;

public:
	void track(const uint8_t *key, uint32_t fp, uint32_t expected, uint32_t now, uint32_t timeout)
	{
		memcpy(peer, key, sizeof(peer));
		route = fp;
		ack = expected;
		sent = now;
		wait = timeout;
	}

	void confirmed(uint32_t received)
	{
		if (ack == received) ack = 0;
	}

	bool takeMiss(const uint8_t *key, uint32_t fp, uint32_t now)
	{
		if (!ack || memcmp(peer, key, sizeof(peer)) != 0 || (uint32_t)(now - sent) < wait) return false;
		ack = 0;
		return route == fp;
	}
};

} // namespace bbs

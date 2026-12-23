/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

namespace bbs {

/* The place a new peer takes: a free one, else that of the peer whose last message is oldest. Those
 * that never wrote (last_activity 0) go first, the one not heard for longest before the others. */
template <typename Peer> int peerSlot(const Peer* peers, int count)
{
	int slot = 0;
	for (int i = 0; i < count; i++) {
		if (!peers[i].valid) {
			return i;
		}
		const Peer& p = peers[i];
		const Peer& oldest = peers[slot];
		if (p.last_activity < oldest.last_activity ||
		    (p.last_activity == oldest.last_activity && p.last_heard < oldest.last_heard)) {
			slot = i;
		}
	}
	return slot;
}

} // namespace bbs

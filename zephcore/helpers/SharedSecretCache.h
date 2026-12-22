#pragma once

#include <stdint.h>
#include <mesh/Identity.h>

/* Shared secrets of recently used peers, least recently used entry replaced.
 * Keyed by the peer's public key and flushed when our own key changes, so an
 * entry never needs invalidating. The pointer returned is valid until the
 * next call. */
const uint8_t *sharedSecretFor(const mesh::LocalIdentity &self_id, const uint8_t *peer_pub_key);

/* Number of X25519 computations so far; host tests read it. */
#ifndef __ZEPHYR__
uint32_t sharedSecretComputations();
#endif

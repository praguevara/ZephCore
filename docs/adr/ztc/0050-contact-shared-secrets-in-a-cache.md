# ADR 0050 — Contact shared secrets live in a small cache

Status: accepted (2026-12-03).

## Context

Every companion contact slot (`ContactInfo`, ported from MeshCore) kept its X25519 shared secret, 32 B, and a
flag saying whether it had been computed: 33 of the 184 B of a slot. With 510 contacts that is about 16 KB of RAM
holding secrets of contacts the node rarely talks to. The secret is a pure function of our private key and the
contact's public key, and is never stored in `contacts3` or sent anywhere.

## Decision

- `helpers/SharedSecretCache` keeps the secrets of the last `CONFIG_ZEPHCORE_SECRET_CACHE_SIZE` peers (default
  16, 64 B each), keyed by the peer's public key, least recently used replaced. A miss computes X25519 as before.
- `ContactInfo::getSharedSecret` asks the cache; `shared_secret` and `shared_secret_valid` leave the struct, so a
  slot is 152 B. The places that cleared the flag no longer need to: an entry is keyed by the key it was computed
  for.
- The cache empties itself when our own public key changes (identity import or change), which the per-contact
  secrets did not do.
- The repeater and room server ACL (`ClientACL`, `ClientInfo`) is a separate struct whose secret is part of its
  file; it is not changed.

## Consequences

- 32 B of RAM per contact slot back, about 16 KB with 510 contacts, less about 1 KB for the cache.
- A message to or from a contact not in the cache costs one X25519 (milliseconds) on the main thread; a node
  talking to more than 16 peers in turn recomputes more often.
- The pointer `getSharedSecret` returns is valid until the next call; every caller uses it at once.
- On air, companion protocol and the `contacts3` format are unchanged.

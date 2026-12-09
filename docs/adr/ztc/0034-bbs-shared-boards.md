# ADR 0034 — Opt-in shared BBS boards over MeshCore

Status: proposed (2026-12-09).

## Context

The repeater BBS uses board and post numbers local to one device. Off-grid communities want users to post
at any reachable site and keep reading after an outage. LoRa airtime and flash bound how much history a
site can reconcile. See [ztc ADR 0033](0033-repeater-native-bbs.md).

## Decision

- Share explicitly created boards by a 128-bit random board ID. Keep local IDs for the chat and structured
  clients, and use each BBS's public key and a persistent board-local logical counter for post identities.
  Use the 32 greatest post identities ordered by counter then origin key. This makes bounded union
  deterministic without requiring synchronized wall clocks.
- Accept authenticated MeshCore requests and responses from explicitly configured peers for the same board.
  Sync v1 uses a 16-byte HMAC-SHA256 tag over the frame, packet type and both full keys, with BBS sync domain
  separation. A response must match a live request nonce. A peer can redistribute posts from other nodes.
  The assertion of a post's original BBS and author's alias is trusted from the direct peer.
- Compare a digest of the retained key list, page over descending keys when it differs, and pull missing
  posts. Validate and assemble at most two fragments before importing. A targeted discovery flood
  obtains a path when required. Reconciliation data uses direct routes. Each node rotates across links
  between request/response exchanges and keeps a separate low-priority origin budget of 0.1% of elapsed time.
- Atomically persist each shared board in its own versioned file. Report a successful local write after
  persistence. Keep local hiding and pinning in the same file. They do not affect sharing or retention.
  Store site-level enablement and the four peer-board assignments in `prefs.json`. Sync starts off.

## Consequences

There is no full history recovery. Long disconnections can outlast the 32-post window, and a complete
reconciliation over a slow LoRa preset can take a long time. Pins can age out. Revoking a peer prevents
future direct exchanges and does not retract delivered data. Normal BBS clients and private data stay
on their existing paths. Bulletins will need their own update and withdrawal semantics.

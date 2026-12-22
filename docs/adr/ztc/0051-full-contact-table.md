# ADR 0051 — Make room for MeshCore contacts on a full bridge

Status: accepted.

## Context

MeshCore companion-v1.17.1-2-g0679dbef, `src/helpers/BaseChatMesh.cpp`, refuses a new permanent contact on a full table with overwrite disabled. A bridge can fill that table with NodeInfo announcements.

## Decision

With overwrite disabled, only a new MeshCore contact can replace the least recently active eligible Meshtastic contact. A Meshtastic arrival leaves the full table unchanged, avoiding a flash write for every passing node. With overwrite enabled, both protocols prefer a Meshtastic victim before the existing fallback. Verify the derived peer key. Keep favourites, anonymous slots and recent room and BBS protections. Restoring contacts never evicts one.

## Consequences

The companion notifies the app of removal and clears pending ACKs for the reused slot. Direct Meshtastic messages update local activity. MeshCore contacts have no new age limit because an ACK or response can leave the modification time unchanged.

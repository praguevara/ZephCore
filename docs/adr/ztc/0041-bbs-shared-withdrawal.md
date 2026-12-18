# ztc ADR 0041 — Withdraw shared posts at their origin

## Decision

Store the full author key on the origin BBS. The author can withdraw from
that BBS with the standard delete command. Sync distributes a deletion
marker with the same logical sequence and origin key. It occupies the
post's retained slot, preventing an offline replica from restoring the
post during convergence. Site moderators continue to hide posts locally.

## Consequences

Markers travel through the trusted peers of ztc ADR 0034. The retained
window remains 32 entries per board. The origin protects its own posts
from incoming deletion markers. The peers need firmware with marker
support. Shared board files move to format 3, with no migration for
experimental files since the feature has no production data.

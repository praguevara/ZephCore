# ADR 0023 — A repeater can send a forwarded flood again, by a list or by what it learned

Status: proposed (2026-12-29). Off by default. Simulated and unit tested; not yet run on a radio.

## Context

Repeaters in an island (well connected to each other, one weak link to the rest) forward each flood once. When the
link drops it, the message stays inside. "Resend unless somebody passed it on" does not help: the local repeaters
always do. mikecarper's MeshCore fork (keymindCascade, aacd1c2) has `flood.retry` with lists of repeaters whose
copies count or do not. Upstream MeshCore has no resend of floods.

## Decision

- **D1.** `flood.retry.count`, `.path`, `.prefixes`, `.ignore`, named and meant as in that fork. Messages, ACKs, paths
  and logins; never requests or adverts. What a client waits for gets 2 resends at most, since it soon tries again.
- **D2.** A resend is due when no copy was heard for 1 s + 8 airtimes, so never into a flood still going round. It has
  the lowest priority, is only queued while over half of the airtime budget is left, and leaves the queue when it is
  no longer wanted or after 60 s.
- **D3.** `flood.retry.prefixes auto` (`helpers/ExitFinder`): for each neighbour the joint posterior of a (it gets floods
  without us), p (it hears a transmission of ours) and h (we hear it), on a grid of 294 points, from whether it was
  heard with our copy (and in which round), with another, or not. A dedupe table makes a repeater pass a flood on
  once, so its path shows where it got it. The chance that the next resend reaches it, times the repeaters only
  seen behind it, must come to one new repeater. One draw from the posterior decides (Thompson sampling), so a
  doubtful neighbour is still tried at times.
- **D4.** What is behind a neighbour that has the flood counts as reached only when a second such neighbour leads there.
- **D5.** `flood.retry.hold`: a channel message still unanswered is kept for some minutes and sent when an exit is heard
  with another flood, since a faded link stays faded for longer than the resends last. Ends after 60 floods, because
  repeaters forget a flood after 160 packets and would pass it on again.
- **D6.** `direct.retry.count` (`helpers/DirectRetry`): the same for routed packets, where the next hop is known and the
  echo is the packet with fewer hops left. The recipient itself passes nothing on, so the zero-hop send is not watched.
- **D7.** Tried and left out: a minimum SNR of what was heard before a held flood is sent. It saved resends and lost as
  much delivery (`tests/sim`): being heard at all is the news.
- **D8.** No pings: a node does not ask an exit whether the link is open. It learns from what it hears anyway
  (Pablo, 2026-12-29).
- **D9.** Build switches `ZEPHCORE_FLOOD_RETRY` and `ZEPHCORE_FLOOD_RETRY_AUTO`, both on for repeaters.

## Consequences

- Nothing changes on the air. A stock repeater ignores a flood it had and forwards one it missed.
- `tests/sim/flood_retry_sim.cpp` runs these classes in simulated meshes (SF8, fading, collisions, 10 % duty cycle).
  Its links are invented: read its numbers as comparisons, not as predictions.
- It helps floods out of the island only. For the way in, the other end of the link needs it too.
- `auto` learns nothing from paths with 1-byte hashes, keeps what it learned in RAM only, and does not help where the
  outside repeater never hears us.

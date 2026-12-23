# ztc ADR 0047 — BBS sync gives way to the rest of the mesh

Status: accepted (2026-12-19). Amends the timing of [ztc ADR 0034](0034-bbs-shared-boards.md).

## Context

Each link compared digests every 5 minutes and looked for an absent peer with a flood every 15. At SF7/62.5 kHz one
comparison (54 + 70 bytes) is 636 ms of a node's airtime, which its 0.1 % budget spaces over 636 s: a node with one
peer and nothing to send used the whole budget all day. Shared boards are not urgent. The 0.1 % budget limits one
node; it does not look at how loaded the channel is.

MeshCore has no server to server exchange to follow (`examples/simple_room_server`, room-server-v1.19.0): a room
only pushes posts to its logged-in clients, one every 1.2 s.

## Decision

- **One round per link every 180 minutes**, `mc.bbs.sync.interval` (15 to 1440, `prefs.json` `bbs.sync_min`). The
  next round is counted from the end of the last one, whether it succeeded, failed or was put off.
- **±10 % at random** on each wait, the repeater adverts' jitter ([ztc ADR 0048](0048-repeater-advert-intervals.md)).
  Two nodes that do not hear each other and collide at a common peer are unlikely to meet again in the next round.
- **One discovery flood per peer and window**, counted with the same wait, instead of a fixed 15 minutes.
- **The first round** starts 1 to 5 minutes after the BBS, the sync or a link is enabled: one minute fills the channel
  measurement, and the rest separates nodes that a power cut restarted together.
- **A round does not start on a busy channel.** Own plus heard airtime (both MeshCore and Meshtastic) over the last
  minute, `mt::ChannelUtil`, has to be under 10 %. Otherwise the link waits for its next window. Nothing is forced:
  on a channel that is always busy the boards do not sync, and `mc.bbs.sync.status` says `error=channel busy` and
  counts `deferred`.
- Answers to a peer and the rest of a round already started do not look at the channel. The 0.1 % budget is unchanged.
- **The answer to a discovery flood waits** until a forward of that flood by the asker's neighbours has ended: their
  LBT window plus the airtime of the forward, 490 ms at SF7/62.5 kHz CR 4/6 and 990 ms at SF8 CR 4/8, and never less
  than MeshCore's `SERVER_RESPONSE_DELAY` (300 ms, repeater-v1.19.0). At both presets every forward ends after 300 ms.

## Why 10 %

Computed, not measured on a real mesh. With random traffic at load G from nodes that do not hear us, a frame overlaps
another with probability 1 − e^(−2G). This is an upper bound: listen before talk and capture avoid part of it. A lost
frame ends the round and costs a whole window.

| Channel use | Frame overlapped | Comparison intact (2 frames) | One post intact (6 frames) |
|---:|---:|---:|---:|
| 5 % | 10 % | 82 % | 55 % |
| 10 % | 18 % | 67 % | 30 % |
| 25 % | 39 % | 37 % | 5 % |
| 40 % | 55 % | 20 % | 1 % |

Meshtastic's 25 % and 40 % gates would start rounds that mostly fail. At 5 % (3 s of the minute) one 134 byte flood
heard from six neighbours at SF7 (570 ms each) or from three at SF8 CR 4/8 (1295 ms) puts the round off. At 10 % it
takes eleven and five.

## Consequences

- Idle airtime with one peer at SF7/62.5 kHz CR 4/6 goes from 86 s to 5.1 s per node and day, and floods for an
  absent peer from 96 to 8. Delivery goes from minutes to about 1 h 45 min per hop, 3 h 33 min at worst, plus about
  three hours per lost or deferred round. Tables in [BBS_SYNC.md](../../zephtacore/BBS_SYNC.md).
- The measurement counts the frames this radio decodes. Other modulations, collisions and, in a build without
  Meshtastic, Meshtastic traffic are not seen.
- It is one sample of one minute: a burst at the wrong time costs a window.
- A single lost frame still costs the round. Retrying a request inside the round is left out.

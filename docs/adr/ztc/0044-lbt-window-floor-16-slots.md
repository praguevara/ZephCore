# ADR 0044 — The LBT slot window starts at 16 slots

Status: accepted (2026-12-18). Changes the floor of upstream's `LbtBackoff` (LLD 02 §20-§21) in the fork only.
Reported upstream as liquidraver/ZephCore#137.

## Context

Every MeshCore forward waits `Mesh::computeForwardDelay()`: one `getCADFailRetryDelay()` draw of
`slot * (1 + rnd % W)` counted from the end of the reception that carried it, with `slot` one 4-symbol CAD plus 3 ms
and `W = lbtBackoffSlots(est) = max(10, min(64, 2 * est + 2))`, 10 until the contention estimate warms up. Every
node that heard that reception counts from the same instant. Two that draw the same slot start their CAD within a
few milliseconds of each other, both read a clear channel and transmit together; a node that hears only those two
loses the packet. With two forwarders that is 1 draw in W, 10 % at the floor. MeshBench caught it (diamond and
route recovery, SF8/62.5 kHz, 9 common receptions, 1 tie, Bob decoded neither copy).

The same draw is used after every busy reading (`Dispatcher::checkSend()` rx-end, hold-peer, final gate, LBT
refusal) and by the dual-radio forwarder. Those retries are released by the same reception end as the forwards,
so they tie the same way; giving forwards a different window from retries would also change which of them goes
first. The floor is therefore changed for the shared draw, not for `computeForwardDelay()` alone. Our own floods
start with `getInitialFloodJitter()` (unchanged) and meet the window only after a busy channel. Meshtastic frames
draw their own windows (`mt::TxWindow`) and are only held by a MeshCore draw after a busy reading.

Upstream MeshCore (`examples/simple_repeater/MyMesh.cpp`, repeater-v1.14.1) draws a continuous 0..5t
(`t` = half an airtime) and defers while `isReceiving()`: about 2 % ties at about ten times our median wait.

## Decision

`LBT_BACKOFF_SLOTS` is 16 (`include/mesh/LbtBackoff.h`, fenced `ZTC`). `2 * est + 2` and the cap of 64 are
unchanged, so the window is `max(16, min(64, 2 * est + 2))`: it differs from upstream only while `est < 7`.
Every role and board takes it; there is no option.

Chosen inside the 16-20 slots the maintainer asked for:

| Window | 2 forwarders tie | 3 forwarders: first slot shared | 3: a node hearing two of them loses it | 3: all three tie |
|---|---|---|---|---|
| 10 (upstream) | 10.0 % | 14.5 % | 8.3 % | 1.0 % |
| **16** | **6.25 %** | **9.2 %** | **5.2 %** | **0.4 %** |
| 18 | 5.6 % | 8.2 % | 4.6 % | 0.3 % |
| 20 | 5.0 % | 7.4 % | 4.2 % | 0.3 % |

Exact for the first two columns, Monte Carlo (400 000 draws) for the last two; mutual hearing, every busy forwarder
draws again from the end of the frame it heard.

Added wait, median / p95 of one draw (ms), and median of the first of two draws:

| Preset | Slot | W=10 | W=16 | W=18 | W=20 |
|---|---|---|---|---|---|
| SF7 / 62.5 kHz | 12 | 60 / 120, 36 | 96 / 192, 60 | 108 / 216, 72 | 120 / 228, 72 |
| SF8 / 62.5 kHz | 20 | 100 / 200, 60 | 160 / 320, 100 | 180 / 360, 120 | 200 / 380, 120 |
| SF9 / 62.5 kHz | 36 | 180 / 360, 108 | 288 / 576, 180 | 324 / 648, 216 | 360 / 684, 216 |
| SF10 / 62.5 kHz | 69 | 345 / 690, 207 | 552 / 1104, 345 | 621 / 1242, 414 | 690 / 1311, 414 |
| SF11 / 62.5 kHz | 135 | 675 / 1350, 405 | 1080 / 2160, 675 | 1215 / 2430, 810 | 1350 / 2565, 810 |
| SF7 / 125 kHz | 8 | 40 / 80, 24 | 64 / 128, 40 | 72 / 144, 48 | 80 / 152, 48 |
| SF9 / 125 kHz | 20 | 100 / 200, 60 | 160 / 320, 100 | 180 / 360, 120 | 200 / 380, 120 |
| SF11 / 125 kHz | 69 | 345 / 690, 207 | 552 / 1104, 345 | 621 / 1242, 414 | 690 / 1311, 414 |
| SF7 / 250 kHz | 6 | 30 / 60, 18 | 48 / 96, 30 | 54 / 108, 36 | 60 / 114, 36 |
| SF11 / 250 kHz | 36 | 180 / 360, 108 | 288 / 576, 180 | 324 / 648, 216 | 360 / 684, 216 |

The preset that matters most is SF7 / 62.5 kHz (the Portugal preset, used by almost every node in Spain): slot
12 ms, so 16 slots means a draw of 12-192 ms instead of 12-120 ms, median 96 ms instead of 60 ms, p95 192 ms instead
of 120 ms, and the tie between two forwarders 6.25 % instead of 10 %. LLD 02 §20-§21 measured at this preset.

16 rather than 18 or 20:

- It takes the two-forwarder tie from 10 % to 6.25 %. 18 and 20 take off another 0.7 and 1.25 points for 1 and
  2 more slots of median wait at every preset (+12 / +24 ms at SF7/62.5 kHz, +135 / +270 ms at SF11/62.5 kHz).
- It keeps the busy-site measurements LLD 02 §20-§21 rest on. The only measured site (repeater A, SF7/62.5 kHz) ran
  at est 5.9-6.8, a window of 13-15 slots; the 15-slot confirmation run is the one §21 reports. a 16-slot window is 1-3
  slots wider there; 18 and 20 would be 3-7 wider, a window nobody measured. With 16 the median draw (102 ms at SF7/62.5 kHz)
  stays at the median measured gap between packets (97-125 ms, §20); with 20 it is past it (126 ms).
- 16 is the value §19 already simulated for two waiting nodes (6.3 %).
- Sites with `est >= 7` (window 16 and up) do not change.

## Consequences

- Forwards and retries after a busy channel wait 3 slots more in the median on a quiet or lightly shared channel
  (36 ms at SF7/62.5 kHz, 60 ms at SF8/62.5 kHz);
  `get txdelay` shows `win=16` there. The tie between two forwarders that heard the same packet falls to 1 in 16.
- It is a fork divergence in an upstream file (seam inventory in `docs/zephtacore/UPSTREAM_SYNC.md`); upstream's
  `UNIT-CONTENTION-003` pins 10 and is edited in place (`ZTC`), `ZTC-LBT-001`/`-002` pin 16 and the tie rates.
- Not measured on the air. MeshBench (RAK4631, SF8/62.5 kHz, diamond and route_recovery, 2026-12-18) reproduces
  the tie but cannot tell 10 % from 6 % in a handful of runs. Before (fork/dev): 10 runs, 1 diamond failure, 2
  same-slot transmits, both a forward against another node's own advert released by the same reception end. After:
  11 runs, 1 diamond failure, 1 same-slot transmit (Relay and Relay2 forwarding Alice 176/186 ms after the same
  end). Delays from a reception end to the transmit with nothing else on the air: before median 136-146 ms, after
  186-296 ms, inside the 10- and 16-slot windows apart from a few longer holds. An SF7 variant of the harness did not
  change the airtime the engine models, so it is not evidence for SF7.
- When upstream answers #137: if it changes the floor or the draw, take upstream's and drop this seam unless ours
  is still lower in ties at no compatibility cost; if it declines, re-justify 16 at the next sync with the busy-site
  numbers available then (ztc ADR 0031).

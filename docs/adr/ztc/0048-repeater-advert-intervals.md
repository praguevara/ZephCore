# ztc ADR 0048 — Repeater advert intervals: zero-hop every 3 h, flood every 24 h

Status: accepted (2026-12-19). Not tried on hardware.

## Context

A repeater fills its neighbour table only from repeater adverts heard at zero hops and from answers to
`discover.neighbors` (`RepeaterMesh::putNeighbour()`). The table is RAM only. The neighbour-aware forward slot (NADD,
PR #73) works only between repeaters that have each other in it.

Until now a repeater sent one zero-hop advert 10 s after boot, no periodic one (`advert.interval` 0) and a flood every
47 h. A repeater that reboots is known to its neighbours at once, but needs up to 47 h to know them again.

### What upstream does

- **MeshCore** (`main` `0ec90837`, 2026-12-19, `examples/simple_repeater/MyMesh.cpp`): flood every 47 h; zero-hop every
  2 min on a new install, switched off by the first saved setting (`CommonCLI::savePrefs()`). No jitter.
- The flood default was 12 h until May 2026: `40180b8f` (repeater) and `01500e55` (room server), PR #2608, "Set flood
  advert interval to 47h for new installs". **Neither the commits nor the PR give a reason**: the PR has no
  description, comments or review.
- The likely reason is in earlier threads by other people. PR #1217 (48 h, closed) argued that repeater flood adverts
  were about half of the traffic of medium and large meshes; maintainers answered that 12 h was a sensible default for
  small ones. Issue #1949 asks for randomised, low-traffic scheduling.
- **ZephCore** 1.19.1: 0 and 47 h for every server role (the sensor sets its flood to 0).

## Decision

1. The **repeater role** defaults to `advert.interval` 180 min and `flood.advert.interval` 24 h. The user chose both
   values. Room server, sensor, forwarder, observer and companion keep upstream's. The values are in
   `initNodePrefs()`, so `set <x> default` gives them too.
2. Each periodic advert is due at the interval **±10 %**, drawn anew for every advert (`helpers/AdvertJitter.h`).
   Without it, repeaters powered up together (a power cut) stay due at the same instant for days, apart only by boot
   time and crystal drift. Listen-before-talk separates the ones that hear each other, not the hidden ones. At ±10 % of
   3 h the adverts spread over 36 min. It applies to whatever interval the operator sets, on every build of
   `RepeaterMesh` (so the forwarder too).
3. **Installed nodes keep what they have.** `prefs.json` stores every field, default or not, so a stored 0 or 47 does
   not say whether the operator chose it. They are not migrated: a repeater silenced on purpose stays silent. To adopt
   the new values: `set advert.interval default` and `set flood.advert.interval default`.

The flood runs against upstream's direction and doubles that traffic (×1.96). It is not what fills the neighbour tables:
the zero-hop advert is.

## Airtime

Calculated with `LoRaRadio::estAirtime()`'s formula, for a 125-byte advert (position and a 12-character name; the
largest is 134 bytes, 5 % more). A day has 7 or 8 zero-hop adverts and 1 flood; a flood also re-arms the zero-hop timer.

| Preset (62.5 kHz) | One advert | Own transmissions a day, before → now | Each relay, per repeater it relays, before → now |
|---|---|---|---|
| SF7 CR 4/6 | 545 ms | 0.28 s → 4.4-4.9 s | 0.28 s → 0.56 s |
| SF8 CR 4/5 | 837 ms | 0.43 s → 6.7-7.5 s | 0.44 s → 0.86 s |
| SF8 CR 4/8 | 1230 ms | 0.63 s → 9.8-11.1 s | 0.64 s → 1.26 s |

With 20 repeaters in range of each other, all relaying everything once, the channel carries per day:

| Preset | Zero-hop (new) | Floods, before → now | Total, before → now |
|---|---|---|---|
| SF7 CR 4/6 | 76-87 s | 114 s → 223 s | 0.13 % → 0.35-0.36 % |
| SF8 CR 4/5 | 117-134 s | 175 s → 343 s | 0.20 % → 0.53-0.55 % |
| SF8 CR 4/8 | 172-197 s | 258 s → 505 s | 0.30 % → 0.78-0.81 % |

Zero-hop adverts grow with the number of repeaters, floods with its square.

## Consequences

- After a reboot a repeater knows its neighbours that run these defaults within 3.3 h, if it hears their advert. Until
  operators adopt the values, installed neighbours still take up to 47 h.
- The virtual room and the BBS advert 30 s and 60 s after each periodic advert of their repeater, so with both on the
  own transmissions above triple.
- `mc.fw.gap` (off by default) counts any verified advert. On a neighbour that sets it, the zero-hop advert opens the
  gap and a flood advert inside it is not relayed. A gap of 198 min or more always blocks the floods of a direct
  neighbour on these defaults. Not changed here.
- The boot advert is unchanged: zero-hop, 10 s after boot, the same for every server role and not jittered.
- `savePrefs()` clears an `advert.interval` under 60 min (upstream's 2-minute install default); 180 is above it and
  inside the 60-240 range of `set advert.interval`.

# ZephtaCore

ZephCore with a Meshtastic bridge: one radio hears and speaks MeshCore and Meshtastic. The MeshCore app
is the client. The project is preparing a **public beta**. See [Verification](#verification).

## What works

| Feature | How |
| --- | --- |
| Meshtastic channels in the MeshCore app | A group channel named `#mt-<name>` (lower case) whose secret is derived from that name, like any `#` channel. The Meshtastic key and the exact name are kept by the node (`mt.channel.add`, ztc ADR 0015). |
| Receive text | Text heard on a Meshtastic channel reaches the app as a channel message, `<sender>: <text>`. |
| Send text | A message the app sends on a `#mt-` channel leaves as a Meshtastic broadcast. |
| Repeats heard | When a Meshtastic node repeats a text we sent, the app gets the same message as a MeshCore group packet, which it counts as a heard repeat. The packet carries the repeater's `relay_node` byte as a 1-byte path, so each repeater is one heard (up to 8 per text). Incoming texts carry their real hop count (`hop_start - hop_limit`). The last 3 sent texts are kept for this. |
| Replies | A reply written in the app (`@[name] text`) leaves as a Meshtastic text with `reply_id` set to the newest text by that name, tag dropped. A Meshtastic reply or reaction reaches the app as `@[name] text`, `name` being the author of the answered text. Authors are known for the last 8 texts on `#mt-` channels (ours included); older targets lose the tag on the way in and leave the reply unlinked on the way out. |
| Direct messages | A message to a Meshtastic contact leaves as a Meshtastic PKI message (X25519 with the node's key, AES-256-CCM, channel 0), as Meshtastic 2.5+ nodes expect. It needs the node's public key, learned from its NodeInfo; without it the app gets an error. A PKI message addressed to us reaches the app as a message of that contact, and is answered with an ACK when it asks for one. A direct message heard again is acknowledged again without being delivered twice, and an ACK that itself asks for confirmation is answered once at zero hops, as a Meshtastic node expects. Our messages ask for an ACK: when the node answers (by PKI or on a shared channel, from that node only), the app gets the confirmation, and times out after 20 s otherwise. |
| Node keys | A companion keeps the public key of a node in that node's contact, written once per node; keys of nodes that are not contacts yet are held in memory only. A node that later sends another key keeps the first, as Meshtastic does; removing the contact in the app drops its key. Our own key is derived from the node identity and goes out in our NodeInfo. A repeater has a key too, and keeps the keys of up to 120 nodes in `/lfs/repeater/mtkeys`; when full, the 15 learned longest ago of nodes not heard in 2 hours make room; it acknowledges a direct message to it, as an official router does (ztc ADR 0023). |
| Exchanging keys | Marking a Meshtastic contact as favourite, when it still has no name or no key, sends it our NodeInfo with `want_response`, once. A NodeInfo that asks for ours, to us or to everyone (an app's "request user info"), is answered as Meshtastic's own firmware answers it (ztc ADR 0022): not when that node had already asked in the last 12 hours, every request restarting the 12 hours, not within 30 minutes of our last NodeInfo, and not with the channel busy 40 % of the last minute. A node that answers `PKI_UNKNOWN_PUBKEY` gets our NodeInfo, at most one a minute for all nodes together. A message for us that asks for an ACK and does not open is answered, once, with a NAK as Meshtastic's firmware answers it (ztc ADR 0023): `PKI_UNKNOWN_PUBKEY` when we do not hold the sender's key, so it sends us its NodeInfo, and `NO_CHANNEL` otherwise. |
| Nodes in the contact list | A NodeInfo with a name and a public key creates a contact `<long name> (MT)`, and so does a direct text we can open (`!<node number> (MT)`); a Position does not. |
| Nodes on the map | Position packets set the coordinates of a node that is already a contact. |
| Our name on Meshtastic | A NodeInfo is broadcast 30 s after boot, then at the `mt.nodeinfo.interval` setting (12 h), on the first Meshtastic channel, unless one of ours went out in the last 30 minutes or the channel is busy (ztc ADR 0022). |
| Traceroute | A Meshtastic traceroute to the node is answered, and one it repeats carries the node and the SNR it heard it at, as on an official node (ztc ADR 0024). `mt.trace <node>` starts one, by node number, its last 4 hex digits or `@[contact]`; the route comes back to the console and the v-contact chat (ztc ADR 0027). |
| Our position on Meshtastic | While the app shares the location in adverts, that position goes out after each NodeInfo, and an app's "request position" is answered with it, at most once every 3 minutes; without it the request gets a `NO_RESPONSE` NAK at once, as on an official node (ztc ADR 0025). |
| Repeat Meshtastic floods | `mt.relay off\|essential\|all` (default `off` on the companion): repeats frames with `hop_limit` lowered, with the role's timing; same settings and code as the repeater. `essential` (default on the repeater): text, direct messages, ACKs, NodeInfo, traceroute and position, on every channel including those without a key. `all` adds telemetry and the other ports. |

MeshCore behaves as before. A frame that does not decrypt on one of our Meshtastic channels is handled as MeshCore.

## Build

Companion role, SX126x, LR1110 and LR2021 boards. The feature is `CONFIG_ZEPHTACORE_MESHTASTIC`, set by a config fragment:

```bash
west build -b wio_tracker_l1 zephcore --pristine -- -DEXTRA_CONF_FILE="boards/common/zephtacore.conf"
```

Repeating is the `mt.relay` setting (see `docs/CLI_commands.md`), not a build option. `CONFIG_ZEPHTACORE_MT_HOP_LIMIT`
is the default of `mt.hops`, the hop limit of the frames we originate: 3 as in Meshtastic, and 7 in
`boards/common/zephtacore.conf`, with the network of its default channels. A reply we send (an ACK, our NodeInfo)
uses the hops its request spent plus two instead, never above this limit, as Meshtastic does.

SX127x boards build, but cannot pick the sync word per frame, so Meshtastic is neither heard nor sent there.
On LR1110 and LR2021 the sync word is the 8-bit LoRa word: MeshCore `0x12`, Meshtastic `0x2B`, hybrid receive `0x22`
(Meshtastic's high nibble, MeshCore's low one). On a T1000-E (LR1110) a strong frame whose low nibble differs from
the receive word ends in a header error, while weak ones pass: with meshtacore's `0x1B` every nearby MeshCore node was
lost (0 of 24 adverts at -29 dBm) and only farther ones, repeated, were heard. `0x22` keeps MeshCore at every level and
hears only weak Meshtastic. Measured again on 1.19.0-ztc.1 (2026-12-17, ThinkNode M1 next to the T1000-E, MeshCore at
-33 dBm): 6 of 6 MeshCore adverts and 0 of 6 Meshtastic texts received. Measured on the LR1110 only; the LR2021 takes the same word unmeasured. The driver applies it at the next RX or TX start.
The LR2021 side detectors (other SFs) use the same word as the main detector.

## Defaults

With `CONFIG_ZEPHTACORE_MESHTASTIC` a fresh device starts on meshtacore's `custom_sfnarrow_default` preset:
869.618 MHz, BW 62.5 kHz, SF 7, CR 4/6, 22 dBm (CR 4/5 without the feature; the rest is ZephCore's own default).
On the first boot of a firmware with a new defaults revision (`CompanionMesh::MT_DEFAULTS_REV`, kept in `prefs.json` as
`mt.dr`) it adds the channels that are missing, by name. The Meshtastic ones come from
`CONFIG_ZEPHTACORE_DEFAULT_CHANNELS` (`name:psk_index`, comma separated; `boards/common/zephtacore.conf` sets the
meshtacore community matrix, the Kconfig default is `SFNarrow`, `Test` and `Bots`):

| Channel | Key |
| --- | --- |
| `Public` | MeshCore public key (as in ZephCore) |
| `SFNarrow`, `Catalunya`, `Barcelona` (slots `#mt-sfnarrow`, ...) | Meshtastic default key (PSK `AQ==`) |
| `Test`, `Bots` (slots `#mt-test`, `#mt-bots`) | default key + 1 (PSK `Ag==`) |
| `#test`, `#bot` | MeshCore hashtag channels (first 16 bytes of SHA256 of the name) |

meshtacore's `MC:Public`, `MC:#test` and `MC:#bot` are bridged names there; here those are native MeshCore
channels. A channel you delete does not come back on later boots or on a reflash of the same revision; it comes back
only when a firmware raises the revision. Existing channels and radio settings are never changed.

## Use

1. Check the node's radio (frequency, bandwidth, SF, CR): it must have the **same values the Meshtastic network uses**.
   The sync word is the only thing that separates the two networks; everything else must match.
   For SFNarrow (as in meshtacore's `custom_sfnarrow_default`): 869.618 MHz, BW 62.5 kHz, SF 7, CR 4/6.
   Any SF works: Meshtastic frames carry 16 preamble symbols, so with the bridge on, the RX duty-cycle window is
   sized for 16 (at SF 8 and below that leaves no sleep budget, so the radio listens continuously).
2. Add the Meshtastic channel from the node's USB text console (or any front end of the companion CLI), not from
   the app: `mt.channel.add SFNarrow` (default key), `mt.channel.add Test Ag==` (the key as Meshtastic
   shows it: `AQ==` is the default key, `Ag==` its variant 2, 16 or 32 bytes in base64 a key of your own). The app then
   lists a channel `#mt-sfnarrow`. `mt.channel` lists them and `mt.channel.remove <name>` deletes one.
   Channels that share a key no longer merge in the app, because each slot has its own secret. A new channel in
   the official Meshtastic app gets a 32 byte (AES-256) key: paste it as the app shows it.
3. Send and receive on that channel. A Meshtastic node appears as a contact when its NodeInfo carries a name
   and a public key, or when it sends us a direct text; a Position heard before that does not take a contact slot.

## Limits

- Channels use the AES-CTR channel cipher (AES-128 or AES-256) only: no AEAD channels. Direct messages use PKI.
- A PKI message from a node whose key we do not hold is not opened (it is lost; our `PKI_UNKNOWN_PUBKEY` NAK gets the key for the next one). No ACK proof, no admin messages. An ACK is trusted by packet id and sender, without Meshtastic's ACK proof.
- A frame heard again is told from a new one by a table of the last 64 `(sender, packet id)` pairs, as Meshtastic does with its recent packets. A frame captured and replayed after 64 other frames have passed is delivered again; a direct message is acknowledged again.
- PKI is used for text only (not NodeInfo, Position or routing, as in Meshtastic), except our ACKs, which are PKI too.
- A frame we send on a channel is at most 184 bytes (MeshCore's payload limit), about 164 characters of text. A
direct message uses the full 255 the air allows, about 224 characters, whether it fits the payload or not. A frame we
repeat can be up to 255: the bytes past the 184th wait in one of `CONFIG_ZEPHTACORE_FOREIGN_TAIL_SLOTS` slots of 71
bytes (4 by default).
- A text encrypted with a channel key but addressed to one node is not a channel message: it is dropped, in the
companion and in the repeater, instead of being shown or answered in public.
- Our position goes out at full precision, as MeshCore adverts carry it: no per-channel precision.
- Text sent from the device UI (joystick) still goes out as MeshCore; only app messages are bridged.
- A repeated frame waits as a Meshtastic client does: 16 slots left to routers, then a random slot in a window of
  2^3 to 2^8 slots chosen by the SNR it was heard at (fainter: smaller window). After every frame heard or sent it draws
  that wait again, as Meshtastic does, and a duplicate never cancels it.
  Why: [CAD.md](CAD.md).
- Frames we send to Meshtastic carry Meshtastic's 16-symbol preamble whatever the SF (SX126x, LR11xx, LR20xx).
- The ping bot (`mc.ping.*`, `mt.ping.*`, off until a command is chosen) is in the companion and the repeater, on the fixed channels `#bot` (MeshCore) and `Bots` (Meshtastic). It reports hops, SNR and the route: all of it in MeshCore, only the last relay in Meshtastic, which carries just that. The frequency error meshtacore's `PPING` adds is not available per packet in ZephCore's radio drivers yet. See [CLI_commands.md](../CLI_commands.md).
- The contact list holds Meshtastic nodes as ordinary contacts, so they count against `CONFIG_ZEPHCORE_MAX_CONTACTS`.
  Only a NodeInfo with a name and a key, or a direct text we can open, adds one: the table is not spent on nodes heard only through a position.
  A node whose firmware predates Meshtastic 2.5 sends no key, so it stays out of the contact list (and out of the
  map) and its channel texts show as `!<node number>`.

## How it works

```
radio RX (hybrid sync 0x14B4) -> Dispatcher::checkRecv
    -> CompanionMesh::onRecvForeign -> mt::Bridge::handleFrame
          decrypts on our Meshtastic channels (hash, AES-CTR, protobuf Data)
          yes: text / NodeInfo / Position -> app, optional relay, frame consumed
          no : MeshCore parser, as before
          channel 0 to us: PKI, opened with the sender's key -> direct text to the app, ACK if asked
app message on a #mt- channel -> mt::Bridge::buildText -> Dispatcher::sendForeign
app message to a Meshtastic contact -> mt::Bridge::buildDirectText (PKI) -> same TX queue
    -> normal TX queue (LBT, duty cycle) -> LoRaRadio writes sync 0x24B4 for the frame
(a retry of a direct message, same timestamp and attempt > 0, takes the packet id of the first try from the last four
direct messages sent to that contact, so the node's ACK still answers the code the app holds and a node that has the
frame drops the copy)
```

| Piece | File |
| --- | --- |
| Frame header, AES-CTR, protobuf Data/Position/User | `zephcore/helpers/meshtastic/MtWire.*` |
| Channels, dedupe, delivery, relay, frame builders | `zephcore/helpers/meshtastic/MtBridge.*` |
| PKI: X25519, shared key, AES-CCM seal/open | `zephcore/helpers/meshtastic/MtPki.*` |
| Companion glue (channels, contacts, keys, app commands) | `zephcore/app/CompanionMeshtastic.cpp` |
| Ping bot: trigger, route, answer, `z.*ping.*` commands | `zephcore/helpers/PingBot.h` (companion: `CompanionMesh::pingReply`; repeater: `RepeaterMesh::onGroupDataRecv`, `mtPing`) |
| Node key file | `ZephyrDataStore::getMtKey/putMtKey/removeMtKey` (`zephcore/adapters/datastore`) |
| RX hook and foreign TX frames | `Dispatcher::onRecvForeign`, `Dispatcher::sendForeign`, `Packet::isForeign` |
| Sync word per frame | `LoRaRadio::applySyncWords`, `sx126x_set_sync_words` in `patches/zephyr/0003-lora-sx126x-native.patch`, `lr11xx_set_sync_words`, `lr20xx_set_sync_words` |

SX126x sync word registers: Meshtastic `0x2B` is `0x24B4`, MeshCore `0x12` is `0x1424`, hybrid receive `0x14B4`
(first nibble from one, second from the other). The value is taken from Meshtacore, which measured it on a
ThinkNode M1; it is a bench value, not a datasheet guarantee.

The driver keeps one sync word for RX and one for TX and programs each when it enters that direction: the
receive word on every RX start from rest, the transmit word once LBT has passed. Setting them touches no
hardware, so a duty-cycled receiver is never woken out of its cycle, and RX never runs on the word of the frame
last sent.

A Meshtastic node's contact key is the Ed25519 public key of a keypair seeded from
`SHA256("zt-mtnode" || secret || node)`, where `secret` is `SHA256("zt-mtnode-secret" || our private key)`: no other
node can derive the private half and sign MeshCore traffic as that contact. The keys change with the node's identity.
The node number is kept in the contact's `sync_since` field, and a contact counts as Meshtastic only if the key
derived from it matches.

## Repeater

The repeater role builds with the same `CONFIG_ZEPHTACORE_MESHTASTIC` (`boards/common/repeater.conf;boards/common/zephtacore.conf`).
It holds one channel, the primary (default `SFNarrow`, the companion's own first channel, named once in `MT_DEFAULT_CHANNEL`), because Meshtastic sends NodeInfo, position and telemetry on it.
Settings live under `mt.` in the CLI and in `prefs.json` `mt{}` (see `docs/CLI_commands.md`).

| Piece | Where |
| --- | --- |
| Repeater glue (RX hook, NodeInfo, position, telemetry, `mt.` commands) | `zephcore/app/RepeaterMeshtastic.cpp` |
| What companion and repeater share: hearing a frame, repeating it with the role's timing, backing off on an echo, our own frames, AES, self identity | `zephcore/app/MtRelayPort.h/.cpp` |
| Settings, command parser, defaults | `zephcore/helpers/meshtastic/MtConfig.h/.cpp` |
| What `essential` repeats | `mt::relayClassOf` in `MtPolicy.h` |
| Receive limits `mc.fw.*` and `mt.fw.*`: types dropped, one advert or NodeInfo per node per window, a ceiling of frames a minute per neighbouring repeater | `zephcore/helpers/McFirewall.h` (shared core and commands); MeshCore: `RepeaterMesh::filterRecvFloodPacket`; Meshtastic: `mt::Screen` in `MtBridge.h`, `mt::FwScreen` in `MtFirewall.h` |
| Reception statistics `mc.hopstats`, `mt.hopstats`, `mc.relays`, `mt.relays` | `zephcore/helpers/RxStats.h`; fed by `RepeaterMesh::onRecvPacket` and `onRecvForeign` |
| Zero hop: when a repeat keeps its `hop_limit` (ztc ADR 0016) | `mt::ZeroHop` in `MtZeroHop.h`, applied in `MtRelayPort::onFrame` |
| MeshCore or Meshtastic when no key opens a frame | `mt::looksLikeMeshCore` in `MtDiscriminate.h`. While `mt.enable` is on, a frame that no channel of ours opens and that is not shaped like MeshCore never reaches the MeshCore parser (`MtRelayPort::unopened`); with it off every frame is MeshCore's |
| Shared foreign-frame relay | `Mesh::relayForeign`, `moveForeignWindow`, `Dispatcher::recontend` |

The receiver is hybrid while `mt.enable` is on (`LoRaRadio::setMtListen`); with it off, and on every role without Meshtastic, it listens with MeshCore's sync word alone, as upstream does. A hybrid receiver does not report the sync word a frame came in on. A frame that none of our channels opens is told
from MeshCore by its shape: it must parse as MeshCore, its payload must be whole 16-byte AES blocks after the fixed part,
and its Meshtastic `to`/`from` must not be our node number (the check meshtacore uses). A real MeshCore frame always passes;
about one Meshtastic frame in fifty does by chance and is handled as MeshCore, as it was before this feature.

Timing follows Meshtastic's `getTxDelayMsecWeighted`: `client` and `repeater` wait 16 slots plus a random slot in a window set
by the SNR; `router` waits a random slot of the first 2 x cw, before any client; `router_late` waits like a client and, once
it hears another node repeat the frame, goes after the worst case of that window. Every queued frame draws its wait again after
each frame heard or sent. No role drops a repeat because another node sent it first. A ping bot's reply uses the client window,
because several bots answer the same message at once. See [ztc ADR 0019](../adr/ztc/0019-recontention-after-a-busy-channel.md).

Next hop (Meshtastic 2.6+): a frame is repeated when it names no next hop or names this node (the last byte of its node
number), has hops left, and is neither ours nor for us alone. The repeat clears `next_hop` (this node keeps no routes, so it
floods on) and sets `relay_node`. A frame first heard while it named another node is repeated if it comes again as a flood
fallback, and the originator sending a frame again (`hop_start == hop_limit`, nobody ACKed) is repeated again, once per retry.
A repeat heard from another repeater is not dropped if that repeater named this node.

Our NodeInfo, our position and our device metrics (when enabled) go out on the primary channel only. The position is the MeshCore one (`set lat` / `set lon`), sent after each NodeInfo while `advert.loc` is not `none`. Name, identity, radio parameters and `repeat` stay MeshCore's; `mt.relay` is Meshtastic's own switch, independent of `repeat`.

Companion and repeater keep one copy of the settings (`mt::RepeaterPrefs`), of the `mt.` commands (`CommonCLI::handleMtCmd`),
of `prefs.json` `mt{}`, and of the timers and beacons (`MtRelayPort::apply/arm/tick`). The role supplies only what it has:
the repeater its channel, position and metrics (`MtRelayPort::Source`), the companion its channels.

Size: the repeater grows by 12.7 KB of flash and 1.2 KB of RAM (`wio_tracker_l1`, 289832 vs 277168 B and 85148 vs 83932 B);
the companion with the feature is 488772 B of flash and 228640 B of RAM (`wio_tracker_l1`, 87 % of RAM).
What has run on hardware is in the table below.

## Verification

Maintainer hardware testing with the Catalonia network preset has covered GAT562, Heltec V3, Heltec V4,
Heltec T114, ThinkNode M1, ProMicro and SenseCAP T1000-E across several roles. The ThinkNode M1 has a
dedicated dashboard. Very strong Meshtastic signals can cause packet loss on the T1000-E.
The table records individual bench and build checks.

| Check | Result |
| --- | --- |
| Host tests (`python3 tests/run.py run`) | 501 pass on 1.18.3-ztc.1: AES against FIPS-197, channel hash (LongFast = 0x08, SFNarrow = 0x20), CTR keystream layout, protobuf golden bytes, bridge round trips, relay, rebroadcast timing, relay hash, false-positive bound, Dispatcher RX hook and foreign TX, PKI frames, foreign repeats in `Mesh` |
| Field numbers and nonce layout | Read against `mesh.proto` and `CryptoEngine.cpp` of the Meshtastic firmware |
| Firmware build `wio_tracker_l1` (SX1262) | OK. Flash +4.6 KB (476724 vs 472084 B), RAM +1.3 KB (227168 vs 225824 B) |
| Firmware builds `rak4631` (SX1262), companion and repeater with Meshtastic, and `wio_tracker_l1` companion | OK. Companion flash 449444 B and RAM 220264 B on `rak4631`; repeater flash 304360 B and RAM 86948 B; `wio_tracker_l1` companion flash 508264 B and RAM 230056 B. Run in CI as compile-only steps |
| Firmware build `t1000_e` (LR1110) | OK. Companion with Meshtastic: flash 413284 B, RAM 222376 B (85 %); without it: flash 385556 B, RAM 218024 B |
| Firmware build `promicro_lr2021` (LR2021) | OK. Flash 383532 B |
| Firmware build `wio_tracker_l1` repeater, feature off | OK |
| SX126x patch | Applies to the pinned Zephyr (`add26c03`) |
| Receive limits and reception statistics (repeater) | Host tests (`UNIT-FW-*`, `UNIT-RX-*`) and builds of `wio_tracker_l1` as repeater with and without Meshtastic and as companion. Not run on hardware |
| **Recorded radio measurements** | ThinkNode M1 (SX1262, hybrid `0x14B4`) hears nearby MeshCore and Meshtastic frames. T1000-E (LR1110, hybrid `0x22`) hears nearby MeshCore again; whether `0x22` loses weak MeshCore frames is open. Not done: text and direct messages exchanged with a Meshtastic node and its app, frames over 184 bytes, echo backoff, any LR2021 board, and a loss measurement against a build without the feature |

First on-air checks, in order: (1) a Meshtastic node on the same frequency, bandwidth, SF and CR sends text on
`SFNarrow`: it must show in the app; (2) the app sends on `#mt-sfnarrow`: the Meshtastic node must show it;
(3) MeshCore traffic still arrives with the hybrid register on; (4) a NodeInfo with name and key makes a contact, and a
Position then puts it on the map; (5) loss of MeshCore and Meshtastic frames against a build without the feature.

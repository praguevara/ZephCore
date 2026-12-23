# ZephtaCore Architecture Decision Records

Fork-specific ADRs for ZephtaCore. Upstream ZephCore ADRs live in [../README.md](../README.md) (`0001`–`0016`+), untouched so upstream syncs never collide on ADR numbers.

| # | Decision |
|---|---|
| [0012](0012-meshtastic-pki-direct-messages.md) | Meshtastic PKI direct messages, key derived from identity, node keys in `mtkeys` (companion storage replaced by 0032) |
| [0013](0013-meshtastic-settings-in-prefs-json.md) | Meshtastic settings in `prefs.json` `mt{}`, only in builds with the bridge |
| [0014](0014-cli-z-namespace.md) | Original `z.` CLI namespace (superseded by ADR 0026) |
| [0015](0015-meshtastic-channels-by-command.md) | Meshtastic channels by command, shown to the app as `#mt-<name>` hashtag channels |
| [0016](0016-meshtastic-zero-hop-and-roles.md) | Zero hop between fixed Meshtastic neighbours; `client_base` repeater, `client_mute` companion |
| [0017](0017-low-battery-auto-shutdown-with-battery-wake.md) | Low-battery auto-shutdown with LPCOMP battery wake (`zc.autoshutdown`) |
| [0018](0018-lora-headers-without-a-valid-crc.md) | Failed LoRa header CRC in SX126x, LR1110, and LR2021 drivers (not SX127x) |
| [0019](0019-recontention-after-a-busy-channel.md) | Re-contention after a busy channel; since 1.18.3 Meshtastic frames only, MeshCore follows upstream LBT |
| [0020](0020-fork-version-scheme.md) | Fork version scheme (`<upstream-base>-ztc.<n>`) within the 20-byte `PACKET_DEVICE_INFO` field |
| [0021](0021-rescue-copy-in-settings-nvs.md) | Repeater/room server rescue copy of identity, `prefs.json`, and regions in settings NVS |
| [0022](0022-meshtastic-nodeinfo-as-the-official-firmware.md) | Meshtastic NodeInfo requests/replies matching official NodeInfoModule timeouts |
| [0023](0023-meshtastic-keys-acks-and-naks-as-the-official-firmware.md) | Repeater Meshtastic PKI keys, ACKs, and NAKs matching official ReliableRouter |
| [0024](0024-meshtastic-traceroute-as-the-official-firmware.md) | Answering and hop-marking Meshtastic traceroutes as TraceRouteModule |
| [0025](0025-meshtastic-position-requests-as-the-official-firmware.md) | Answering Meshtastic position requests with MeshCore advert position as PositionModule |
| [0026](0026-protocol-cli-namespaces.md) | Protocol CLI namespaces (`mt.*`, `mc.*` with `mc.room.*`, `zc.*`) |
| [0027](0027-meshtastic-traceroute-of-our-own.md) | Starting an active Meshtastic traceroute with `mt.trace` |
| [0028](0028-meshtastic-origin-window-from-channel-utilisation.md) | Own Meshtastic frame contention window sized from Meshtastic channel utilisation alone |
| [0030](0030-offline-queue-in-bytes.md) | Companion offline message queue sized in bytes (128 full frames default) |
| [0031](0031-upstream-sync-and-fork-seams.md) | Upstream sync workflow, Thin-Seam & Sidecar architecture, and Upstream-First policy |
| [0032](0032-contacts-in-chunk-files.md) | Companion contacts in upstream's one-block chunk files, conversion of the 1.19.0 ones, no save over unread contacts |
| [0033](0033-repeater-native-bbs.md) | Repeater-native BBS on a virtual chat identity with a dedicated `/bbs` partition |
| [0034](0034-bbs-shared-boards.md) | Opt-in, multi-writer BBS boards over MeshCore LoRa |
| [0035](0035-bbs-release-policy.md) | Local post retention, media and Public announcements |
| [0036](0036-bbs-lite.md) | Optional repeater BBS Lite partition and release constraints |
| [0037](0037-bbs-volume-limit.md) | Size local board files for atomic replacement and reuse a single index |
| [0038](0038-bbs-packed-messages.md) | Store local posts, shared posts and private mail by byte length |
| [0039](0039-meshtastic-aes256-channel-keys.md) | Meshtastic channels with 32 byte keys (AES-256) |
| [0040](0040-bbs-external-storage.md) | Reuse external LittleFS for the full repeater BBS |
| [0041](0041-bbs-shared-withdrawal.md) | Propagate shared post withdrawals from their origin |
| [0043](0043-radio-firmware-update.md) | Point-to-point firmware update over the radio for nRF52 repeaters (proposed) |
| [0044](0044-lbt-window-floor-16-slots.md) | LBT slot window of forwards and busy-channel retries starts at 16 slots, not 10 (upstream #137) |
| [0047](0047-bbs-sync-low-priority.md) | BBS sync every three hours per link, only on a quiet channel |
| [0048](0048-repeater-advert-intervals.md) | Repeater advert defaults: zero-hop every 3 h, flood every 24 h, ±10 % jitter |
| [0049](0049-rx-drop-frames-with-crc-flag-off.md) | Reject payloads with the CRC flag off when CRC is required |
| [0050](0050-contact-shared-secrets-in-a-cache.md) | Cache shared secrets by peer key |
| [0051](0051-full-contact-table.md) | Make room for MeshCore contacts on a full bridge |

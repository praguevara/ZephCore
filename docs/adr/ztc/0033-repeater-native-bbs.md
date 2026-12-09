# ADR 0033 — Repeater-native BBS on a virtual chat identity, dedicated `/bbs` partition, dual-mode protocol, and companion dual-BLE modem

Status: proposed (2026-12-03).

## Context

Existing MeshCore BBS projects (`supply-drop-bbs`, `MeshCore-BBS`, `shermozle/meshcore-bbs`, `mesh-citadel`,
`Meshcore-BBSng`) require an external host (Raspberry Pi or Docker) tethered to a companion radio. Running a BBS
natively inside `RepeaterMesh` removes the external computer so solar and off-grid repeaters can host persistent
forums, private mail, telemetry status, and turn-based games autonomously.

Two existing mechanisms shape the design:

- `CONFIG_ZEPHCORE_REPEATER_ROOM` (Virtual Room Server) shares messages broadcast to everyone logged into the room,
  which breaks privacy for personal mail, menu sessions, and turn-based games.
- The Heltec WiFi LoRa 32 V4.3 (`16 MB` flash, `2 MB` PSRAM) currently leaves only `384 KB` in `lfs_partition` while
  giving `~7.77 MB` each to `slot0` and `slot1`. Meanwhile, the companion currently allows only `CONFIG_BT_MAX_CONN=1`,
  preventing a dedicated retro BBS client app from staying connected alongside the standard MeshCore app.

## Decision

- **Virtual `ADV_TYPE_CHAT` identity in `RepeaterMesh`**: Gated by `CONFIG_ZEPHCORE_REPEATER_BBS`, which depends on the
  `bbs` devicetree mount and defaults to `y` where it exists; the BBS itself stays off until `mc.bbs.enable on`. A
  secondary `LocalIdentity` (`_bbs_id` in `/lfs/repeater/bbs.id`) with a distinct first pubkey byte from `self_id` and
  `_room_id` exposes the BBS as a normal MeshCore chat contact with staggered adverts. Users interact via private
  end-to-end encrypted `PAYLOAD_TYPE_TXT_MSG` packets, authenticating callers automatically by their Ed25519/Curve25519
  public key. Forwarding, neighbors, firewall, and uplink remain on `self_id`.
- **Dual-mode protocol over encrypted `TXT_MSG`**:
  - **Text mode (`TEXT`, default)**: Interactive numbered retro menu with a small per-user LRU session plus direct
    shortcuts (`/mail`, `/boards`, `/node`, `/wall`, `/polls`, `/who`, `/info`, `/lang`), strictly 1 packet per
    request (paginated). Works from any unmodified MeshCore client. Visual games (Chess, Checkers) are tagged `[App]`
    in menus and show turn reminders in chat rather than spamming ASCII boards; `/art` shows ANSI media only.
  - **Client mode (`@B1:`)**: Structured framed responses negotiated by our Retro BBS Web PWA / future mobile app,
    carrying compact list/page records, Chess/Checkers board state (FEN / packed state with server-side move
    validation), and media items (ANSI art, images, audio) moved in 64 B Base64 chunks with a CRC-16.
- **Dedicated OTA-safe `bbs_partition` gated by devicetree capability**:
  - On 16 MB flash boards (starting with `heltec_wifi_lora32_v43`), `slot0_partition` (`0x10000`, `0x5C0000`) and
    `slot1_partition` (`0x5D0000`, `0x5C0000`) give `5.75 MB` per OTA slot, opening `bbs_partition` at `0xB90000`
    (`0x40C000`, `~4.05 MB` LittleFS mounted at `/bbs`). `storage_partition` (`0xF9C000`, `0x4000`) and `lfs_partition`
    (`0xFA0000`, `0x60000`) stay at their exact offsets.
  - `/bbs` survives all MCUboot OTA updates, cannot fill `/lfs` (`-ENOSPC`), and preserves existing identity/prefs/BLE
    bonds on the initial USB reflash.
  - The BBS exists only where the board has the capability: `CONFIG_ZEPHCORE_REPEATER_BBS` depends on the `bbs`
    devicetree mount (never board/SoC names). A board without it has no BBS; there is no fallback to `/lfs`, whose
    92-384 KB hold the identity and `prefs.json`.
  - Adverts only feed the RAM table of keys the BBS needs to decrypt; a user record is written when that user sends a
    message, and `last_seen` alone is written in batches, so the mesh's adverts cause no flash writes.
- **Airtime etiquette**: Pull-by-default (summary of unread mail and pending game turns shown on entry; zero
  unsolicited packets) plus opt-in per-user push notifications with cooldown/rate-limit over direct paths when known.
- **Access, i18n, and CLI (`mc.bbs.*`)**: Mirrors `mc.room.*` (ADR 0026): `mc.bbs.enable`,
  `mc.bbs.access open|readonly|private`, `mc.bbs.password`, `mc.bbs.motd`, `mc.bbs.lang es|en`, `mc.bbs.ban`, plus
  remote SysOp moderation. Settings live in `prefs.json` `bbs{}` (legacy `PrefsCodec` untouched). Bilingual ES/EN
  strings with per-user `lang es|en` preference and customizable handle/bio.
- **Non-blocking games & autonomous WiFi feeds**: Correspondence Chess and Checkers (PvP async + bounded lightweight
  minimax bot + ELO/Hall of Fame) and text doors (Wordle, Hangman, Blackjack, Trivia). Bot searches are bounded by
  node count (3500) and run on the BBS's own work queue at the lowest preemptible priority (3 KB stack), so the main
  loop and the system/BLE work queue always preempt them. A bot turn is not kept in RAM as state: the match file says
  whose turn it is, and the turn is queued again at start, after each bot move and on the player's `GAME_STATE` or
  `GAME_MOVE`, so a busy bot or a reboot never leaves a match stuck. When `ZephyrWiFiStation` is available, an optional
  background worker polls Open-Meteo, NOAA/HamQSL solar data, and RSS feeds into `/bbs/feeds/`, degrading cleanly to
  cached or off-grid operation.
- **WiFi feeds as an opt-in build with one station owner**: `CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS` is set only by
  `boards/common/bbs_feeds.conf`, so the uplink's configuration (which also enables WiFi and sockets) does not pull
  the feeds in. `ZephyrWiFiStation` keeps its first caller. The feeds decide from the main loop, after the uplink has
  started: they share a station the uplink runs and never restart or reconnect it, refuse their own SSID and PSK
  then, and add no SNTP. When they start the station themselves, their SNTP time reaches the clock through the same
  trusted path as the uplink's (`noteManualSync` on the main thread).
- **Feeds over unverified TLS**: HTTPS feeds set `TLS_PEER_VERIFY_NONE`, as the uplink's MQTT does. The node has no
  CA store and the feeds are public data, so TLS gives privacy on the WiFi but no authenticity: whoever controls the
  network can serve false weather, solar data or headlines, which the BBS then relays over LoRa. Replies carry the
  mark (`verified=0` in `@B1:FEEDS`, `tls=unverified` in `mc.bbs.feed.status`). Records are capped at
  `MBEDTLS_SSL_MAX_CONTENT_LEN=4096`: the client asks for a 4 KB maximum fragment (RFC 6066, on by default in
  Zephyr); a server that ignores it and sends a larger record fails that feed. The handshake runs on the feeds
  thread, whose stack is 8 KB.
- **Media store without eviction of other authors**: `/bbs/media/` holds up to 16 items of at most 4096 B
  (`index.dat` plus `m_<id>.bin`). Reading is open to every user the BBS answers; uploading needs write access. A
  new item takes a free entry or replaces the uploader's own oldest item, never another author's: a user keeps at most
  2 items, the SysOp has no quota, and with only other authors' items left the upload is refused (`FULL`). Other
  authors' items go only by an explicit delete (author, SysOp or `mc.bbs.media.del`). An author has one of the two
  upload slots; another author's slot is taken only after 120 s without a chunk (`BUSY` before). A finished upload
  is renamed into place and the index written before an evicted file is removed, so a failure leaves at worst an
  unlisted file.
- **Companion dual-BLE modem channel**: Opt-in only, by building with `boards/common/bbs_modem.conf`
  (`CONFIG_ZEPHCORE_COMPANION_BBS_BLE=y`, `CONFIG_BT_MAX_CONN=2`; the symbol needs a second link and has no
  devicetree gate, since the modem uses no `bbs` storage). It adds a secondary GATT BBS-modem service (bumping `ZEPHCORE_GATT_LAYOUT_VERSION` for automatic Service Changed),
  registered after the NUS and DFU services so their handles do not move. The app link is the link that subscribes to
  NUS; NUS writes from the other link are refused. The
  companion demuxes `@B1:` traffic to BLE #2 so the official MeshCore app on BLE #1 sees no BBS protocol noise and
  `CMD_SYNC_NEXT_MESSAGE` never races. Unmodified companions remain supported via standard `CMD_SEND_TXT_MSG` fallback.

## Consequences

- Repeaters on capable hardware gain a self-contained, OTA-persistent 4 MB BBS with zero external host hardware; boards
  without a `bbs` mount cannot enable it and carry no BBS code.
- Moving from 7.77 MB to 5.75 MB OTA slots on 16 MB boards requires a one-time wired reflash to establish
  `bbs_partition`; subsequent upgrades remain OTA-safe.
- Each upload chunk is one LittleFS write; with access open, any user who may write can cause up to 66 flash
  commits per 4 KB item, bounded by the reply bucket and by the two items a user may keep.
- No heap allocations in the packet path: session tables, codecs, and game scratchpads use fixed static buffers.
- The dual-BLE companion extension requires bumping `ZEPHCORE_GATT_LAYOUT_VERSION` and testing bonded reconnects on
  Android/iOS and Web Bluetooth.

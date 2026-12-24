# ZephCore Repeater-Native BBS Design

> Architecture and phased implementation specification for running a full retro Bulletin Board System natively inside
> `RepeaterMesh`, paired with a dual-BLE Companion modem channel and a Retro CRT Web PWA / mobile client.
> Architectural decisions are recorded in [ztc ADR 0033](../adr/ztc/0033-repeater-native-bbs.md). System invariants and rules
> live in [DESIGN.md](../DESIGN.md) and [AGENTS.md](../../AGENTS.md).

---

## Release defaults (ztc ADR 0035)

Media commands, upload buffers, media metadata and banner creation require
`CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA=y`. The phase 4 specification below describes that optional build.
A default build leaves existing files under `/bbs/media` untouched.

On a local board, use `/del <board> <post>` or `@B1:POST_DEL:<seq>:<board>:<post>`.
The server checks write access and compares the full sender key with the stored author key.
Success returns `OK` or an OK frame with payload `deleted`. The same command works on a shared board
when sent to the BBS where the author posted it. The withdrawal then propagates to peers.

## 1. Vision & Ecosystem Context

Community LoRa BBS projects for MeshCore and Meshtastic — including `Mesh-America/supply-drop-bbs`,
`carsten-walther/MeshCore-BBS`, `shermozle/meshcore-bbs`, `taedryn/mesh-citadel`, `radioactive-bbs/Meshcore-BBSng`,
`meshbbs`, and `meshboard` — all depend on an external host computer (Raspberry Pi, Linux SBC, or Docker host)
tethered to a radio over USB, TCP, or BLE.

ZephCore's repeater-native BBS runs **100% inside the repeater firmware** on capable Zephyr targets (starting with the
16 MB flash / 2 MB PSRAM Heltec WiFi LoRa 32 V4.3 as the reference development board, gated by capability rather than
board name):

- **Zero external host**: solar and mountain-top repeaters become self-contained off-grid community hubs.
- **No room-broadcast leaks**: unlike `RoomServerMesh` / `CONFIG_ZEPHCORE_REPEATER_ROOM`, where every post is shared
  to all room members, the BBS uses a secondary `ADV_TYPE_CHAT` virtual identity (`_bbs_id`) over end-to-end
  encrypted `PAYLOAD_TYPE_TXT_MSG` direct messages.
- **Two clients, one protocol**: works out-of-the-box as an interactive retro text BBS from any unmodified MeshCore app,
  and automatically upgrades to `@B1:` structured framing when accessed from our Retro CRT Web PWA or future mobile app
  (supporting graphical Chess/Checkers boards and media items).

---

## 2. System Architecture

```mermaid
flowchart TD
    Radio["LoRa Radio (RepeaterMesh)"] -->|"Forwarding & ACL on self_id"| CoreMesh["MeshCore Engine"]
    Radio -->|"Optional room packets"| VRoom["Virtual Room (_room_id, ADV_TYPE_ROOM)"]
    Radio -->|"Encrypted DM to _bbs_id (ADV_TYPE_CHAT)"| BbsEng["BbsEngine (Main Thread)"]

    BbsEng -->|"Session + RateLimiter + ES/EN i18n"| Router["Command & Menu Router"]
    Router -->|"TEXT mode (<=150 B)"| TextCodec["Retro Text Renderer"]
    Router -->|"Client mode (@B1:)"| ClientCodec["Structured Frame Codec"]

    Router --> ModCore["Boards / Mail / Directory"]
    Router --> ModNode["Node Status / Neighbors / SNR"]
    Router --> ModSocial["Bulletins / Wall / Polls"]
    Router --> ModGames["Door Games + Chess/Checkers"]
    Router --> ModFeeds["FeedCache (Weather / Solar / RSS)"]

    ModGames -->|"Bounded AI move search"| AIWork["Low-Priority Work Item"]
    ModFeeds <--|"HTTP/HTTPS fetch when WiFi up"| WifiWorker["Feeds thread (RepeaterBbsFeeds, ZephyrWiFiStation)"]

    ModCore --> Store["BbsStore (LittleFS)"]
    ModSocial --> Store
    ModGames --> Store
    ModFeeds --> Store
    Store -->|"devicetree node bbs"| PartBBS["/bbs (experimental)"]

    Radio <-->|"LoRa Air Link"| Companion["ZephCore Companion"]
    Companion -->|"BLE #1 (NUS)"| OfficialApp["Official MeshCore App"]
    Companion -->|"BLE #2 (BBS Modem GATT) / Web Serial"| RetroClient["Retro CRT Web PWA / Mobile App"]
```

### Threading & Memory Rules

- `BbsEngine` executes on the main loop alongside `RepeaterMesh` — **no heap allocation in the packet path** (`StaticPoolPacketManager`, fixed-size session table, fixed scratchpads).
- Potentially longer tasks never stall LoRa RX/TX:
  - **Bot move computation** (Chess/Checkers minimax) runs in a time-bounded `k_work` item on a low-priority workqueue and enqueues the resulting move notification back to the main loop via an event bit.
  - **WiFi feed polling** runs on the feeds thread (`RepeaterBbsFeeds.cpp`, 8 KB stack, lowest application priority) when `ZephyrWiFiStation` signals `WIFI_READY_BIT`. It hands each poll's results to the main loop in one step; the main loop stamps them with the node's clock and writes `/bbs/feeds/cache.dat` once.

---

## 3. Flash Partition Layout & Storage Design

### 3.1 Published maps and optional storage

See [ztc ADR 0042](../adr/ztc/0042-bbs-safe-storage.md). V4.3 retains the original
0x7c6000-byte slots at 0x10000 and 0x7d6000. The optional 16 MiB laboratory profile
limits the signed application to 3 MiB and places a 4800 KiB LittleFS view below
the primary trailer. Updating may discard this volume. Internal builds require
explicit initialization with `mc.bbs.reset confirm` on blank media.

### 3.2 Capability Gating

Per `AGENTS.md`, firmware code **never checks board or SoC names**:

- `CONFIG_ZEPHCORE_REPEATER_BBS` requires the dedicated `bbs` mount or enabled external `qspi_lfs` mount. The dedicated mount takes precedence.
- Paths below use `/bbs` as the root. External builds use `/ext/bbs` instead and count the entire `/ext` volume for rotation.
- The repeater keeps its identity and settings on `/lfs`. On external builds, enabling BBS mounts an existing LittleFS volume without formatting. See [ztc ADR 0040](../adr/ztc/0040-bbs-external-storage.md).

### 3.3 `/bbs/` File Layout & Wear Leveling

Local board and mail files use variable-length records (ztc ADR 0038). Shared boards use a separate v2 header.
Each local board file starts with a 16-byte `FileHeader` (`magic`, `version` = 3, `record_size`, `count`, `next_id`); a file
whose header or size does not match the build is never loaded or rewritten: the BBS does not start and the log
names the file. The one exception is a phase 1 `users.dat` (version 2, smaller `UserRecord`): it is read record by
record, widened with zeroed new fields and saved at once as version 3.

- `/lfs/repeater/bbs.id` — `LocalIdentity` for `_bbs_id`, beside `room.id`. Once saved it is never replaced.
- `/bbs/users.dat` — `CONFIG_ZEPHCORE_BBS_MAX_USERS` fixed `UserRecord`s: pubkey, handle, bio, SysOp/ban flags,
  `lang`, `notify`, `last_seen`, ELO, door score and the day's door points. Banned users and SysOps are never
  evicted.
- `/bbs/boards.dat` — up to `CONFIG_ZEPHCORE_BBS_MAX_BOARDS` `BoardMeta` (id 1-255, name, post count, next seq).
- `/bbs/boards/b<id>.dat` — one per board: header plus length-prefixed local posts.
  The mount geometry and message lengths determine how many records fit within the atomic replacement budget,
  bounded by `CONFIG_ZEPHCORE_BBS_MAX_POSTS_PER_BOARD`. See [ztc ADR 0037](../adr/ztc/0037-bbs-volume-limit.md).
- `/bbs/mail.dat` — header plus up to `CONFIG_ZEPHCORE_BBS_MAX_MAIL` packed mails across all recipients (unread
  flag, sender, recipient, text). When it is full, read mail is replaced first, then the oldest unread mail of 30 days or more; one sender may hold `MAX_MAIL/8`
  unread mails.
- `/bbs/wall.dat`, `/bbs/polls.dat`, `/bbs/bulletins.dat` — the wall ring
  (`CONFIG_ZEPHCORE_BBS_MAX_WALL`), polls with up to `POLL_MAX_VOTERS` voter hashes (`CONFIG_ZEPHCORE_BBS_MAX_POLLS`;
  a full poll takes no more votes) and SysOp bulletins (`CONFIG_ZEPHCORE_BBS_MAX_BULLETINS`).

`users.dat`, `boards.dat`, `wall.dat`, `polls.dat` and `bulletins.dat` are written whole in one atomic replace
(temporary file, sync, rename). New posts, mail and game matches stream a replacement so the record and
next-ID header commit together. The board catalogue derives post counts from the record file at boot.
A user record is written
5 s after it is created or edited; `last_seen` alone at most every 10 minutes. Adverts write nothing.

- `/bbs/games/chess.dat`, `/bbs/games/checkers.dat` — header plus `ChessMatch` / `CheckersMatch` slots, written in
  place. A key may have `MAX_ACTIVE_MATCHES_PER_KEY` (4) active matches of each game; a new match takes a free or
  finished slot and never evicts an active one.

- `/bbs/feeds/cache.dat` (feeds builds only) — header plus one `FeedCache` (weather, solar, up to 6 RSS items), one
  atomic replace per poll. It is derived data: one that cannot be read back is dropped and refetched, and a loaded one
  is bounded (`bbs::sanitize`: RSS count, NUL in every string).

- `/bbs/media/index.dat` — header plus `MAX_MEDIA_ITEMS` (16) `MediaRecord`s (id, kind, size, chunk count,
  CRC-16, author key and handle, title, time), one atomic replace per change. One that cannot be read back stops the
  BBS like the other array files. The banner (`ZephBBS Banner`, ANSI) is seeded only into a new index.
- `/bbs/media/m_<id>.bin` — the item's bytes (1-4096). `/bbs/media/tmp_<slot>.bin` — an upload in progress,
  written chunk by chunk in place and renamed to `m_<id>.bin` once every chunk is in and the CRC matches. The new
  file and the index are written before an evicted item's file is removed; a failure or a power cut leaves at worst
  a file no record names (a later upload reuses its id, or an evicted one stays as up to 4 KB of dead flash).

### 3.3.1 Media access and quota

Reading (`MEDIA_LIST`, `MEDIA_INFO`, `MEDIA_GET`, `/media`, `/art`) is open to every user the BBS answers;
uploading needs write access, like posting. There are two upload slots: an author has one and starting again
reuses it; another author's slot is taken only after 120 s without a chunk, otherwise the answer is `BUSY`. A new
item takes a free entry or replaces the uploader's own oldest item, never another author's. A user keeps at most 2
items (a third replaces their oldest); the SysOp has no quota but also replaces only their own items. With only other
authors' items left the answer is `FULL`, at the start or, if the store filled meanwhile, at the end. Another
author's item goes only by `MEDIA_DEL` from the SysOp or `mc.bbs.media.del`. Each chunk costs one LittleFS write;
the commit one rename and one index write.

### 3.4 Who gets an answer

The BBS decrypts only messages from keys in its RAM peer table (`BbsPeer`, `CONFIG_ZEPHCORE_BBS_MAX_USERS`
entries), which starts with the registered users and is filled from the `ADV_TYPE_CHAT` adverts it hears. With the
table full, a new advert takes the place of the peer that never wrote and was heard longest ago, and only when all
have written, of the one whose last message is oldest. A peer without a place gets no ACK and no reply until their
app sends an advert again. Replies, and their ACKs, also come out of one bucket for the whole BBS (16, then one every 4 s); a message
beyond it is left unanswered. Repeater admins are not limited.

---

## 4. Dual-Mode Wire Protocol (`TEXT` & `@B1:`)

Every packet is an encrypted `PAYLOAD_TYPE_TXT_MSG` addressed to `_bbs_id`, keeping individual reply payloads within
MeshCore's safe text limit (`≤150 bytes` usable per frame) and honoring **strict 1-packet-per-request pagination**.

### 4.1 Text Mode (`TEXT` — Standard MeshCore Clients)

- **Lightweight LRU Session Table** (`CONFIG_ZEPHCORE_BBS_MAX_SESSIONS`, e.g. 16 slots): tracks `(pubkey, mode, lang, menu_state, board_id, page_cursor, last_activity)`.
- **Entry banner**: greeting + unread mail count + pending game-turn alert + numbered menu:
  ```text
  [ZephBBS] Mail:2 Turn:1!
  1.Boards 2.Mail 3.Node
  4.Wall/Polls 5.Games 6.Info
  7.Feeds 0.Lang/Who (?=help)
  ```
- **Short menu inputs** (`1`..`7`, `n` next, `p` prev, `b` back, `r` reply) work inside the active session; **direct shortcuts** work from anywhere (`/boards`, `/read 1 2`, `/post 1 ...`, `/mail`, `/send @user ...`, `/node`, `/wall`, `/polls`, `/who`, `/info`, `/wx`, `/solar`, `/lang es|en`, `/nick <name>`, `/notify on|off`).
- **App-only gating**: selecting Chess or Checkers from `TEXT` mode lists active matches and turn status (`Chess #4: vs @ana (Your turn) [App]`) rather than sending unreadable multi-packet ASCII boards. Text-native doors (Wordle, Hangman, Blackjack, Trivia) play directly in chat.

### 4.2 Client Mode (`@B1:` — Structured Protocol for Web PWA & Mobile App)

Our client initiates structured mode by sending `@B1:HELLO:<ver>:<caps>` and receives compact line/delimited records
with explicit sequence numbers and pagination cursors so the client can render rich CRT screens and graphical boards:

- An unsuccessful write leaves wall posts, polls, votes and bulletins unchanged. B1 returns `ERR` with
  `STORE_ERR` for a failed `WALL_POST` or `POLL_VOTE` write.

- **Request**: `@B1:<CMD>:<SEQ>:<ARGS>`
  - `@B1:HELLO:1:chess,checkers,ansi` — handshake; returns node name, MOTD summary, unread mail, pending turns, enabled modules, language.
  - `@B1:LIST:<SEQ>:boards|mail|users|games|polls|wall:<PAGE>`. Board lists return up to four entries per page.
    The TEXT board list uses `n` and `p` for the same pages.
  - `@B1:READ:<SEQ>:board:<ID>:<MSG_ID>` / `@B1:POST:<SEQ>:board:<ID>:<TEXT>`
  - `@B1:READ:<SEQ>:board|mail|bulletin:<ID>:<PAGE>:full` — whole texts; a board page holds four posts (without
    `full`: two, cut to 39 B). The answer is `@B1:PART:<SEQ>:<I>/<N>:<CHUNK>` messages, sent two airtimes apart;
    the chunks joined in order are `<PAGE>/<TOTAL>:<PAYLOAD>`. Each part after the first takes a token of the shared
    reply bucket, and the answer is `ERR` `RATE_LIMIT` when there are too few. A lost part is not resent: the client
    asks again. Firmware without it ignores `full` and sends one short reply.
  - `@B1:MAIL_SEND:<SEQ>:<PUBKEY_PREFIX|HANDLE>:<TEXT>`
  - `@B1:GAME_NEW:<SEQ>:chess|checkers:<OPPONENT|BOT>:<SIDE>`
  - `@B1:GAME_STATE:<SEQ>:<GAME_ID>` — returns compact FEN / packed Checkers board + legal/last move + turn + clocks.
  - `@B1:GAME_MOVE:<SEQ>:<GAME_ID>:<UCI_MOVE>` (e.g. `e2e4`, `e7e8q`, `12-16`) — validated server-side; rejects illegal moves cleanly.
  - `@B1:NODE:<SEQ>` — structured battery, I2C telemetry, GPS, caller SNR/RSSI/hops, neighbor summary.
  - `@B1:FEEDS:<SEQ>[:summary|weather|solar|news[:<PAGE>]]` — the news page is clamped and the reply names the page served; the summary ends with `verified=0` (unverified HTTPS, ztc ADR 0033). Builds without feeds answer `ERR` `NOT_READY`.
  - Clients pace multipart media requests at one every four seconds to match the shared reply bucket.
  - `@B1:MEDIA_LIST:<SEQ>[:<PAGE>]` — 3 items per page, newest first, `<id>:<kind>:<bytes>:<chunks>:<title>` joined
    by `|`; the page is clamped and the reply names the page served.
  - `@B1:MEDIA_INFO:<SEQ>:<ID>` — `id=;k=;sz=;ch=;crc=<hex4>;by=<handle>;t=<title>`. Error `NOT_FOUND`.
  - `@B1:MEDIA_GET:<SEQ>:<ID>:<CHUNK>` — chunk 1..ch as Base64 of up to 64 B, page field `<chunk>/<chunks>`. Errors
    `BAD_ARG`, `NOT_FOUND` (no item or chunk past the end), `IO_ERR`.
  - `@B1:MEDIA_PUT_START:<SEQ>:<KIND>:<BYTES>:<CRC>:<TITLE>` — kind `ansi`, `img` or `aud` (also `art`, `txt`,
    `image`, `audio`, `c2`), 1-4096 bytes, CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) of the whole item in hex.
    Separators and control characters in the title become spaces. Answers `slot=<n>;ch=<chunks>;csz=64`. Errors
    `READ_ONLY`, `BAD_ARG`, `BAD_CRC` (not hex), `BUSY`, `FULL`, `IO_ERR`.
  - `@B1:MEDIA_PUT_CHUNK:<SEQ>:<SLOT>:<CHUNK>:<BASE64>` — chunk 1-64, exactly 64 B except the last. Answers
    `ok=<chunk>`. Errors `READ_ONLY`, `BAD_ARG` (chunk 0 or past 64), `CHUNK_ERR` (not the sender's slot, chunk
    past the item, wrong length, bad Base64, write failed).
  - `@B1:MEDIA_PUT_END:<SEQ>:<SLOT>` — answers `id=<id>`. Errors `READ_ONLY`, `BAD_ARG`, `INCOMPLETE`, `BAD_CRC`,
    `FULL`, `IO_ERR` (also a slot that is not the sender's).
  - `@B1:MEDIA_DEL:<SEQ>:<ID>` — author or SysOp; answers `deleted`. Errors `NOT_FOUND`, `FORBIDDEN`, `IO_ERR`.
  - `@B1:HELLO:<SEQ>` — includes `;rm=<0|open|ro|priv>` (and `;rmpk=<12hex>` when the local Virtual Room is active).
  - `@B1:ROOM_INFO:<SEQ>` — returns `on=0` or `on=1;acc=<open|ro|priv>;rd=<0|1>;wr=<0|1>;n=<name>;pk=<12hex>;cnt=<posts>;cl=<clients>`.
  - `@B1:ROOM_AUTH:<SEQ>:<PASSWORD>` — authenticates against the local Virtual Room password (rate-limited by `_room_login_fail_limiter`); answers `authed=1` or `ROOM_OFF` / `RATE_LIMIT` / `BAD_PASS`.
  - `@B1:ROOM_READ:<SEQ>:<PAGE|s=TS>` — reads local Virtual Room posts (newest-first by page, or chronological ascending since `s=<unix_ts>`) as `<ts>@<author>:<text>` items separated by `|`. Errors: `ROOM_OFF`, `ROOM_AUTH`.
  - `@B1:ROOM_POST:<SEQ>:<TEXT>` — posts directly into the local Virtual Room (`roomAddPost` with the user's real pubkey); answers `ts=<ts>`. Errors: `ROOM_OFF`, `ROOM_AUTH`, `ROOM_RO`, `RATE_LIMIT`, `BAD_TEXT`.
  - `@B1:LIST:<SEQ>:rooms:<PAGE>` — lists the local Virtual Room (`L`) and up to 16 heard `ADV_TYPE_ROOM` servers (`R`) as `<L|R>:<12hex>:<name>:<age_s>:<hops>`, two per page.
- **Response**: `@B1:<OK|ERR>:<SEQ>:<PAGE>/<TOTAL>:<PAYLOAD>`

### 4.3 Airtime Etiquette

1. **Pull-by-default**: the BBS never transmits unsolicited packets when someone posts on a board or sends mail.
2. **Opt-in direct notifications**: users who run `/notify on` (or enable it in the PWA) receive a short 1-line alert (`[BBS] New mail from @bob` / `[BBS] Chess #4: @ana moved e2e4`) **only** when a direct route exists, subject to a per-user cooldown (default 5 minutes) and global airtime budget.

---

## 5. Feature Modules Specification

| Module | Chat (`TEXT`) | Retro Client (`@B1:`) | Storage & Notes |
|---|---|---|---|
| **Boards (Forums)** | Full | Full | Configurable boards (General, Emergency, Tech, Market), SysOp pin/delete, paginated threads |
| **Private Mail** | Full | Full | Store-and-forward inbox per pubkey, reply by `#id` or `@handle`, unread counter |
| **Directory (`Who`/`Bio`)** | Full | Full | Auto-enrolled by pubkey, custom handle & 64 B bio, last-seen timestamp, node role |
| **Repeater Superpowers** | Full | Full | Live battery mV/%, I2C env/power sensors (`ZephyrSensorManager`), GPS fix, neighbor list, caller RX SNR/RSSI & hop count |
| **Bulletins & Library** | Full | Full | MOTD, emergency frequencies, repeater rules, SysOp articles stored in `/bbs/bulletins/` |
| **Wall & Polls** | Full | Full | Global 1-line Shoutbox (FIFO ring) + SysOp/member polls with 1-vote-per-pubkey enforcement |
| **Chess & Checkers** | Turn alerts `[App]` | **Full graphical board** | Legal-move validator, PvP async + bounded minimax bot on its own lowest-priority work queue (the user may take either colour), ELO & Hall of Fame. Draws: stalemate, 50-move rule and bare material (chess), 40 quiet moves each (checkers); threefold repetition is not detected. `GAME_STATE` answers only the players |
| **Text Door Games** | Full | Full + CRT UI | Wordle (ES/EN), Hangman, Blackjack, LoRa/Ham Trivia (no repeated question in a session) + shared Hall of Fame. Need write access like posting; at most 100 points per user per UTC day, saved with the batched `last_seen` write |
| **WiFi Feeds** (opt-in build) | Full (summary) | Full | Open-Meteo (repeater lat/lon), HamQSL solar indices, RSS/Atom headlines; served from the cache with a stale mark after 6 h |
| **Media** | `/media` list, `/art <id>` for ANSI | Full (list, view, upload, delete) | Up to 16 items of 4 KB in `/bbs/media/` (ANSI art, images, audio), 64 B Base64 chunks with CRC-16; 2 items per user, no eviction of other authors (§3.3.1) |
| **Virtual Room & Room Directory** | `/room`, `/say`, `/room pass`, `/room info`, `/rooms` | `@B1:ROOM_*`, `@B1:LIST:rooms` | Bridges `BbsEngine` to the node's local Virtual Room (`_room_id`, `BbsRoomBridge`) with real author keys and `vroom` ACL/rate-limit parity, plus a 16-entry RAM directory of heard `ADV_TYPE_ROOM` servers |

---

## 6. Access Control, Moderation & CLI (`mc.bbs.*`)

Mirrors `mc.room.*` (ADR 0026) in `helpers/CommonCLI.cpp` and `helpers/ZCommand.h`, with persistent config stored in
`prefs.json` under `bbs{}` (leaving legacy `PrefsCodec` frozen):

| Command | Description |
|---|---|
| `mc.bbs.enable [on\|off]` | Enable/disable virtual `ADV_TYPE_CHAT` BBS identity (advert staggered behind repeater/room). |
| `mc.bbs.access [open\|readonly\|private]` | `open`: auto-enroll read/write; `readonly`: read/browse only without password; `private`: requires `mc.bbs.password`. |
| `mc.bbs.password [<pass>\|clear]` | Set or clear private/write password (1–15 chars). |
| `mc.bbs.motd [<text>]` | Set welcome banner (shown on entry). |
| `mc.bbs.lang [es\|en]` | Set repeater default BBS language (`es` or `en`); users override locally with `lang es\|en`. |
| `mc.bbs.boards` / `mc.bbs.board.add <name>` | List or create forum boards. |
| `mc.bbs.post <board> <text>` | Post official SysOp announcement to a board. |
| `mc.bbs.ban <pubkey_prefix>` / `mc.bbs.unban` | Ban or unban abusive pubkeys from posting/playing. |
| `mc.bbs.del <board> <msg_id>` | Delete a board message (also available remotely to SysOp admins via DM). |
| `mc.bbs.feeds [on\|off]`, `mc.bbs.feed.*` | Feeds builds only: polling on/off, interval, own WiFi network (refused while the uplink runs the station), RSS URL, `sync`, `status`. |
| `mc.bbs.media` / `mc.bbs.media.del <id>` | List the 4 newest media items or delete one, whoever wrote it. |
| `mc.bbs.advert` / `mc.bbs.advert.zerohop` | Trigger flood or zero-hop advert for `_bbs_id`. |
| `mc.bbs.stats` | Show `/bbs` disk usage, registered users, boards/mail counts, active Chess/Checkers matches. |

Anti-spam: 12 requests per 30 s per key, 4 failed passwords per 180 s per key and 16 per 180 s for the whole BBS, and the shared reply bucket of §3.4.

---

## 7. Companion Dual-BLE Modem & Retro Web PWA

### 7.1 Companion Dual-BLE Modem

Opt-in: a companion built with `boards/common/bbs_modem.conf` gets `CONFIG_ZEPHCORE_COMPANION_BBS_BLE=y` and
`CONFIG_BT_MAX_CONN=2`; every other build keeps one link and none of this code. Built, not yet run on hardware.

1. A second central may connect while the app stays connected. The app link (`current_conn`) is the link that
   subscribes to the NUS TX characteristic; NUS writes from any other link are refused. The BBS link gets no DLE or
   connection-parameter request, and pairing, `sec_timeout` and the unencrypted hold apply to every link.
2. **BBS Modem GATT service** `7a657068-6262-5300-8000-00805f9b34fb` (RX write `...5301`, TX notify `...5302`,
   `BT_GATT_PERM_*_AUTHEN`). Static GATT services register in symbol-name order; the service is named
   `secure_nus_svc_zbbs` so it comes after the NUS and DFU services and their handles stay where version 2 of the
   layout put them. The mcumgr SMP service that ESP32 builds register at run time still lands after it; layout version
   `3` (this build only) makes bonded clients rediscover through Service Changed.
3. In `CompanionMesh` (`app/CompanionBbsModem.cpp`, framing in `helpers/bbs/BbsModemFraming.h`):
   - `MODEM_CMD_SELF_INFO (0x03)` answers `MODEM_EVT_SELF_INFO`.
   - `MODEM_CMD_LIST_CONTACTS (0x01)` streams `MODEM_EVT_CONTACTS` chunks of up to 4 contacts; the cursor moves only
     past a chunk the 16-frame queue accepted and resumes when a notification completes. The last chunk, empty if
     need be, has `done=1`.
   - `MODEM_CMD_SEND_DM (0x02)` sends a direct message and records its expected ACK as `CMD_SEND_TXT_MSG` does.
   - `MODEM_CMD_COMPANION (0x04)` carries one companion command frame, and `MODEM_EVT_COMPANION (0x85)` each reply
     or push it causes, clipped to 175 bytes. Only a repeater session's commands are taken: login, status request,
     binary request, trace, self advert and CLI text (`txt_type 1`); anything else answers `ERR_UNSUPPORTED`. A modem
     that has it ends `MODEM_EVT_SELF_INFO` with capability byte `0x01`.
   - With `MODEM_CAP_ROOM (0x02)` (capabilities `0x03`), `MODEM_CMD_COMPANION` also tunnels `CMD_SEND_TXT_MSG`
     with `TXT_TYPE_PLAIN` when the destination contact is `ADV_TYPE_ROOM` (normal 1-to-1 `ADV_TYPE_CHAT` DMs remain
     blocked). Calling `CMD_SEND_LOGIN` on an `ADV_TYPE_ROOM` contact registers up to 4 active room prefixes on the
     modem session; incoming `TXT_TYPE_SIGNED_PLAIN` messages from those rooms are pushed exclusively to BLE #2 as
     V2 `PACKET_CONTACT_MSG_RECV` frames inside `MODEM_EVT_COMPANION (0x85)`.
   - The modem's requests keep their own pending slots, so neither link takes the other's responses; they lapse after
     60 s or when the modem session changes. A CLI reply carries no tag: the next one from the commanded node goes to
     the modem, in the V2 message format, and not to the app's queue. If both links ask one node at the same moment,
     one of them can go unanswered. Both share one identity, so a login from either sets the permissions the node
     holds for the companion.
   - `MODEM_CMD_LIST_CONTACTS` followed by `0x01` streams each contact as a full contact record in
     `MODEM_EVT_COMPANION`, ending with an empty `done=1` chunk.
   - An incoming `TXT_MSG` starting with `@B1:` goes to the modem (`MODEM_EVT_RX_DM`) when a client is subscribed
     and the text fits one frame whole; otherwise it takes the app's normal path.
   - Companions without the modem still reach the BBS through `CMD_SEND_TXT_MSG` over NUS or serial.

### 7.2 Retro CRT Web PWA (`zephcore/tools/retro_bbs_web/` or standalone repo)

Built as a static single-page PWA with **zero backend**:

- **Transports**: **Web Bluetooth** (connecting to Companion BLE #2 BBS Modem GATT, or standard NUS fallback) and
  **Web Serial** (USB-C companion).
- **Aesthetic**: authentic 1980s CRT terminal with switchable **Green Phosphor (P31)**, **Amber (P3)**, and **CGA
  Palette**, optional scanlines, and WebAudio synthesized **dial-up modem handshake / keyclick SFX** (muted toggle).
- **Hybrid UX**: keyboard-driven terminal command bar + clickable retro menus + dedicated graphical panels for
  **Chess & Checkers boards** (drag/click move entry emitting `@B1:GAME_MOVE`), **Boards/Mail reader**, and **Repeater
  Telemetry/SNR dashboard**.
- Serves as the live testbed for `@B1:` before wrapping the exact same protocol into a Flutter / native mobile app
  (reusing lessons from `meshcore-open`).

---

## 8. Four-Phase Implementation Roadmap & Verification

### Phase 1 — Repeater BBS Core & OTA-Safe Storage *(Implemented)*
- Keep historical slots and qualify the compile-only internal profile under ztc ADR 0042.
- Add `CONFIG_ZEPHCORE_REPEATER_BBS` Kconfig (depends on the `bbs` mount), `BbsStore` on `/bbs`, `prefs.json` `bbs{}` persistence, `_bbs_id` (`ADV_TYPE_CHAT`), and `mc.bbs.*` CLI.
- Implement `BbsEngine` (LRU sessions, ES/EN i18n, `TEXT` mode + initial `@B1:` parser, rate limiter) and core modules: **Boards, Private Mail, Directory, Repeater Status/Telemetry/Neighbors/SNR, Bulletins, Wall, Polls**, and opt-in notifications.
- **Verification**: host unit tests in `tests/unit/ztc_bbs_tests.cpp` (`ZTC-BBS-*`: store, limits, session router, i18n, B1 fields), build + flash on Heltec V4.3, verify OTA preservation of `/bbs` and `/lfs`.

### Phase 2 — Chess, Checkers, Text Doors, Retro Web PWA & Companion Dual-BLE *(code done, hardware not verified)*
- `BbsChess` & `BbsCheckers` engines (packed state, full legal-move validation, bounded minimax bot on a dedicated lowest-priority work queue, ELO/Hall of Fame) plus `BbsDoors` (Wordle ES/EN, Hangman ES/EN, Blackjack, Trivia ES/EN).
- Companion Dual-BLE as an opt-in fragment (`boards/common/bbs_modem.conf`: `CONFIG_ZEPHCORE_COMPANION_BBS_BLE`, `BT_MAX_CONN=2`; `ZEPHCORE_GATT_LAYOUT_VERSION=3`, `BbsModemFraming.h`, `@B1:` demux).
- The Retro CRT Web PWA in `zephcore/tools/retro_bbs_web/` (Web Bluetooth BLE Modem + NUS fallback, Web Serial, Offline `@B1:` Demo, graphical Chess/Checkers boards, Door games).
- **Verification**: host unit tests `ZTC-BBS-021`..`037`; builds of the Heltec V4.3 repeater with the BBS, the Heltec V4.3 companion with the modem and the RAK4631 companion without it. Dual-BLE and end-to-end LoRa runs on hardware are pending.

### Phase 3 — Autonomous WiFi Feeds *(code done, hardware not verified)*
- `BbsFeeds` (Open-Meteo JSON, HamQSL solar XML, RSS/Atom XML parsers and ES/EN formatters, no heap) and the
  `RepeaterBbsFeeds.cpp` thread on `ZephyrWiFiStation`, exposed via `TEXT` (`/feeds`, `/weather`, `/solar`,
  `/news`), `@B1:FEEDS`, `mc.bbs.feed*` and the PWA Feeds tab.
- **Opt-in build:** `CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS` is set only by `boards/common/bbs_feeds.conf`; without it the
  feed code, cache and settings are not built.
- **One owner of the station:** the feeds decide from the main loop, after the uplink has started. A station the
  uplink runs is shared (never restarted or reconnected, `mc.bbs.feed.ssid/psk` refused, the uplink's SNTP is the
  only one); otherwise the feeds start it with their own network. Their SNTP time goes through the uplink's trusted
  path (clock set and `MeshTimeSync::noteManualSync` on the main thread).
- **Polling:** once the link is ready (DHCP and SNTP), every `mc.bbs.feed.interval` minutes, on `mc.bbs.feed.sync`
  and again right after a reconnect. Only an `HTTP/1.x 200` response is parsed. The request is HTTP/1.0; status line,
  headers and body share one 4 KB buffer, so a longer body is cut and the parsers keep what they find in its start
  (the first RSS items; HamQSL bands past the cut are shown as `-`).
- **TLS:** encrypted, server not verified (no CA store; public data); 4 KB records, MFL requested (ztc ADR 0033).
- **Text:** titles lose control characters, decode named and numeric entities, and are cut on UTF-8 boundaries.
- **RAM:** the feeds take 13.5 KB of internal DRAM (8 KB stack, 4 KB HTTP buffer). On the Heltec V4.3 with the BBS,
  `bbs_feeds.conf` plus `repeater_uplink.conf` overflows `dram0` by 12968 B; that combination is not built yet.
- **Verification**: host tests `ZTC-BBS-038`..`052`; firmware build of the Heltec V4.3 repeater with
  `bbs_feeds.conf`. No WiFi fetch has run on hardware.

### Phase 4 — Rich Media & Chunked Block Transfer *(code done, hardware not verified)*
- `BbsMedia` (CRC-16/CCITT, Base64, kinds; no heap) with `BbsStore`, `BbsEngine`, `mc.bbs.media` /
  `mc.bbs.media.del` and the PWA Media tab: up to 16 items of 4096 B in `/bbs/media/` (§3.3), `ansi`, `img` and
  `aud`, through `@B1:MEDIA_*` (§4.2) and `TEXT` `/media [page]` and `/art <id>` (ANSI only, first 143 B).
- **Access:** uploads need write access; one upload slot per author, an idle one (120 s) may be taken; 2 items per
  user, none for the SysOp; an upload never evicts another author's item (§3.3.1).
- **Flash:** a chunk is one in-place write; the commit renames the upload and writes the index, then removes an
  evicted file.
- **Verification**: host tests `ZTC-BBS-053`..`064`; firmware builds of the Heltec V4.3 repeater with the BBS, with and
  without `bbs_feeds.conf`. No upload has run over LoRa on hardware; the PWA changes were not run in a browser. A
  standalone mobile client remains future work.

### Alignment with `AGENTS.md` Invariants
- Upstream-ported files stay untouched; new BBS code lives in dedicated `zephcore/app/bbs/` and `zephcore/helpers/bbs/` modules.
- Zero heap allocation in the packet path; event-driven main loop; bounded work items for AI and network I/O.
- Capability-gated (`CONFIG_ZEPHCORE_REPEATER_BBS`, `DT_NODE_EXISTS(DT_NODELABEL(bbs))`), never `CONFIG_BOARD_*` / `CONFIG_SOC_*`.
- Settings persisted strictly in `prefs.json`; legacy `PrefsCodec` binary format untouched.

## Shared boards over LoRa

Synchronization starts off. A shared board is created separately from the site's local boards and uses one of
the BBS's existing board slots. In this example, A and B have their native BBS enabled.

1. On A, run `mc.bbs.sync.board.add Radio Club` and copy the shared ID from the reply.
2. On B, run `mc.bbs.sync.board.join <shared-id> Radio Club`. Keep the local board numbers returned by both nodes.
3. Run `mc.bbs.sync.key` on both nodes and exchange the full keys between SysOps. On each node run
   `mc.bbs.sync.peer.add <local-board-number> <other-bbs-key>`.
4. Run `mc.bbs.sync.enable on` on both. The first round starts 1 to 5 minutes later, the next ones every three
   hours (`mc.bbs.sync.interval`) if the channel is quiet. Use `mc.bbs.sync.status` to check the exchange. A site may configure up
   to four peer-board links. If another site joins through B, authorize it on B and authorize B on that site.

Shared posts must be valid UTF-8. At startup, a shared board removes records from older firmware that have
invalid text or an exhausted logical counter. If the repair cannot be saved, the board stays isolated.

The `*` beside a board name marks it as shared. Users can read and post through normal chat or `@B1:`.
A site's access mode and moderation apply locally. Publications carry the visible alias and text. A peer can
redistribute them through its other authorized links. A site's copy keeps 32 publications, ordered by logical
sequence and origin key. Hidden and pinned entries still use a slot and follow the same retention rule.
The post number is local to the node serving it.

Use `mc.bbs.sync.enable off` to pause all exchanges. Users can still post, and retained posts are sent after
reactivation. Use `mc.bbs.sync.peer.remove <local-board-number> <key>` to revoke future exchanges with one peer
for a board. Delivered copies can continue circulating through other authorized links. SysOp moderation
hides a post locally. Author withdrawal sends a deletion marker through authorized links and uses a slot
in the same retention window. Update every peer before testing withdrawals. See [ztc ADR 0041](../adr/ztc/0041-bbs-shared-withdrawal.md).

For the pilot, use three LoRa nodes with only A–B and B–C authorized. Pause synchronization on C, publish at A and C, then resume
it and compare the retained posts across the three boards. Check local hiding on B and peer revocation once
the nodes converge. Record `mc.bbs.sync.status` before and after the exchange, and compare the response latency
of an ordinary BBS read with and without a backlog. Use the same radio preset for both measurements.

Para el detalle del protocolo binario `ZS` v1, claves, HMAC, reglas de tiempo de aire (`AIRTIME_SCALE`, `mc.bbs.sync.interval`, canal ocupado) y hallazgos operativos, ver [BBS_SYNC.md](BBS_SYNC.md).

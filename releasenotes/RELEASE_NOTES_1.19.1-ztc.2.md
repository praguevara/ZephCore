# ZephtaCore 1.19.1-ztc.2

Still based on [ZephCore 1.19.1](RELEASE_NOTES_1.19.1-zephcore.md). This prerelease makes LR1110 and LR2021 boards hear
MeshCore and Meshtastic together, joins the repeater's room to its BBS, and fixes what a full review of the changes found.

> [!WARNING]
> **Coming from Meshtastic? Choose "Clean install"** ("Instalación limpia") in the web flasher, not "Keep my data", and
> do not just copy the UF2. On nRF52 boards such as the RAK4631 or the ThinkNode M1, what Meshtastic leaves in flash can
> stop the companion's Bluetooth from starting, and restarting does not fix it. If it already happened, a clean install
> does; it erases the node's identity, contacts and settings. 1.19.1-ztc.1 has the same problem. Updating from
> ZephtaCore is not affected, nor are repeaters and rooms.

> [!NOTE]
> **After replacing Meshtastic on an nRF52 board, one restart marked `WATCHDOG(hang)` in the first hours is expected.**
> Meshtastic's watchdog timer keeps running after the installation, until it expires once. ZephtaCore does not use it.
> Removing all power after installing (battery included) avoids it. If it happens again without going back to
> Meshtastic, please report it.

> [!NOTE]
> A normal upgrade keeps your identity, settings, contacts and phone pairing. If a BBS board has grown past the old
> post limit, 1.19.1-ztc.1 cannot open it: keep that in mind before going back.

## Radio

- **LR1110 and LR2021 boards listen for both protocols** (SenseCAP T1000-E, MeshTracker X1...). Before, one of the two
  was often lost when the sender was close. With `rxduty` on, the LR1110 also sleeps between checks at SF7 and
  62.5 kHz, but only about 6 % of the time. Other radios keep listening without a pause while Meshtastic is on, as
  before.
- **No board goes deaf** when an event arrives while another is being read, or when the radio does not answer for a
  moment. This was fixed for the SX1262 and its family (Heltec V3 and V4, RAK4631, ThinkNode M1...) as well as for the
  LR1110 and LR2021.
- **A radio that is missing or stuck** no longer hangs an SX1262 board in an endless loop: the operation ends with an
  error.
- **LR1110 and LR2021 boards wait before transmitting** when a packet has just started to arrive, also while listening
  for both protocols.
- **Fewer collisions between repeaters** that forward the same packet: they choose among 16 time slots instead of 10.

## Repeaters

- **New advert defaults:** nearby every 3 hours, network-wide every 24 hours, each up to 10 % earlier or later. Before,
  off and 47 hours. A repeater already installed keeps its values; `set advert.interval default` and
  `set flood.advert.interval default` adopt the new ones.
- **Changing `ro.password` ends the logins made with the old one**, also on a sensor.

## BBS and room

- **The room inside the repeater can be used from the BBS:** `/room`, `/say`, `/room pass` and `/rooms`, and from the
  retro web.
- **Changing `mc.room.password` ends the access it gave**, in the room and in the BBS. Members of a private room log in
  again.
- **Boards keep more posts** than fit in RAM, up to the space reserved in flash. On a full board a long post can still be
  refused when the oldest one is too short to make room.
- **Shared boards sync every 3 hours** instead of continuously, and wait for the next round when the channel is busy
  (`mc.bbs.sync.interval`). Several repeaters answering at once no longer lose a round.
- **WiFi feeds:** a network name, password or address that is too long is refused instead of being cut.
- **Retro web:** posting on the wall and voting in polls work.

## Companions

- **A full contact list makes room for MeshCore:** a new MeshCore contact replaces the Meshtastic one that has been
  quiet the longest, also with overwriting off. Favourites are never replaced.
- **Two apps at once:** the contact list goes to the app that asked for it, complete.
- **Deleting a contact:** one deleted on a board with a joystick no longer comes back after a restart, a deletion during
  a sync does not leave another contact out, and a delivery confirmation cannot go to the wrong contact.
- **First start over USB:** a random-number report no longer mixes with the app's data.

## Build it yourself

- XIAO ESP32-S3 with a soldered voltage divider: the `battery` variant reads the battery. See the
  [board's README](../zephcore/boards/esp32/xiao_esp32s3/README.md).

## Tested, and not

- Host tests, web tests and simulated networks (MeshBench) cover this version, and every published board is compiled.
- **On a SenseCAP T1000-E**, with a ThinkNode M1 sending: both protocols, with `rxduty` on and off, transmitting while
  packets arrive, half an hour of listening, and a radio error forced on purpose. The previous code stopped hearing every
  time until the board sent something; this version kept receiving.
- **On a ThinkNode M1 (SX1262)**, with a SenseCAP T1000-E sending: both protocols, transmitting while packets arrive,
  twenty minutes of listening, and the same radio errors forced on purpose. The previous code missed almost everything
  afterwards; this version kept receiving.
- **Not tried on hardware:** LR2021 and STM32WL boards, a radio that is really stuck (only simulated), the room
  and BBS changes, the new advert defaults and the contact fixes. Please report what you see.

Known limits: on LR boards, a MeshCore sender with old firmware that uses the short preamble at SF7 can be missed while
Meshtastic is on. An app that opens its session stops a contact list being sent to another app.

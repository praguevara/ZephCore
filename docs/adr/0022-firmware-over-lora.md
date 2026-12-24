# ADR 0022 — Signed firmware patches over LoRa, with a loader that can go back

Status: proposed (2026-12-24). D7 is an exception to a project rule and needs the maintainer's decision.

## Context

Repeaters stand on roofs and hills. Today an update needs a cable or a phone in Bluetooth range, and a failed Bluetooth update
can leave a node that only a cable brings back. A full image is about 160 KB compressed: hours of air time that a shared channel
does not have. A patch between two consecutive releases, relocation-aware (`mdz`), is 2 to 10 KB (measured on the P1 and RAK4631
builds of 1.18.0 to 1.19.1).

The Adafruit UF2 bootloader stays as it is: replacing it over the air has no way back. It writes the application in place, so
two copies and a revert need something between it and the application.

Upstream (meshcore-dev/MeshCore) has no update over the mesh; its nRF52 `start ota` is the bootloader's Bluetooth DFU, as here.
MCUboot, already used on ESP32, was built and measured as the alternative: 28 KB instead of 1.5 KB, and a USB reflash over an
interrupted swap did not boot in 438 of 891 simulated cases unless the image also clears both trailers.

## Decision

- **D1.** A build option, `boards/common/meshfw.conf` with `repeater.conf`, for nRF52840 repeaters (others: D10). Without it nothing changes:
  the images are byte-identical. It is not part of a release row.
- **D2.** The application area is divided (`meshfw.overlay`): a 4 KB loader (`zcboot`), two job pages, slot A (every image is
  linked and runs there), slot B (staged or previous image from the bottom, the package from the top), two pages of records, one
  page of copies. NVS, LittleFS and the bootloader keep their addresses, so identity and settings survive enrolling, updating,
  going back and returning to stock.
- **D3.** The first install is one contiguous seed image by USB or Bluetooth. It covers the job pages, so any such install cancels
  a pending update.
- **D4.** A package is signed (Ed25519, two compiled-in release keys, either may sign). A piece is stored only if its tag, which
  the signature covers, matches. The default keys are TEST keys whose private half is public; such builds say `+testkeys` in
  `ver`, and the release tool refuses them for a release.
- **D5.** Nothing installs without the owner's order: `fw update`, or `fw get` and `fw install`. An admin may also replace the release
  keys over the mesh, because an admin can already erase the node or take its identity. `set fw.lock usb` makes all of this
  impossible remotely.
- **D6.** A new image is on trial for at least 24 h and is kept only if it hears packets, gets an answer to a zero-hop discover, sees a
  TRACE through a neighbour return, and hears a flood it forwarded being forwarded on. Undecided after 72 h, it goes back. Three
  starts without a verdict also go back. During a trial storage is never formatted, no identity is generated, and commands that
  reset the node or change the radio need `force`.
- **D7.** *Open.* The loader may start the hardware watchdog (300 s) when, and only when, it boots an image on trial
  (`CONFIG_ZEPHCORE_MESHFW_TRIAL_WDT`, default **off**). Every OTA image feeds a running watchdog from its event loop.
- **D8.** Frames are `RAW_CUSTOM`, zero-hop or direct-routed, queued at the lowest priority the queue still sends (254) on the
  sending node. Stock repeaters on a path forward them like any direct packet, at their highest priority. A holder is another
  enrolled repeater, or a PC behind a stock companion (`tools/meshfw/holder.py`).
- **D9.** A node of the same build also stores pieces that still have hops to go: `Mesh::onRawDataHeard()` runs before the routing
  branch and only looks. A host test pins that forwarding and the duplicate table are the same with and without it.

- **D10.** Chips that boot through MCUboot use it instead of `zcboot` (`boards/common/meshfw_mcuboot.conf`, first the ESP32-S3
  boards). Partitions stay as they are; package, records and keep page lie at the end of slot 1, below 256 KB (64 KB on boards with 8 MB or less)
  that are left to MCUboot's trailer. MCUboot is built as *swap using move*, because the usual *overwrite only* has no way back, so it has to
  be flashed once by cable; the application looks for a line of that mode in the bootloader and refuses updates without it. An
  image is the whole signed file. MCUboot's record cannot always tell a finished install from a way back that lost power
  (found by test), so the adapter writes down which image it asked for. A trial has one start: any reset before the confirmation goes back.

### The watchdog exception, both sides

*For.* A hang with interrupts off, or before the event loop runs, is the one failure of a new image that nothing else ends: no reset, so
the loader never counts a failed start. On a roof that is a ladder, or a wait until the battery is empty. The watchdog is
started by code that has already proved itself, not by the image under suspicion, and only for a trial; a node that never updates
never sees it. It costs 28 bytes of loader.

*Against.* AGENTS.md rule 2 says there is no hardware watchdog and none will be added, for a good reason: a watchdog hides root causes.
This one can hide a hang too: the owner sees "went back", not why. Once started it cannot be stopped, only fed, so a confirmed image
keeps feeding it until the next reset; a feeding bug would then reset a healthy node. A stock image dropped on such a node by USB
does not feed it and is reset once, after 300 s. It also does not catch an image that runs its event loop and does nothing useful: that is
what D6 is for. The three whole-node hangs in the release notes so far left interrupts running (our reading, not
reproduced), so a software timer might have caught those.

*Until decided* the option is off. Then a hang of that kind in a trial has no automatic way back, and `docs/MESHFW.md` says to
install remotely only where someone can reach the node.

## Consequences

- About 34 KB of flash and 32 KB of RAM. A node's slot B holds 80 pages of image and package together. Boards whose image is
  large have little or no room for a package; `meshfw.conf` therefore leaves the display code out.
- The swap takes the node off the air for about 18 s, a revert 9 s (flash times at datasheet maxima).
- Private key and preferences exist a second time in internal flash (keep page), as unprotected as the first copy. `erase` wipes both.
- A bootloader that stores a real CRC of the application would refuse a changed slot A. The node checks this (0xFF000) and then refuses updates.
- LittleFS no longer formats itself at mount in these builds; the application decides, and never does so in a trial. Its on-disk
  version is pinned, so the old image can still read what the new one wrote.
- Routed transfers cost every repeater on the path the full air time, ahead of its other traffic. The core limits them (4 repeaters and
  10 KB unless forced, 5 % duty), but stock nodes cannot refuse.
- On ESP32-S3 a power cut in the moment between the end of the swap and the first start also uses up the one start: the node
  returns to the old release and says so.
- Nothing of this has run on hardware or on a radio. The loader, the core and the flash part of the adapter ran as ARM code in an
  emulator; the Zephyr glue has only been compiled. For ESP32-S3 the core, the adapter's flash part and the real MCUboot ran together on a PC, with
  real V4.3 images and power cuts (`tests/meshfw/mcuboot`).
- There is no record that withdraws a release or retires a lost key over the air. Each node needs `fw back`, or a new key by an admin.

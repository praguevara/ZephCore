# ADR 0022 — Firmware patches over LoRa, with a loader that can go back

Status: accepted for this fork (2026-12-24). D4 replaced, D13 and D14 added 2026-12-25.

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
  the images are byte-identical.
- **D2.** The application area is divided (`meshfw.overlay`): a 4 KB loader (`zcboot`), two job pages, slot A (every image is
  linked and runs there), slot B (staged or previous image from the bottom, the package from the top), two pages of records, one
  page of copies (with an external flash: D13). NVS, LittleFS and the bootloader keep their addresses, so identity and settings survive enrolling, updating,
  going back and returning to stock.
- **D3.** The first install is one contiguous seed image by USB or Bluetooth. It covers the job pages, so any such install cancels
  a pending update.
- **D4.** The order names the package: `fw update <version> <fingerprint>`, 128 bits of SHA-256 over the manifest, in an encrypted admin command. The
  manifest holds the tags of all pieces and the hash of the image, so nothing else is stored, let alone installed. There are no signatures. The first
  version had them (Ed25519, two key slots), but any admin could set the keys over the mesh, so they were a second permission that protected
  nothing the first one did not. What was given up: a node cannot take a release on its own because a publisher signed it. Nobody wanted that (D5).
  A finder of a second manifest with the same fingerprint would need 2^128 tries.
- **D5.** Nothing installs without the owner's order: `fw update`, or `fw get` and `fw install`. An admin can already erase the node or take its
  identity. `set fw.lock usb` takes orders over the cable only. The admin password is the only protection, so `meshfw.py` warns if it is the default one.
- **D6.** A new image is on trial for at least 24 h and is kept only if it hears packets, gets an answer to a zero-hop discover, sees a
  TRACE through a neighbour return, and hears a flood it forwarded being forwarded on. Undecided after 72 h, it goes back. Three
  starts without a verdict also go back. During a trial storage is never formatted, no identity is generated, and commands that
  reset the node or change the radio need `force`.
- **D7.** No hardware watchdog, as everywhere in ZephCore (AGENTS.md rule 2). An optional one for trials was built and dropped before anybody
  used it. So an image that hangs with interrupts off in its trial has no automatic way back.
- **D8.** Frames are `RAW_CUSTOM`, zero-hop or direct-routed, queued at the lowest priority the queue still sends (254) on the
  sending node. Stock repeaters on a path forward them like any direct packet, at their highest priority. A holder is another
  enrolled repeater, or a PC behind a stock companion (`tools/meshfw/meshfw.py`).
- **D9.** A node that has the same order also takes pieces that still have hops to go: `Mesh::onRawDataHeard()` runs before the routing
  branch and only looks. A host test pins that forwarding and the duplicate table are the same with and without it.
- **D10.** All other chips use MCUboot instead of `zcboot` (`boards/common/meshfw_mcuboot.conf`), built as *swap using move*: the *overwrite
  only* mode of the normal ESP32 builds has no way back. The bootloader has to be flashed once by cable; the application looks for a line of
  that mode in it and refuses updates without it. On ESP32 the partitions stay. nRF54L and MG24 had one slot and no bootloader; here they
  get MCUboot and two equal slots below the unchanged file system. Package, records and keep page lie at the end of slot 1, below what is
  left to MCUboot's trailer. An image is the whole signed file. MCUboot's record cannot always tell a finished install from a way back
  that lost power (found by test), so the adapter writes down which image it asked for. A trial has one start: any reset before
  the confirmation goes back.
- **D12.** Espressif chips use a second patch format (`mdz2`, codec 2 in the manifest). It follows Xtensa and RISC-V addresses, and predicts new
  code from the old code around the same place, which it reads again for each instruction. That costs minutes of CPU time at the lowest
  thread priority instead of RAM, and cuts air time to a third: 1.19.0 to 1.19.1 is 18.7 KB on the Heltec V4.3 instead of 51.5 KB.
- **D13.** On nRF52840 boards with a QSPI flash of 2 MB, slot B and the package can go there (`meshfw_ext.conf`; the P1 of the releases has it). ZephCore grew by 19 KB in
  the eleven weeks before 1.19.1, and with both images in the internal flash the fullest boards have 12 to 16 KB left. Slot A is now 652 KB. The loader talks to the chip as
  plain one-lane SPI by hand: that needs no peripheral, no quad settings and no errata, and could be tested down to the pin. It grew from 1.5 to 2.3 KB. A chip that dies: the node runs
  on, refuses updates and says why, and in a trial it stays with the new image, because the loader checks the old one before it goes back. Only in the
  half minute of a swap itself does the node need the chip; if it dies there, Bluetooth or the cable is left. Loader and layout cannot change over the air, so this had to come before the first installs.
- **D14.** Every build has a number for how it stores its settings (`CONFIG_ZEPHCORE_MESHFW_SETTINGS`), and the manifest carries it. ZephCore's settings are named
  values and written with older releases in mind, so it should rarely change. When it does, the older image gets the copy of `prefs.json` from before the update, once: by itself after a
  trial, with `fw back force` later. ACL, regions and other files are not covered.
- **D11.** The fork follows upstream by itself: a daily workflow merges a new release, tests, builds and publishes (docs/MESHFW.md). Only boards that somebody can try: the P1 and the V4.3.
- **D15.** The same for ZephtaCore (MeshCore and Meshtastic) on a branch of its own, with the same core, tools and workflow. Its releases count in the revision
  byte: 1.19.1-ztc.3 is 130. It is the same product with the same flash layout, so that a node can change from one firmware to the other over the air if that is ever needed; that
  is a patch of 110 to 170 KB, hours of air time, and the releases do not have one. No node changes by accident: a patch fits one exact build, and the admin orders it by its fingerprint.
  Settings count from 101 there. The P1 shares the external flash with its BBS: /ext keeps the first megabyte, and who uses the chip holds it awake.
- **D16.** What a node gets with the cable stays for years: the loader or MCUboot, the flash layout, and the firmware that has to understand the next patch. So:
  every published patch is also unpacked with the source of the older release, which is what the nodes run (`release.py --node-source`); a board whose partitions moved gets no patch; layouts have room
  for the largest patch that the format allows (219 KB) and P1 images up to 652 KB; and `lib/meshfw/PROTOCOL.md` lists what must not change.

## Consequences

- About 34 KB of flash and 32 KB of RAM. A node's slot B holds 80 pages of image and package together. Boards whose image is
  large have little or no room for a package; `meshfw.conf` therefore leaves the display code out.
- The swap takes the node off the air for about 18 s, a revert 9 s (flash times at datasheet maxima); with the external flash about 30 s (estimated from instruction counts and datasheets).
- Private key and preferences exist a second time in internal flash (keep page), as unprotected as the first copy. `erase` wipes both.
- A bootloader that stores a real CRC of the application would refuse a changed slot A. The node checks this (0xFF000) and then refuses updates.
- LittleFS no longer formats itself at mount in these builds; the application decides, and never does so in a trial. Its on-disk
  version is pinned, so the old image can still read what the new one wrote.
- Routed transfers cost every repeater on the path the full air time, ahead of its other traffic. The core limits them (4 repeaters and
  20 KB unless forced, 5 % duty), but stock nodes cannot refuse.
- With MCUboot a power cut in the moment between the end of the swap and the first start also uses up the one start: the node
  returns to the old release and says so.
- Nothing of this has run on hardware or on a radio. The loader, the core and the flash part of the adapter ran as ARM code in an
  emulator; the Zephyr glue has only been compiled. For the P1 the whole node ran on a PC with its real builds, the loader against a model of the flash chip that sees
  every edge of every pin, with thousands of power cuts (`tests/meshfw/ext`), and the loader binary on an emulated Cortex-M4. For the other chips the core, the adapter's flash part and the real MCUboot ran together on a PC, with
  real builds and power cuts (`tests/meshfw/mcuboot`).
- There is no record that withdraws a release over the air. Each node needs `fw back`.

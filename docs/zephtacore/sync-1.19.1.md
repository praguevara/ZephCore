# ZephCore 1.19.1 sync

**Inputs:** upstream `1.19.0-zephcore` (`0076c921`, the merge base), `1.19.1-zephcore` (`e6da09fa`, 18 commits,
135 files) and ZephtaCore `dev` (`7ec153d5`). Real two-parent merge on `sync/1.19.1`. Target: `1.19.1-ztc.1`.
Left out: `b167837e` on upstream `dev`, an experiment after the tag.

## Decisions

| Area | Resolution |
| --- | --- |
| Companion contacts | Upstream's `ZephyrFsChunks` replaces the fork's store. `ContactChunks.{h,c}` renames the `contacts3.N` files of ZephtaCore 1.19.0; no save over contacts that were not read; a failed move to `/ext` stays on `/lfs` (ztc ADR 0032, amended). |
| Dead-pair filter | Taken, on by default. It acts in `allowPacketForward()`; `mc.fw.*` keeps its place in `filterRecvFloodPacket()`. Requests to the virtual room or the BBS of this node are not forwarded, so they never reach it. Effect on BBS discovery in [BBS_SYNC.md](BBS_SYNC.md). |
| Advert tag | Taken, on by default. Not added to the virtual room and BBS adverts. |
| SX126x driver (0003) | Merged on the patched sources (old pin + old patch, old pin + fork patch, new pin + new patch), then regenerated: two conflicts. The airtime now comes from `lora_radio_lora_airtime_ms()` and gets the TX preamble, as it also sets the radio's TX limit (2 x airtime + 100 ms). |
| LR1110, LR2021 drivers | Merged without conflict; the fork's difference is the same as before. |
| Sensor role, Radiacode | `SensorMesh::savePrefs()` returns `bool` and `formatNeighborsReply()` takes the reply size, as in the other roles. Compiled in CI, not published. |
| CI | Upstream's action versions; the fork's jobs, release gate and the absent Linux job stay. |

Upstream's #131 is our report, fixed by its own design. #125 to #128 are still open, so the fork keeps its fix of #125;
#124 was closed without the fix, which the fork keeps.

## T1000-E and strong Meshtastic frames

Before the sync, on `1.19.0-ztc.1` (build of 2026-12-11): a ThinkNode M1 next to the T1000-E (LR1110), both on
`mt.hops 0`, the M1 answering on the Meshtastic channel `Bots` and a Heltec V4.3 as witness.

| From the M1 to the T1000-E | Sent | Received |
| --- | --- | --- |
| MeshCore zero-hop adverts (-31 to -34 dBm) | 6 | 6 |
| Meshtastic texts | 6 | 0 |

The M1 received the 6 Meshtastic pings of the T1000-E and the Heltec heard both sides, so only the reception of the
T1000-E fails. The limit of the LR1110 with sync word `0x22` in [README.md](README.md) stands.

## Checks

- Host tests 676/676 (macOS, no sanitizers), web 133/133, test harness 3/3, 48 board manifests without errors. The
  contact conversion (ZTC-CCHUNK-001 to 006) runs on a real LittleFS and is cut after every step.
- The 12 Zephyr patches apply to `e642f1831`. `sync_audit.py` reports no line missing; its 6 missing test cases are
  the ZTC-CCHUNK cases of the replaced store, rewritten for the conversion.
- Built: companion for T1000-E, ThinkNode M1, Heltec V3, Wireless Tracker, XIAO ESP32-C6, T-Beam and an LR2021 board;
  repeater for ThinkNode M1, Heltec V4.3 and an LR2021 board; room server, sensor, Radiacode, forwarder, KISS modem,
  BBS modem and BBS Lite. No compiler warning that `dev` did not have.

| Image | Flash 1.19.0-ztc.2 | Flash 1.19.1-ztc.1 | RAM 1.19.0-ztc.2 | RAM 1.19.1-ztc.1 |
| --- | --- | --- | --- | --- |
| T1000-E companion | 441,092 | 443,284 (+2,192) | 233,192 | 233,256 (+64) |
| ThinkNode M1 companion | 486,608 | 488,768 (+2,160) | 237,360 | 237,424 (+64) |
| ThinkNode M1 repeater | 437,236 | 437,880 (+644) | 171,244 | 170,476 (-768) |
| Heltec V3 companion | 1,034,324 | 1,034,404 (+80) | 360,232 | 359,784 (-448) |
| Wireless Tracker companion | 1,034,228 | 1,034,308 (+80) | 361,528 | 361,080 (-448) |
| Heltec V4.3 repeater | 1,038,804 | 1,038,804 (0) | 313,304 | 315,712 (+2,408) |

RAM on ESP32 is `dram0_0_seg`; the two companions hold 10 contacts fewer. ESP32 flash is rounded by the image layout.

### Hardware (2026-12-17)

Flashed over USB on boards in use, from 1.19.0-ztc.1 builds:

| Board | Result |
| --- | --- |
| T1000-E, companion | The 510 stored contacts kept with their order, paths and names, 8 channels and all settings the same, also after a second restart. |
| ThinkNode M1, repeater | Identity and the settings compared (radio, power, intervals, region, hops) the same. |
| Heltec V4.3, repeater with BBS (only `0x10000` written) | The same, and the BBS online with its 5 boards and 14 posts. |

On air, T1000-E next to the M1: 4 of 4 MeshCore zero-hop adverts of the M1 received (-27 dBm); the M1 heard the
Meshtastic texts of the T1000-E and the traffic of the Heltec, and both repeaters relayed.

Not tested: sanitizers (Linux only), OTA from 1.19.0, the dead-pair filter with a real dead pair, the contact store on
`/ext`, ESP32 companions and the sensor role on hardware.

### Found on the way, not changed here

On an ESP32 with its console on USB Serial/JTAG, bytes that arrive before the console is ready leave its input dead:
`serial_esp32_usb_irq_rx_enable()` (Zephyr) clears the pending receive interrupt, the bytes stay in the FIFO and no new
interrupt comes. The FIFO survives a reset through RTS; entering the ROM loader with esptool empties it. 1.19.0-ztc.1
does the same on the same board, and the driver did not change. The node itself keeps working. Own fix, in Zephyr.

### Code review (2026-12-18)

A review of `fork/dev...` this branch and the ESP32 console fix (PR #60) found, and this branch fixes:

- `contact_chunks_adopt()` renamed every `contacts3.N` chunk, but 1.19.0 loaded them only up to the first one not
  full; chunks after it, left by a 1.19.0 save cut by a power loss, held contacts the user had deleted. It now removes
  them before renaming (`ZTC-CCHUNK-007`, which fails without the fix).
- Flood requests to the virtual room or the BBS were tracked by upstream's dead-pair filter; the node's own replies
  never revive such a pair. `addressedToVirtual()` keeps them out, as the `mc.fw.*` limits already did.
- The room and BBS adverts lacked the FEAT2 tag the node's own adverts now carry.
- Stale text: the `filterRecvFloodPacket()` comment ("refuses nothing"), `docs/zephtacore/ARCHITECTURE.md` (the old
  chunk names, and ztc ADR 0033 for the Meshtastic key cache, which is 0032), and three ESP32 `board.conf` comments
  on a 256-entry offline queue.

After the fixes: host tests 677/677, `sync_audit.py` clean but for the allowed lines, and T1000-E companion, ThinkNode
M1 repeater and Heltec V4.3 repeater (sysbuild) built.

Left for the console fix branch: the KISS modem's UART callback (`ZephyrUartStream.cpp`) does not leave its loop when
its ring is full; on the ESP32 USB console, whose `irq_rx_ready()` reports waiting data with RX disabled, that loop
does not end.

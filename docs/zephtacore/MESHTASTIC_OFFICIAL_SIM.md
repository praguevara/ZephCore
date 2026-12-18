# Official Meshtastic firmware in MeshBench

Release plan phase 9, first step: can the official Meshtastic image for the RAK4631 boot, use the radio and expose its
API inside [MeshBench](MESHBENCH.md) 0.5.0 (Renode), as the official MeshCore images do? Yes, with four harness
changes that alter how the emulator treats the image, not the image. All results below are from macOS arm64 runs on
2026-12-18. No physical board was used.

## Image

`v2.7.26.54e0d8d` is the latest non-prerelease of [meshtastic/firmware](https://github.com/meshtastic/firmware/releases/tag/v2.7.26.54e0d8d)
(GitHub `releases/latest`, published 2026-06-24; the 2.8.x releases are alphas).
[prepare_mt_official.sh](../../tests/meshbench/prepare_mt_official.sh) fetches `firmware-nrf52840-2.7.26.54e0d8d.zip`
(SHA-256 `69ae5c1f38474e32d815dc8bc54291944fb1eb2bf0c3bd0abf5513cb078de5b2`, the digest GitHub lists) and extracts
`firmware-rak4631-2.7.26.54e0d8d.uf2` (SHA-256 `34fb3710683494aec9cf7b999a324ac9247beb649549fb7ac19cba9ddb3e8e1b`).
The UF2 has 2966 blocks of 256 bytes from 0x26000 to 0xDF600, family 0xADA52840: the same S140 6.1.1 layout as the
official MeshCore images, so `wb.firmware.import_(..., "repeater", board=Board.RAK_4631, dialect="none")` loads it
and `verify_flash` passes. The symbols used below come from `firmware-rak4631-2.7.26.54e0d8d.elf` in
`debug-elfs-nrf52840-2.7.26.54e0d8d.zip` (SHA-256 `a734410efaf063fb82dd0bcc8ba4fd3c7825a02e216b598d3685215132816629`).

MeshBench itself knows nothing about Meshtastic: the Python client and the bundled binary have no Meshtastic verbs,
dialect or decoder. Its radio engine moves the frames; decoding is done by the
[meshtastic](https://pypi.org/project/meshtastic/) Python package (2.7.11) talking to each node's own API.

## What blocks a plain import, and the harness change for each

All four live in the [Renode wrapper](../../tests/meshbench/renode), for the nodes named in `ZTC_MT_NODES`.

| # | Symptom | Cause (evidence) | Harness change |
| --- | --- | --- | --- |
| 1 | Empty `console.log` for 60 s of simulated time, no radio access. | `setup()` spins in `waitUntilPowerLevelSafe()` (function trace in Renode: `setup` → `waitUntilPowerLevelSafe` → `powerHAL_isPowerLevelSafe` → `delay`). MeshBench's SAADC answers every channel with the workbench reading, here 2792 counts, so VDD reads 2792 × 3600 / 4096 = 2454 mV. The firmware needs 2700 mV and, once below, 2900 mV (`SAFE_VDD_VOLTAGE_THRESHOLD` 2.7 V, hysteresis 0.2 V in `src/platform/nrf52/main-nrf52.cpp` at the tag). | `saadc Sample 3400` before `start`: VDD 2988 mV, battery reported as 4308 mV. |
| 2 | No API: MeshBench owns the console socket. A second client on that port receives nothing. A `UARTHub` cannot join a terminal (`Could not find a way to connect ServerSocketTerminal to UARTHub`). | Renode's server socket terminal serves one client. | A second `CreateServerSocketTerminal` connected to `sysbus.usbd`: it receives the same bytes and its input reaches the CDC. `meshtastic.tcp_interface.TCPInterface` works on it unchanged (the TCP stream framing is the serial one). |
| 3 | After any config change the node prints `[PowerFSM] Init the Bluefruit` and the emulator logs `nvic: Resetting platform with SYSRESETREQ`, on every boot (more than 20 boots in one run). | The firmware enables the S140 BLE stack even when `bluetooth.enabled` is false (`setBluetoothEnable()`, "Workaround. Avoid issue where device hangs", same file). MeshBench does not model what an enabled SoftDevice needs. The official MeshCore repeaters never enable it. | A Renode hook at `setup()` (0x4E960) writes 0 to `useSoftDevice` (0x2000687D), the upstream switch "Set to false for easier debugging". `setBluetoothEnable()` then returns at once and LittleFS writes go through the NVMC, as on the MeshCore images. BLE is not exercised. |
| 4 | Text frames reach the peer (`Lora RX ... rxSNR=15 rxRSSI=-63`) but do not decode: `Can't decode protobuf reason='zero tag'` and `Invalid protobufs in received mesh packet id=0xbabb0939 (bad psk?)!`; the emulator logs `cryptocell: cc310 symmetric: read 0x928`. | With a key of 16 bytes or less (the default `AQ==` channel) the nRF52 build encrypts on the CC310 through Adafruit_nRFCrypto (`src/platform/nrf52/NRF52CryptoEngine.cpp`); keys longer than 16 bytes use tiny-aes in software. MeshBench's CC310 model was written against the CryptoCell runtime MeshCore uses, not this library. Which register or sequence differs was not isolated. | The test gives the primary channel a 32-byte key, so both nodes stay in software AES. The default channel cannot be checked in simulation. |

Two more observations, not worked around:

- On a node that has no key pair, setting the region generates one from the SX1262 random number generator
  (gdb backtrace: `AdminModule::handleSetConfig` → `CryptoEngine::generateKeyPair` → `HardwareRNG::fill` →
  `RadioLibInterface::randomBytes` → `SX126x::randomByte`). Before change 3, every run that set the region this way
  stopped printing in the middle of a line after `Slot time: 28 msec`; about 95 s later the emulator logged reads of
  0xA5A5A5AC from `xTaskRemoveFromEventList`, `vListInsertEnd` and `vTaskSwitchContext` (FreeRTOS lists filled with the
  stack pattern), then `wdt: Reseting machine`, and the CPU restarted at PC 0x4 with no banner. The cause was not
  established. The test sets `security.private_key` first, so no key is generated.
- A watchdog reset does not restart the image (PC 0x4, SP 0x200003FF), while a firmware reboot does
  (`SYSRESETREQ`, PC 0xA81 from the MBR) and LittleFS at 0xED000 survives it: the region set before the reboot is
  read back from `/prefs/config.proto`.

A fresh node also starts with region `UNSET` and does not transmit until a client sets one; that is the firmware's
design, not an emulator issue.

## What works

[test_meshtastic_official.py](../../tests/meshbench/test_meshtastic_official.py) boots two official nodes 95 dB apart,
sets key, 32-byte channel key and `EU_868` through the API (the region change reboots the node), then sends a broadcast
text each way through the API and waits for the other node's API to deliver it with the sender's node number.
MeshBench's radio events are saved in `$ZTC_LAB/results/mt_official/events.json` but not asserted: the answer and the
peer's rebroadcast of the first text have the same size, so the trace alone cannot tell them apart.

```bash
bash tests/meshbench/prepare_mt_official.sh "$ZTC_LAB"
python -m pip install meshtastic==2.7.11
export ZTC_MT_OFFICIAL_UF2="$ZTC_LAB/mt-official.uf2"
python -m pytest -v tests/meshbench/test_meshtastic_official.py
```

Three runs on macOS arm64 passed: `1 passed in 78.03s`, `1 passed in 78.67s` and, after the radio-trace assertion
was dropped, `1 passed in 56.68s`. With the wrapper change, `test_relay.py -k candidate` on the `dev` build below also
passed (`1 passed, 18 deselected in 98.62s`). In the first run, MeshBench recorded
`tx MtA 33 bytes, 476 ms on air` at 54740 ms and `rx MtB` at 55216 ms, then two 33-byte frames from `MtB` (64990 and
66200 ms), both received by `MtA`. The receiving clients reported `rxRssi -63`. Without `ZTC_LAB` and `ZTC_MT_OFFICIAL_UF2` the case skips.
Linux was not run.

Direct messages were not part of the test: the firmware refuses a DM to a node whose public key it has not heard
(`Unknown public key for destination node 0x14b3c7cb (portnum 1), refusing to send legacy DM`, NAK error 39), so a
DM case has to wait for both NodeInfo exchanges first. NodeInfo frames of 104 and 107 bytes did arrive later in the
same runs.

### Official nodes through a ZephtaCore repeater

A one-off probe (not committed) put the published ZephtaCore 1.18.2-ztc.1 repeater (`stable.uf2` from
[prepare.sh](../../tests/meshbench/prepare.sh)) between two official nodes, with the official pair cut at 200 dB and each
linked to the repeater at 95 dB. The officials were set to the repeater's default radio
(`use_preset` false, `bandwidth` 62, `spread_factor` 7, `coding_rate` 6, `override_frequency` 869.618, region
`EU_868`); the repeater answered `get radio` with `869.618,62.5,7,6`. One run, passed: MtA's text (packet 4) was
received by the repeater and re-sent as packet 5, which MtB's client decoded as MtA's text; MtB's answer reached MtA
through the repeater's packet 12. The repeater reported `{"recv":6,"sent":6,"flood_tx":0,...}`.
The same probe with a repeater built from `dev` 6e69dea9 (`rak4631|repeater|zephtacore` manifest row, UF2 SHA-256
`465184df74def6dabd1369dd29c7ef7ec2ef2f14c5d1e8e6d6ad8a5b1c609209`, 348560 B flash, 107364 B RAM) also passed once:
MtA's packet 2 was re-sent by the repeater as packet 4 and MtB's packet 6 as packet 7, each decoded by the far client.
That repeater reported `{"recv":3,"sent":0,...}`. This is not a counter that hides Meshtastic transmits:

- `sent` in `stats-packets` is the radio driver's count of completed transmits, as upstream MeshCore defines it
  (`RadioLibWrapper::isSendComplete()` increments `n_sent`, `src/helpers/radiolib/RadioLibWrappers.cpp` at
  `repeater-v1.19.0`; printed by `StatsFormatHelper::formatPacketStats`). `LoRaRadio::isSendComplete()` counts the
  same way and `Dispatcher::loop()` calls it for every outbound packet, Meshtastic frames included; only
  `flood_tx` and `direct_tx` leave foreign frames out. Meshtastic repeats are also counted as `relayed` in `mt.stats`.
- The zero came from MeshBench. The engine times every frame, and sends the chip its TxDone, from the project's
  preset (default `EU/UK (Narrow)`: SF8, CR 4/8, 62.5 kHz, a 32-symbol preamble), not from the modulation the chip
  was given. The repeater ran SF7 CR 4/6, so a 104-byte frame lasted 1065 ms in the engine against 439 ms by the
  driver's own sum. The driver arms the SX1262 TX timeout at twice its airtime plus 100 ms (978 ms here), so the chip
  reported a timeout, the driver counted no send and the next frame started 990 ms after this one, still on the air in
  the engine: in one run MtA missed the relayed answer that way.
- With the preset set to the radio in use (`radio.preset` `Portugal 868`, 869.618 MHz, 62.5 kHz, SF7, CR 4/6) the
  same build, scenario and commands gave `{"recv":6,"sent":5,...}` with `lbt.stats` `clr:5` (every transmit that
  passed LBT completed) and `tx_air_secs` 1 instead of 0. The report for MeshBench is
  [meshbench-engine-airtime.md](upstream-reports/meshbench-engine-airtime.md).


## Path to a release check

1. Keep the case opt-in. It depends on four harness changes and two pinned addresses that are valid for
   2.7.26.54e0d8d only; for another release, read `setup` and `useSoftDevice` from its debug ELF with
   `arm-none-eabi-nm -C` and update `UF2_SHA256` and `NO_SOFTDEVICE` with the pin in the helper.
2. Add the mixed topology above as a second case on the candidate repeater (`ZTC_UF2`), with the official radio
   set to the repeater's.
3. Add DM and ACK cases after the NodeInfo exchange, decoded on both sides by the Python client.
4. Default-channel (AES-128, `AQ==`) interoperability needs either a fixed CC310 model in MeshBench or the
   physical bench: the default Meshtastic configuration is exactly the path the simulation cannot decrypt.

## Fallback: physical bench

What the simulation does not cover, and needs the [HIL bench](HIL_BENCH.md) with a stock Meshtastic node: the
default channel and preset (CC310 AES-128), BLE and the app, first-boot key generation, watchdog recovery, and
anything that depends on real timing or RF. The bench should flash the same pinned UF2 and set the region through the
same Python API, so the simulated and physical results can be compared case by case.
# Hardware-in-the-Loop (HIL) Bench Guide

> **Status:** Scaffolding and runbook only (Phase 6). **Not executed on physical hardware yet.**

`tests/meshbench/test_hil.py` provides opt-in smoke checks against real flashed hardware connected over USB CDC / UART. When the HIL environment variables are unset, `pytest` skips all tests in `test_hil.py` cleanly so regular CI and local MeshBench runs are unaffected.

---

## 1. RF Safety & Bench Wiring

Never transmit across boards on a bench without proper attenuation:

1. **Coax + attenuators (recommended):** Connect Node A and Node B antenna ports (and optional Repeater R via a 3-way resistive splitter) through **>= 30 dB** inline SMA attenuators (or inside closed RF shield boxes). Do **not** power on an SX126x/LR1110/LR2021 transmitter without a 50-ohm load or antenna attached.
2. **Isolation from live local mesh:** Use non-production `tempradio` test parameters (`869.618,62.5,8,5,10` by default) inside shielded enclosures or with >= 60 dB total path loss so test frames do not pollute nearby community repeaters.
3. **Flash matching builds:** Flash the target repeater build to both boards before running `test_hil.py`. Wait >= 55 s after boot (or let startup NodeInfo traffic complete) before running RF checks.

---

## 2. Environment Variables

| Variable | Required | Default | Description |
|---|---|---|---|
| `ZTC_HIL_PORT_A` | Yes (all HIL tests) | — | Serial device path for Node A (e.g. `/dev/cu.usbmodem1101` on macOS, `/dev/ttyACM0` on Linux) |
| `ZTC_HIL_PORT_B` | Yes (`test_hil_rf_advert`) | — | Serial device path for Node B |
| `ZTC_HIL_BAUD` | No | `115200` | Serial baud rate |
| `ZTC_HIL_TEMPRADIO` | No | `869.618,62.5,8,5,10` | `tempradio` parameters applied to both nodes for the 10-minute test window |

---

## 3. Running the HIL Checks

`pyserial` is required in the Python environment used for HIL (`pip install pyserial`).

```bash
ZTC_HIL_PORT_A=/dev/cu.usbmodem1101 \
ZTC_HIL_PORT_B=/dev/cu.usbmodem1102 \
python3 -m pytest -v tests/meshbench/test_hil.py
```

Without `ZTC_HIL_PORT_A` set:

```bash
python3 -m pytest -v tests/meshbench/test_hil.py
# -> 2 skipped
```

---

## 4. Three-Board Release Bench Checklist (Phase 16)

For the standalone tracking checklist, results template, and deferred decision gates (`#73`, `#80`, `1.19.0` ACK latency, Wio Tracker L1 web-serial verification, and release-note reminders), see [PHASE16_HIL_RUNBOOK.md](PHASE16_HIL_RUNBOOK.md).

Use the priority preset **Portugal SF7 / BW 62.5 / CR 4/6** (`ZTC_HIL_TEMPRADIO=869.618,62.5,7,6,10`) with >= 30 dB inline attenuation per port (or RF shield boxes). Record exact board revisions, firmware SHA-256 hashes, and raw logs for each step:

1. **CLI & RF smoke (`test_hil.py`):** Verify `ver`, `stats-core`, and one two-way advert between Node A and Node B with `flood_rx` advancing cleanly.
2. **Official MeshCore 1.19.0 companion ACK latency (closes `interop` / `relayed_interop` question):**
   - Flash official MeshCore 1.19.0 companion on Board B and ZephtaCore companion on Board A (and candidate repeater on Board C for relayed path).
   - Exchange 10 direct DMs each way (with 25 s silence before at least 3 of them) and record ACK latency from both apps.
   - Expected result if the Renode lag is purely a simulator artifact: official 1.19.0 answers in well under 1 s (not 1–7 s). If it still takes > 2 s on real hardware, report upstream with the real-air capture.
3. **Default Meshtastic AES-128 channel (blocked in Renode by `meshbench#831`):**
   - Pair an official Meshtastic node on the default LongFast/Portugal channel (AES-128, `AQ==`) with a ZephtaCore repeater/companion; confirm bidirectional text, NodeInfo, and traceroute.
4. **NADD (`#73`) and hidden repeaters (`#80`) over real air:**
   - Arrange diamond topology (Node A -> Relay1 / Relay2 -> Node B, Relay1 and Relay2 attenuated or shielded from each other if testing hidden pair).
   - Compare `dev` vs `#73` (NADD) over 20+ adverts on Portugal SF7/BW62.5; record collision rate and forward-slot delta. Only decide on merging `#73`/`#80` after real-air numbers.
   - Re-evaluate `discover` at boot only after NADD is validated over real air.
5. **BBS persistence & power-loss recovery (QSPI NOR):**
   - On Heltec V4.3 (or target BBS board), exercise `mc.bbs.enable on`, shared sync with `#79` (`mc.bbs.sync.interval 15`), `mc.bbs.reset confirm` + rejoin (`R06`), and abrupt power cut during writes followed by `mc.bbs.repair`.
6. **Real OTA & bootloaders:**
   - Verify USB/UF2, BLE DFU, and WiFi HTTP OTA (`wifi_ota.c`) preserving `NVS`, `LittleFS`, and `bbs_data`.
7. **Power, sleep & RF health:**
   - Measure deep-sleep current draw, button/RTC/LoRa wake, PA/FEM behavior (`KCT8103L` where fitted), and real-air sensitivity vs stable baseline.
